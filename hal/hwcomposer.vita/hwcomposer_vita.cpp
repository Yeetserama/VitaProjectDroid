/*
 * Copyright (C) 2026 The AndroidOnVita project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * hwcomposer.vita - HWC 1.1 for the Vita IFTU/DSI display.
 *
 * SurfaceFlinger composites application layers with OpenGL ES into the
 * framebuffer target (HWC_FRAMEBUFFER_TARGET).  The target's gralloc handle
 * carries a dma-buf fd and the DRM fourcc that matches the bytes actually in
 * memory.  set() imports the fd, creates a DRM framebuffer and page-flips it
 * on the primary CRTC.
 *
 * The IFTU also exposes a hardware overlay plane (Plane B).  When the topmost
 * layer is opaque, has no transform, and uses a format the plane understands
 * (YV12 by default, RGB when vita.hwc.overlay.rgb=1), prepare() marks it
 * HWC_OVERLAY and set() programs Plane B instead of asking GLES to draw it.
 * Plane B performs scaling and YUV colour-space conversion in hardware.  If
 * the plane update fails, the HWC disables it and invalidates the display so
 * the next frame falls back to GLES composition.
 *
 * Vsync is not implemented: eventControl(HWC_EVENT_VSYNC) returns -EINVAL and
 * SurfaceFlinger falls back to its fake vsync thread.  That is intentional;
 * the IFTU vsync interrupt is not wired up yet and a fake clock keeps the
 * compositor running.
 */

#define LOG_TAG "hwcomposer.vita"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include <hardware/hardware.h>
#include <hardware/hwcomposer.h>

#include "vita_gralloc_priv.h"
#include "vita_log.h"

namespace {

const char kDrmNode[] = "/dev/dri/card0";
const int kMaxCrtcs = 16;
const int kMaxConnectors = 32;
const int kMaxEncoders = 32;
const int kMaxModes = 32;
const int kMaxPlanes = 16;
const int kMaxPlaneProps = 32;
const int kMaxPlaneFormats = 16;
const int kFlipTimeoutMs = 1000;
const int kFenceTimeoutMs = 1000;
const uint32_t kPlaneTypeOverlay = 1;  // DRM_PLANE_TYPE_OVERLAY

struct VitaHwc {
    hwc_composer_device_1_t device;
    hwc_procs_t const* procs;

    int drm_fd;
    bool master;
    pthread_mutex_t lock;

    uint32_t crtc_id;
    uint32_t crtc_index;
    uint32_t connector_id;
    uint32_t encoder_id;
    drm_mode_modeinfo mode;
    int width;
    int height;
    int dpi_x;
    int dpi_y;
    bool mode_set;
    bool blank;

    uint32_t fb_id;
    uint32_t fb_gem;
    int fb_fd;

    /*
     * IFTU Plane B is a single hardware overlay plane with scaling and YUV
     * colour-space conversion.  The HWC only hands it the topmost eligible
     * layer; everything below stays in the GLES-composited framebuffer.
     */
    bool overlay_available;
    bool overlay_enabled;
    bool overlay_rgb;
    bool overlay_broken;
    bool overlay_on;
    uint32_t overlay_plane_id;
    uint32_t overlay_fb_id;
    uint32_t overlay_gem;
    uint32_t overlay_formats[kMaxPlaneFormats];
    int overlay_format_count;

    drm_mode_crtc saved_crtc;
    bool have_saved_crtc;
};

int xioctl(int fd, unsigned long request, void* arg)
{
    int ret;

    do {
        ret = ioctl(fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    return ret;
}

int wait_fence(int fd, int timeout_ms)
{
    struct pollfd pfd;

    if (fd < 0)
        return 0;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, timeout_ms) > 0 ? 0 : -ETIMEDOUT;
}

int wait_flip_event(VitaHwc* v)
{
    struct pollfd pfd;
    char buffer[sizeof(struct drm_event_vblank)];
    ssize_t len;

    pfd.fd = v->drm_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, kFlipTimeoutMs) <= 0)
        return -ETIMEDOUT;

    len = read(v->drm_fd, buffer, sizeof(buffer));
    if (len < (ssize_t)sizeof(struct drm_event))
        return -EIO;

    struct drm_event* ev = (struct drm_event*)buffer;

    if (ev->type != DRM_EVENT_FLIP_COMPLETE)
        return -EIO;
    return 0;
}

bool read_bool_property(const char* name, bool default_value)
{
    char value[PROP_VALUE_MAX] = { 0 };

    if (__system_property_get(name, value) <= 0)
        return default_value;
    return strcmp(value, "0") != 0;
}

int drm_set_master(VitaHwc* v)
{
    if (xioctl(v->drm_fd, DRM_IOCTL_SET_MASTER, 0) < 0) {
        VITA_LOGE("SET_MASTER failed: %s", strerror(errno));
        return -errno;
    }
    v->master = true;
    return 0;
}

void drm_drop_master(VitaHwc* v)
{
    if (v->master) {
        xioctl(v->drm_fd, DRM_IOCTL_DROP_MASTER, 0);
        v->master = false;
    }
}

int get_crtc(VitaHwc* v, uint32_t crtc_id, drm_mode_crtc* out)
{
    memset(out, 0, sizeof(*out));
    out->crtc_id = crtc_id;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETCRTC, out) < 0)
        return -errno;
    return 0;
}

int add_connector_fb(VitaHwc* v, uint32_t fb_id)
{
    struct drm_mode_crtc set;
    uint32_t connectors[1];

    connectors[0] = v->connector_id;
    memset(&set, 0, sizeof(set));
    set.crtc_id = v->crtc_id;
    set.fb_id = fb_id;
    set.x = 0;
    set.y = 0;
    set.set_connectors_ptr = (uint64_t)(uintptr_t)connectors;
    set.count_connectors = 1;
    set.mode_valid = 1;
    set.mode = v->mode;

    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
        VITA_LOGE("SETCRTC failed: %s", strerror(errno));
        return -errno;
    }
    v->mode_set = true;
    return 0;
}

int import_dmabuf(VitaHwc* v, int fd, uint32_t* gem_out)
{
    struct drm_prime_handle prime;

    memset(&prime, 0, sizeof(prime));
    prime.fd = fd;
    prime.flags = 0;
    prime.handle = 0;
    if (xioctl(v->drm_fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) < 0) {
        VITA_LOGE("PRIME_FD_TO_HANDLE(%d) failed: %s", fd, strerror(errno));
        return -errno;
    }
    *gem_out = prime.handle;
    return 0;
}

void close_gem(VitaHwc* v, uint32_t gem)
{
    struct drm_gem_close close_req;

    if (gem == 0)
        return;
    memset(&close_req, 0, sizeof(close_req));
    close_req.handle = gem;
    xioctl(v->drm_fd, DRM_IOCTL_GEM_CLOSE, &close_req);
}

int add_fb(VitaHwc* v, const vita_handle_t* h, uint32_t gem, uint32_t* fb_out)
{
    struct drm_mode_fb_cmd2 fb;
    uint32_t stride;
    uint32_t height;
    int bpp;

    if (h->data[VITA_HANDLE_FORMAT] == HAL_PIXEL_FORMAT_YV12) {
        stride = (uint32_t)h->data[VITA_HANDLE_STRIDE];
        height = (uint32_t)h->data[VITA_HANDLE_HEIGHT];
        if (stride == 0 || (stride & 1U) || height == 0)
            return -EINVAL;

        memset(&fb, 0, sizeof(fb));
        fb.width = (uint32_t)h->data[VITA_HANDLE_WIDTH];
        fb.height = height;
        fb.pixel_format = (uint32_t)h->data[VITA_HANDLE_DRM_FORMAT];
        if (fb.pixel_format != VITA_DRM_FORMAT_YVU420) {
            VITA_LOGE("YV12 handle has DRM format 0x%08x", fb.pixel_format);
            return -EINVAL;
        }
        /*
         * YV12 planes are contiguous inside one dumb buffer.  ADDFB2 wants a
         * GEM handle per plane, so pass the same imported handle three times
         * with the plane offsets; the DRM core takes a reference per plane and
         * the Vita driver resolves each offset into the same object.
         */
        fb.handles[0] = gem;
        fb.handles[1] = gem;
        fb.handles[2] = gem;
        fb.pitches[0] = stride;
        fb.pitches[1] = stride / 2;
        fb.pitches[2] = stride / 2;
        fb.offsets[0] = (uint32_t)h->data[VITA_HANDLE_OFFSET];
        fb.offsets[1] = stride * height;
        fb.offsets[2] = stride * height + (stride / 2) * (height / 2);

        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) {
            VITA_LOGE("ADDFB2 YV12 %ux%u pitch=%u failed: %s", fb.width,
                      fb.height, fb.pitches[0], strerror(errno));
            return -errno;
        }
        *fb_out = fb.fb_id;
        return 0;
    }

    switch (h->data[VITA_HANDLE_FORMAT]) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
    case HAL_PIXEL_FORMAT_BGRA_8888:
        bpp = 4;
        break;
    case HAL_PIXEL_FORMAT_RGB_565:
        bpp = 2;
        break;
    default:
        return -EINVAL;
    }

    memset(&fb, 0, sizeof(fb));
    fb.width = (uint32_t)h->data[VITA_HANDLE_WIDTH];
    fb.height = (uint32_t)h->data[VITA_HANDLE_HEIGHT];
    fb.pixel_format = (uint32_t)h->data[VITA_HANDLE_DRM_FORMAT];
    fb.handles[0] = gem;
    fb.pitches[0] = (uint32_t)h->data[VITA_HANDLE_STRIDE] * (uint32_t)bpp;
    fb.offsets[0] = (uint32_t)h->data[VITA_HANDLE_OFFSET];

    if (fb.pixel_format == 0) {
        VITA_LOGE("handle has no DRM format");
        return -EINVAL;
    }
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) {
        VITA_LOGE("ADDFB2 %ux%u fmt=0x%08x pitch=%u failed: %s",
                  fb.width, fb.height, fb.pixel_format, fb.pitches[0],
                  strerror(errno));
        return -errno;
    }
    *fb_out = fb.fb_id;
    return 0;
}

void remove_fb(VitaHwc* v, uint32_t fb_id)
{
    if (fb_id != 0)
        xioctl(v->drm_fd, DRM_IOCTL_MODE_RMFB, &fb_id);
}

int page_flip(VitaHwc* v, uint32_t fb_id)
{
    struct drm_mode_crtc_page_flip flip;

    memset(&flip, 0, sizeof(flip));
    flip.crtc_id = v->crtc_id;
    flip.fb_id = fb_id;
    flip.flags = DRM_MODE_PAGE_FLIP_EVENT;

    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
        /*
         * The first commit needs a full modeset; PAGE_FLIP is only valid once
         * the CRTC has an active mode.  SETCRTC is a blocking atomic commit,
         * so the previous framebuffer is unlatched when it returns.
         */
        if (!v->mode_set)
            return add_connector_fb(v, fb_id);
        VITA_LOGE("PAGE_FLIP failed: %s", strerror(errno));
        return -errno;
    }
    return wait_flip_event(v);
}

int present(VitaHwc* v, buffer_handle_t handle)
{
    const vita_handle_t* h = (const vita_handle_t*)handle;
    uint32_t gem = 0;
    uint32_t fb_id = 0;
    int ret;

    if (h == NULL || !vita_handle_validate((native_handle_t*)h))
        return -EINVAL;
    if (h->data[VITA_HANDLE_FD] < 0)
        return -EINVAL;

    ret = import_dmabuf(v, h->data[VITA_HANDLE_FD], &gem);
    if (ret != 0)
        return ret;
    ret = add_fb(v, h, gem, &fb_id);
    if (ret != 0) {
        close_gem(v, gem);
        return ret;
    }

    ret = page_flip(v, fb_id);
    if (ret != 0) {
        remove_fb(v, fb_id);
        close_gem(v, gem);
        return ret;
    }

    /*
     * The flip has completed, so the old framebuffer is no longer scanned
     * out.  Release it and its GEM handle.
     */
    remove_fb(v, v->fb_id);
    close_gem(v, v->fb_gem);
    v->fb_id = fb_id;
    v->fb_gem = gem;
    v->fb_fd = h->data[VITA_HANDLE_FD];
    return 0;
}

bool overlay_supports_format(const VitaHwc* v, uint32_t fourcc)
{
    for (int i = 0; i < v->overlay_format_count; i++) {
        if (v->overlay_formats[i] == fourcc)
            return true;
    }
    return false;
}

void overlay_forget(VitaHwc* v)
{
    remove_fb(v, v->overlay_fb_id);
    close_gem(v, v->overlay_gem);
    v->overlay_fb_id = 0;
    v->overlay_gem = 0;
    v->overlay_on = false;
}

int overlay_show(VitaHwc* v, const hwc_layer_1_t* layer)
{
    const vita_handle_t* h;
    uint32_t gem = 0;
    uint32_t fb_id = 0;
    int ret;

    if (!v->overlay_available || !v->overlay_enabled || v->overlay_broken)
        return -ENODEV;
    if (layer == NULL || layer->handle == NULL)
        return -EINVAL;

    h = (const vita_handle_t*)layer->handle;
    if (!vita_handle_validate((native_handle_t*)h) ||
        h->data[VITA_HANDLE_FD] < 0)
        return -EINVAL;

    ret = import_dmabuf(v, h->data[VITA_HANDLE_FD], &gem);
    if (ret != 0)
        return ret;
    ret = add_fb(v, h, gem, &fb_id);
    if (ret != 0) {
        close_gem(v, gem);
        return ret;
    }

    struct drm_mode_set_plane plane;
    memset(&plane, 0, sizeof(plane));
    plane.plane_id = v->overlay_plane_id;
    plane.crtc_id = v->crtc_id;
    plane.fb_id = fb_id;
    plane.crtc_x = layer->displayFrame.left;
    plane.crtc_y = layer->displayFrame.top;
    plane.crtc_w = (uint32_t)(layer->displayFrame.right - layer->displayFrame.left);
    plane.crtc_h = (uint32_t)(layer->displayFrame.bottom - layer->displayFrame.top);
    plane.src_x = (uint32_t)layer->sourceCrop.left << 16;
    plane.src_y = (uint32_t)layer->sourceCrop.top << 16;
    plane.src_w = (uint32_t)(layer->sourceCrop.right - layer->sourceCrop.left)
                  << 16;
    plane.src_h = (uint32_t)(layer->sourceCrop.bottom - layer->sourceCrop.top)
                  << 16;

    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_SETPLANE, &plane) < 0) {
        ret = -errno;
        VITA_LOGE("SETPLANE overlay %ux%u failed: %s", plane.crtc_w,
                  plane.crtc_h, strerror(errno));
        remove_fb(v, fb_id);
        close_gem(v, gem);
        return ret;
    }

    /*
     * The legacy SETPLANE path performs a blocking atomic commit, so the
     * previous framebuffer is no longer latched when the ioctl returns and
     * can be released immediately.
     */
    overlay_forget(v);
    v->overlay_fb_id = fb_id;
    v->overlay_gem = gem;
    v->overlay_on = true;
    return 0;
}

int overlay_hide(VitaHwc* v)
{
    struct drm_mode_set_plane plane;
    int ret;

    if (!v->overlay_on)
        return 0;

    memset(&plane, 0, sizeof(plane));
    plane.plane_id = v->overlay_plane_id;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_SETPLANE, &plane) < 0) {
        ret = -errno;
        VITA_LOGW("disable overlay failed: %s", strerror(errno));
        return ret;
    }

    /* The blocking disable commit released the scanout reference. */
    overlay_forget(v);
    return 0;
}

bool overlay_layer_eligible(VitaHwc* v, const hwc_layer_1_t* layer)
{
    const vita_handle_t* h;
    int format;
    uint32_t fourcc;
    bool yuv;
    int sw;
    int sh;
    int dw;
    int dh;

    if (layer == NULL || layer->handle == NULL)
        return false;
    h = (const vita_handle_t*)layer->handle;
    if (!vita_handle_validate((native_handle_t*)h))
        return false;
    if (layer->flags & HWC_SKIP_LAYER)
        return false;
    if (layer->transform != 0)
        return false;
    if (layer->blending != HWC_BLENDING_NONE)
        return false;

    format = h->data[VITA_HANDLE_FORMAT];
    fourcc = (uint32_t)h->data[VITA_HANDLE_DRM_FORMAT];
    yuv = (format == HAL_PIXEL_FORMAT_YV12);
    if (!yuv) {
        /*
         * RGB overlays are opt-in: Plane B treats ARGB as XRGB unless the
         * kernel's iftu_alpha_mode is changed, so only enable them after the
         * path has been validated on hardware.
         */
        if (!v->overlay_rgb)
            return false;
        if (format != HAL_PIXEL_FORMAT_RGBA_8888 &&
            format != HAL_PIXEL_FORMAT_RGBX_8888 &&
            format != HAL_PIXEL_FORMAT_BGRA_8888 &&
            format != HAL_PIXEL_FORMAT_RGB_565)
            return false;
    }
    if (!overlay_supports_format(v, fourcc))
        return false;

    sw = layer->sourceCrop.right - layer->sourceCrop.left;
    sh = layer->sourceCrop.bottom - layer->sourceCrop.top;
    dw = layer->displayFrame.right - layer->displayFrame.left;
    dh = layer->displayFrame.bottom - layer->displayFrame.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return false;
    if (layer->sourceCrop.left < 0 || layer->sourceCrop.top < 0)
        return false;
    if (layer->sourceCrop.right > h->data[VITA_HANDLE_WIDTH] ||
        layer->sourceCrop.bottom > h->data[VITA_HANDLE_HEIGHT])
        return false;
    if (layer->displayFrame.left < 0 || layer->displayFrame.top < 0)
        return false;
    if (layer->displayFrame.right > v->width ||
        layer->displayFrame.bottom > v->height)
        return false;

    /* Match the IFTU plane's 1/8x..8x scaling range. */
    if (sw > dw * 8 || sh > dh * 8)
        return false;
    if (dw > sw * 8 || dh > sh * 8)
        return false;

    /* The IFTU YUV path rounds crop offsets down to even pixels. */
    if (yuv && ((layer->sourceCrop.left & 1) || (layer->sourceCrop.top & 1) ||
                (sw & 1) || (sh & 1)))
        return false;

    return true;
}

int discover_display(VitaHwc* v)
{
    struct drm_mode_card_res res;
    uint32_t crtcs[kMaxCrtcs];
    uint32_t connectors[kMaxConnectors];
    uint32_t encoders[kMaxEncoders];
    uint32_t count_crtcs;
    uint32_t count_connectors;
    uint32_t count_encoders;
    bool have_primary = false;

    memset(&res, 0, sizeof(res));
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        VITA_LOGE("GETRESOURCES failed: %s", strerror(errno));
        return -errno;
    }
    if (res.count_crtcs == 0 || res.count_connectors == 0) {
        VITA_LOGE("no CRTC/connector exposed by DRM");
        return -ENODEV;
    }

    memset(crtcs, 0, sizeof(crtcs));
    memset(connectors, 0, sizeof(connectors));
    memset(encoders, 0, sizeof(encoders));
    count_crtcs = res.count_crtcs;
    count_connectors = res.count_connectors;
    count_encoders = res.count_encoders;
    if (count_crtcs > (uint32_t)kMaxCrtcs)
        count_crtcs = (uint32_t)kMaxCrtcs;
    if (count_connectors > (uint32_t)kMaxConnectors)
        count_connectors = (uint32_t)kMaxConnectors;
    if (count_encoders > (uint32_t)kMaxEncoders)
        count_encoders = (uint32_t)kMaxEncoders;

    memset(&res, 0, sizeof(res));
    res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
    res.connector_id_ptr = (uint64_t)(uintptr_t)connectors;
    res.encoder_id_ptr = (uint64_t)(uintptr_t)encoders;
    res.count_crtcs = count_crtcs;
    res.count_connectors = count_connectors;
    res.count_encoders = count_encoders;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        VITA_LOGE("GETRESOURCES(ids) failed: %s", strerror(errno));
        return -errno;
    }
    VITA_LOGI("DRM resources: %u CRTC(s), %u connector(s), %u encoder(s)",
              count_crtcs, count_connectors, count_encoders);

    for (uint32_t i = 0; i < count_connectors; i++) {
        struct drm_mode_get_connector conn;
        struct drm_mode_modeinfo modes[kMaxModes];
        uint32_t conn_encoders[kMaxEncoders];
        uint32_t mode_count;
        uint32_t encoder_id;
        uint32_t chosen_mode = 0;
        int score;

        memset(&conn, 0, sizeof(conn));
        conn.connector_id = connectors[i];
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) {
            VITA_LOGW("GETCONNECTOR(%u) probe failed: %s", connectors[i],
                      strerror(errno));
            continue;
        }
        if (conn.connection != 1 /* DRM_MODE_CONNECTED */ || conn.count_modes == 0) {
            VITA_LOGI("connector %u type=%u status=%u modes=%u skipped",
                      conn.connector_id, conn.connector_type, conn.connection,
                      conn.count_modes);
            continue;
        }

        mode_count = conn.count_modes;
        if (mode_count > (uint32_t)kMaxModes)
            mode_count = (uint32_t)kMaxModes;
        memset(modes, 0, sizeof(modes));
        memset(conn_encoders, 0, sizeof(conn_encoders));
        conn.modes_ptr = (uint64_t)(uintptr_t)modes;
        conn.encoders_ptr = (uint64_t)(uintptr_t)conn_encoders;
        conn.count_modes = mode_count;
        conn.count_encoders = kMaxEncoders;
        /*
         * The probe call reported count_props, but no property arrays were
         * supplied.  The kernel returns -EFAULT if count_props is nonzero
         * with a NULL props_ptr, so ask for counts only on this call too.
         */
        conn.count_props = 0;
        conn.props_ptr = 0;
        conn.prop_values_ptr = 0;
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) {
            VITA_LOGW("GETCONNECTOR(%u) modes/encoders failed: %s",
                      connectors[i], strerror(errno));
            continue;
        }

        VITA_LOGI("connector %u type=%u modes=%u encoders=%u encoder=%u mm=%ux%u",
                  conn.connector_id, conn.connector_type, conn.count_modes,
                  conn.count_encoders, conn.encoder_id, conn.mm_width,
                  conn.mm_height);

        /*
         * The internal DSI panel is the primary display.  An HDMI connector
         * may also be connected on a PSTV; it is used only when no DSI panel
         * is present.
         */
        score = (conn.connector_type == DRM_MODE_CONNECTOR_DSI) ? 2 : 1;
        if (have_primary && score <= 1)
            continue;

        for (uint32_t m = 0; m < mode_count; m++) {
            if (modes[m].type & DRM_MODE_TYPE_PREFERRED) {
                chosen_mode = m;
                break;
            }
        }

        encoder_id = conn.encoder_id;
        if (encoder_id == 0 && conn.count_encoders > 0)
            encoder_id = conn_encoders[0];
        if (encoder_id == 0) {
            VITA_LOGW("connector %u has no encoder", conn.connector_id);
            continue;
        }

        struct drm_mode_get_encoder enc;
        memset(&enc, 0, sizeof(enc));
        enc.encoder_id = encoder_id;
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETENCODER, &enc) < 0) {
            VITA_LOGW("GETENCODER(%u) failed: %s", encoder_id,
                      strerror(errno));
            continue;
        }

        uint32_t crtc_id = enc.crtc_id;
        if (crtc_id == 0) {
            for (uint32_t c = 0; c < count_crtcs; c++) {
                if (enc.possible_crtcs & (1u << c)) {
                    crtc_id = crtcs[c];
                    break;
                }
            }
        }
        if (crtc_id == 0) {
            VITA_LOGW("encoder %u has no usable CRTC (possible_crtcs=0x%x)",
                      encoder_id, enc.possible_crtcs);
            continue;
        }

        v->connector_id = conn.connector_id;
        v->encoder_id = encoder_id;
        v->crtc_id = crtc_id;
        v->crtc_index = 0;
        for (uint32_t c = 0; c < count_crtcs; c++) {
            if (crtcs[c] == crtc_id) {
                v->crtc_index = c;
                break;
            }
        }
        v->mode = modes[chosen_mode];
        v->width = v->mode.hdisplay;
        v->height = v->mode.vdisplay;

        if (conn.mm_width > 0)
            v->dpi_x = (int)((uint64_t)v->width * 25400u / conn.mm_width);
        else
            v->dpi_x = 220000;
        if (conn.mm_height > 0)
            v->dpi_y = (int)((uint64_t)v->height * 25400u / conn.mm_height);
        else
            v->dpi_y = 220000;

        have_primary = true;
        if (score == 2)
            break;
    }

    if (!have_primary) {
        VITA_LOGE("no connected display found");
        return -ENODEV;
    }

    if (get_crtc(v, v->crtc_id, &v->saved_crtc) == 0)
        v->have_saved_crtc = true;

    VITA_LOGI("display %ux%u crtc=%u conn=%u dpi=%dx%d", v->width, v->height,
              v->crtc_id, v->connector_id, v->dpi_x, v->dpi_y);
    return 0;
}

int get_plane_type(VitaHwc* v, uint32_t plane_id, uint32_t* type)
{
    struct drm_mode_obj_get_properties props;
    uint32_t ids[kMaxPlaneProps];
    uint64_t values[kMaxPlaneProps];
    uint32_t count;

    memset(&props, 0, sizeof(props));
    props.obj_id = plane_id;
    props.obj_type = DRM_MODE_OBJECT_PLANE;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &props) < 0)
        return -errno;
    if (props.count_props == 0)
        return -ENOENT;

    count = props.count_props;
    if (count > (uint32_t)kMaxPlaneProps)
        count = (uint32_t)kMaxPlaneProps;
    memset(ids, 0, sizeof(ids));
    memset(values, 0, sizeof(values));
    props.props_ptr = (uint64_t)(uintptr_t)ids;
    props.prop_values_ptr = (uint64_t)(uintptr_t)values;
    props.count_props = count;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &props) < 0)
        return -errno;

    for (uint32_t i = 0; i < count; i++) {
        struct drm_mode_get_property prop;

        memset(&prop, 0, sizeof(prop));
        prop.prop_id = ids[i];
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPROPERTY, &prop) < 0)
            continue;
        if (strcmp(prop.name, "type") == 0) {
            *type = (uint32_t)values[i];
            return 0;
        }
    }
    return -ENOENT;
}

int get_plane_formats(VitaHwc* v, uint32_t plane_id, uint32_t* formats,
                      int max_formats, int* out_count)
{
    struct drm_mode_get_plane plane;
    uint32_t count;

    memset(&plane, 0, sizeof(plane));
    plane.plane_id = plane_id;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPLANE, &plane) < 0)
        return -errno;
    if (plane.count_format_types == 0) {
        *out_count = 0;
        return 0;
    }

    count = plane.count_format_types;
    if (count > (uint32_t)max_formats)
        count = (uint32_t)max_formats;
    memset(formats, 0, sizeof(uint32_t) * (size_t)max_formats);
    plane.format_type_ptr = (uint64_t)(uintptr_t)formats;
    plane.count_format_types = count;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPLANE, &plane) < 0)
        return -errno;
    *out_count = (int)count;
    return 0;
}

void discover_overlay(VitaHwc* v)
{
    struct drm_mode_get_plane_res res;
    uint32_t planes[kMaxPlanes];
    uint32_t count;

    v->overlay_available = false;
    v->overlay_format_count = 0;
    memset(&res, 0, sizeof(res));
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &res) < 0) {
        VITA_LOGW("GETPLANERESOURCES failed: %s", strerror(errno));
        return;
    }
    if (res.count_planes == 0)
        return;

    count = res.count_planes;
    if (count > (uint32_t)kMaxPlanes)
        count = (uint32_t)kMaxPlanes;
    memset(planes, 0, sizeof(planes));
    res.plane_id_ptr = (uint64_t)(uintptr_t)planes;
    res.count_planes = count;
    if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &res) < 0) {
        VITA_LOGW("GETPLANERESOURCES(ids) failed: %s", strerror(errno));
        return;
    }

    for (uint32_t i = 0; i < count; i++) {
        struct drm_mode_get_plane plane;
        uint32_t type = 0;
        uint32_t formats[kMaxPlaneFormats];
        int format_count = 0;
        bool has_yv12 = false;

        if (get_plane_type(v, planes[i], &type) != 0 ||
            type != kPlaneTypeOverlay)
            continue;

        memset(&plane, 0, sizeof(plane));
        plane.plane_id = planes[i];
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETPLANE, &plane) < 0)
            continue;
        if (!(plane.possible_crtcs & (1u << v->crtc_index)))
            continue;
        if (get_plane_formats(v, planes[i], formats, kMaxPlaneFormats,
                              &format_count) != 0)
            continue;
        for (int j = 0; j < format_count; j++) {
            if (formats[j] == VITA_DRM_FORMAT_YVU420)
                has_yv12 = true;
        }
        if (!has_yv12)
            continue;

        v->overlay_plane_id = planes[i];
        v->overlay_format_count = format_count;
        for (int j = 0; j < format_count; j++)
            v->overlay_formats[j] = formats[j];
        v->overlay_available = true;
        VITA_LOGI("using overlay plane %u (%d formats)", planes[i],
                  format_count);
        return;
    }
    VITA_LOGW("no IFTU overlay plane with YV12 support");
}

int hwc_prepare(hwc_composer_device_1_t* dev, size_t numDisplays,
                hwc_display_contents_1_t** displays)
{
    VitaHwc* v = (VitaHwc*)dev;

    if (v == NULL || numDisplays < 1 || displays == NULL)
        return 0;

    for (size_t d = 0; d < numDisplays; d++) {
        hwc_display_contents_1_t* list = displays[d];
        int target_index = -1;
        int top_index = -1;

        if (list == NULL)
            continue;

        /*
         * SurfaceFlinger composites with GLES by default.  This HWC only
         * overrides that for one topmost, opaque layer that Plane B can scan
         * out directly.
         */
        for (size_t i = 0; i < list->numHwLayers; i++) {
            hwc_layer_1_t* layer = &list->hwLayers[i];

            if (layer->compositionType == HWC_FRAMEBUFFER_TARGET) {
                target_index = (int)i;
                layer->releaseFenceFd = -1;
                continue;
            }
            layer->compositionType = HWC_FRAMEBUFFER;
            layer->hints = 0;
            layer->releaseFenceFd = -1;
        }

        if (d != HWC_DISPLAY_PRIMARY)
            continue;
        if (!v->overlay_available || !v->overlay_enabled || v->overlay_broken)
            continue;

        for (int i = (int)list->numHwLayers - 1; i >= 0; i--) {
            if (i == target_index)
                continue;
            top_index = i;
            break;
        }
        if (top_index < 0)
            continue;
        if (!overlay_layer_eligible(v, &list->hwLayers[top_index]))
            continue;

        list->hwLayers[top_index].compositionType = HWC_OVERLAY;
        list->hwLayers[top_index].hints = 0;
        list->hwLayers[top_index].releaseFenceFd = -1;
    }
    return 0;
}

int hwc_set(hwc_composer_device_1_t* dev, size_t numDisplays,
            hwc_display_contents_1_t** displays)
{
    VitaHwc* v = (VitaHwc*)dev;
    hwc_display_contents_1_t* list;
    hwc_layer_1_t* target = NULL;
    hwc_layer_1_t* overlay = NULL;
    bool invalidate = false;

    if (v == NULL || numDisplays < 1 || displays == NULL || displays[0] == NULL)
        return 0;

    list = displays[0];
    for (size_t i = 0; i < list->numHwLayers; i++) {
        hwc_layer_1_t* layer = &list->hwLayers[i];

        if (layer->compositionType == HWC_FRAMEBUFFER_TARGET)
            target = layer;
        else if (layer->compositionType == HWC_OVERLAY)
            overlay = layer;
    }

    if (overlay != NULL && overlay->acquireFenceFd >= 0) {
        int ret = wait_fence(overlay->acquireFenceFd, kFenceTimeoutMs);

        if (ret != 0)
            VITA_LOGW("overlay acquire fence timed out");
        close(overlay->acquireFenceFd);
        overlay->acquireFenceFd = -1;
    }
    if (target != NULL && target->acquireFenceFd >= 0) {
        int ret = wait_fence(target->acquireFenceFd, kFenceTimeoutMs);

        if (ret != 0)
            VITA_LOGW("target acquire fence timed out");
        close(target->acquireFenceFd);
        target->acquireFenceFd = -1;
    }

    pthread_mutex_lock(&v->lock);
    if (!v->blank) {
        if (overlay != NULL) {
            int ret = overlay_show(v, overlay);

            if (ret != 0) {
                VITA_LOGE("overlay failed: %d", ret);
                v->overlay_broken = true;
                if (overlay_hide(v) != 0)
                    VITA_LOGW("overlay cleanup failed");
                invalidate = true;
            }
        } else {
            int ret = overlay_hide(v);

            if (ret != 0)
                VITA_LOGW("overlay disable failed: %d", ret);
        }

        if (target != NULL && target->handle != NULL) {
            int ret = present(v, target->handle);

            if (ret != 0)
                VITA_LOGE("present failed: %d", ret);
        }
    } else {
        overlay_hide(v);
    }
    pthread_mutex_unlock(&v->lock);

    /*
     * set() waits for the target flip to complete before returning.  This HAL
     * has no separate overlay release fence, so report both layers as
     * released; SurfaceFlinger reuses their buffers on the next frame.
     */
    if (target != NULL)
        target->releaseFenceFd = -1;
    if (overlay != NULL)
        overlay->releaseFenceFd = -1;
    if (invalidate && v->procs != NULL)
        v->procs->invalidate(v->procs);
    return 0;
}

int hwc_event_control(hwc_composer_device_1_t* dev, int disp, int event,
                      int enabled)
{
    (void)dev;
    (void)enabled;
    if (disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;
    if (event == HWC_EVENT_VSYNC) {
        /*
         * No vsync source yet.  SurfaceFlinger falls back to its software
         * vsync thread when eventControl reports the event as unsupported.
         */
        return -EINVAL;
    }
    return -EINVAL;
}

int hwc_blank(hwc_composer_device_1_t* dev, int disp, int blank)
{
    VitaHwc* v = (VitaHwc*)dev;
    struct drm_mode_crtc set;

    if (v == NULL || disp != HWC_DISPLAY_PRIMARY)
        return -EINVAL;

    pthread_mutex_lock(&v->lock);
    if (blank && !v->blank) {
        overlay_hide(v);
        memset(&set, 0, sizeof(set));
        set.crtc_id = v->crtc_id;
        set.fb_id = 0;
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0)
            VITA_LOGW("blank SETCRTC failed: %s", strerror(errno));
        v->mode_set = false;
        v->blank = true;
        /*
         * The CRTC is off.  RMFB also disables a plane that still references
         * the framebuffer, so drop any overlay buffer left by a failed hide.
         */
        overlay_forget(v);
    } else if (!blank && v->blank) {
        v->blank = false;
        if (v->fb_id != 0 && add_connector_fb(v, v->fb_id) != 0)
            VITA_LOGW("unblank SETCRTC failed");
    }
    pthread_mutex_unlock(&v->lock);
    return 0;
}

int hwc_query(hwc_composer_device_1_t* dev, int what, int* value)
{
    VitaHwc* v = (VitaHwc*)dev;

    if (v == NULL || value == NULL)
        return -EINVAL;
    switch (what) {
    case HWC_DISPLAY_WIDTH:
        *value = v->width;
        return 0;
    case HWC_DISPLAY_HEIGHT:
        *value = v->height;
        return 0;
    case HWC_DISPLAY_VSYNC_PERIOD:
        *value = v->mode.vrefresh ? (int)(1000000000u / v->mode.vrefresh)
                                  : 16666667;
        return 0;
    case HWC_DISPLAY_DPI_X:
        *value = v->dpi_x;
        return 0;
    case HWC_DISPLAY_DPI_Y:
        *value = v->dpi_y;
        return 0;
    default:
        return -EINVAL;
    }
}

void hwc_register_procs(hwc_composer_device_1_t* dev, hwc_procs_t const* procs)
{
    VitaHwc* v = (VitaHwc*)dev;

    if (v != NULL)
        v->procs = procs;
}

void hwc_dump(hwc_composer_device_1_t* dev, char* buff, int buff_len)
{
    VitaHwc* v = (VitaHwc*)dev;

    if (buff == NULL || buff_len <= 0)
        return;
    if (v == NULL) {
        snprintf(buff, (size_t)buff_len, "hwcomposer.vita: closed\n");
        return;
    }
    snprintf(buff, (size_t)buff_len,
             "hwcomposer.vita: %dx%d crtc=%u conn=%u fb=%u overlay=%s%s%s\n",
             v->width, v->height, v->crtc_id, v->connector_id, v->fb_id,
             v->overlay_on ? "on"
                           : (v->overlay_available ? "off" : "none"),
             v->overlay_broken ? " broken" : "",
             v->blank ? " blank" : "");
}

int hwc_get_display_configs(hwc_composer_device_1_t* dev, int disp,
                            uint32_t* configs, size_t* numConfigs)
{
    (void)dev;
    if (disp != HWC_DISPLAY_PRIMARY || numConfigs == NULL)
        return -EINVAL;
    if (*numConfigs > 0 && configs != NULL)
        configs[0] = 0;
    *numConfigs = 1;
    return 0;
}

int hwc_get_display_attributes(hwc_composer_device_1_t* dev, int disp,
                               uint32_t config, const uint32_t* attributes,
                               int32_t* values)
{
    VitaHwc* v = (VitaHwc*)dev;

    (void)config;
    if (v == NULL || disp != HWC_DISPLAY_PRIMARY || attributes == NULL ||
        values == NULL)
        return -EINVAL;

    for (int i = 0; attributes[i] != HWC_DISPLAY_NO_ATTRIBUTE; i++) {
        switch (attributes[i]) {
        case HWC_DISPLAY_VSYNC_PERIOD:
            values[i] = v->mode.vrefresh
                            ? (int32_t)(1000000000u / v->mode.vrefresh)
                            : 16666667;
            break;
        case HWC_DISPLAY_WIDTH:
            values[i] = v->width;
            break;
        case HWC_DISPLAY_HEIGHT:
            values[i] = v->height;
            break;
        case HWC_DISPLAY_DPI_X:
            values[i] = v->dpi_x;
            break;
        case HWC_DISPLAY_DPI_Y:
            values[i] = v->dpi_y;
            break;
        default:
            values[i] = 0;
            break;
        }
    }
    return 0;
}

int hwc_device_close(hw_device_t* device)
{
    VitaHwc* v = (VitaHwc*)device;

    if (v == NULL)
        return 0;
    pthread_mutex_lock(&v->lock);
    overlay_hide(v);
    /* RMFB disables the plane if hide failed, so this is always safe. */
    overlay_forget(v);
    if (v->fb_id != 0) {
        remove_fb(v, v->fb_id);
        close_gem(v, v->fb_gem);
    }
    drm_drop_master(v);
    if (v->drm_fd >= 0)
        close(v->drm_fd);
    pthread_mutex_unlock(&v->lock);
    pthread_mutex_destroy(&v->lock);
    free(v);
    return 0;
}

int hwc_device_open(const hw_module_t* module, const char* id,
                    hw_device_t** device)
{
    VitaHwc* v;

    if (id == NULL || strcmp(id, HWC_HARDWARE_COMPOSER) != 0 ||
        module == NULL || device == NULL)
        return -EINVAL;

    v = (VitaHwc*)calloc(1, sizeof(*v));
    if (v == NULL)
        return -ENOMEM;

    v->drm_fd = open(kDrmNode, O_RDWR | O_CLOEXEC);
    if (v->drm_fd < 0) {
        VITA_LOGE("cannot open %s: %s", kDrmNode, strerror(errno));
        free(v);
        return -ENODEV;
    }
    pthread_mutex_init(&v->lock, NULL);
    v->fb_fd = -1;

    if (drm_set_master(v) != 0) {
        close(v->drm_fd);
        pthread_mutex_destroy(&v->lock);
        free(v);
        return -EBUSY;
    }
    if (discover_display(v) != 0) {
        drm_drop_master(v);
        close(v->drm_fd);
        pthread_mutex_destroy(&v->lock);
        free(v);
        return -ENODEV;
    }

    v->overlay_enabled = read_bool_property("vita.hwc.overlay", true);
    v->overlay_rgb = read_bool_property("vita.hwc.overlay.rgb", false);
    if (v->overlay_enabled)
        discover_overlay(v);

    v->device.common.tag = HARDWARE_DEVICE_TAG;
    v->device.common.version = HWC_DEVICE_API_VERSION_1_1;
    v->device.common.module = const_cast<hw_module_t*>(module);
    v->device.common.close = hwc_device_close;
    v->device.prepare = hwc_prepare;
    v->device.set = hwc_set;
    v->device.eventControl = hwc_event_control;
    v->device.blank = hwc_blank;
    v->device.query = hwc_query;
    v->device.registerProcs = hwc_register_procs;
    v->device.dump = hwc_dump;
    v->device.getDisplayConfigs = hwc_get_display_configs;
    v->device.getDisplayAttributes = hwc_get_display_attributes;

    *device = &v->device.common;
    VITA_LOGI("HWC 1.1 opened (overlay %s, rgb %s)",
              v->overlay_available ? "available" : "unavailable",
              v->overlay_rgb ? "on" : "off");
    return 0;
}

hw_module_methods_t g_hwc_methods = {
    .open = hwc_device_open,
};

}  // namespace

extern "C" {

__attribute__((visibility("default"))) hwc_module_t HAL_MODULE_INFO_SYM = {
    {
        HARDWARE_MODULE_TAG,
        HWC_MODULE_API_VERSION_0_1,
        HARDWARE_HAL_API_VERSION,
        HWC_HARDWARE_MODULE_ID,
        "Vita DRM hwcomposer",
        "AndroidOnVita",
        &g_hwc_methods,
        NULL,
        { 0 },
    },
};

}  // extern "C"
