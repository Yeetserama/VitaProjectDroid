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
 * SurfaceFlinger composites every layer with OpenGL ES into the framebuffer
 * target (HWC_FRAMEBUFFER_TARGET), so this HWC only has to put that one buffer
 * on screen.  The target's gralloc handle carries a dma-buf fd and the DRM
 * fourcc that matches the bytes actually in memory.  set() imports the fd,
 * creates a DRM framebuffer and page-flips it on the primary CRTC.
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
const int kFlipTimeoutMs = 1000;
const int kFenceTimeoutMs = 1000;

struct VitaHwc {
    hwc_composer_device_1_t device;
    hwc_procs_t const* procs;

    int drm_fd;
    bool master;
    pthread_mutex_t lock;

    uint32_t crtc_id;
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
    int bpp;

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
         * the CRTC has an active mode.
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
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0)
            continue;
        if (conn.connection != 1 /* DRM_MODE_CONNECTED */ || conn.count_modes == 0)
            continue;

        mode_count = conn.count_modes;
        if (mode_count > (uint32_t)kMaxModes)
            mode_count = (uint32_t)kMaxModes;
        memset(modes, 0, sizeof(modes));
        memset(conn_encoders, 0, sizeof(conn_encoders));
        conn.modes_ptr = (uint64_t)(uintptr_t)modes;
        conn.encoders_ptr = (uint64_t)(uintptr_t)conn_encoders;
        conn.count_modes = mode_count;
        conn.count_encoders = kMaxEncoders;
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0)
            continue;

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

        struct drm_mode_get_encoder enc;
        memset(&enc, 0, sizeof(enc));
        enc.encoder_id = encoder_id;
        if (encoder_id == 0 ||
            xioctl(v->drm_fd, DRM_IOCTL_MODE_GETENCODER, &enc) < 0)
            continue;

        uint32_t crtc_id = enc.crtc_id;
        if (crtc_id == 0) {
            for (uint32_t c = 0; c < count_crtcs; c++) {
                if (enc.possible_crtcs & (1u << c)) {
                    crtc_id = crtcs[c];
                    break;
                }
            }
        }
        if (crtc_id == 0)
            continue;

        v->connector_id = conn.connector_id;
        v->encoder_id = encoder_id;
        v->crtc_id = crtc_id;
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

int hwc_prepare(hwc_composer_device_1_t* dev, size_t numDisplays,
                hwc_display_contents_1_t** displays)
{
    VitaHwc* v = (VitaHwc*)dev;

    if (v == NULL || numDisplays < 1 || displays == NULL)
        return 0;

    for (size_t d = 0; d < numDisplays; d++) {
        hwc_display_contents_1_t* list = displays[d];

        if (list == NULL)
            continue;
        for (size_t i = 0; i < list->numHwLayers; i++) {
            hwc_layer_1_t* layer = &list->hwLayers[i];

            if (layer->compositionType == HWC_FRAMEBUFFER_TARGET) {
                layer->releaseFenceFd = -1;
                continue;
            }
            /*
             * Composition is done by SurfaceFlinger with GLES.  This HWC
             * only owns the framebuffer target.
             */
            layer->compositionType = HWC_FRAMEBUFFER;
            layer->hints = 0;
            layer->releaseFenceFd = -1;
        }
    }
    return 0;
}

int hwc_set(hwc_composer_device_1_t* dev, size_t numDisplays,
            hwc_display_contents_1_t** displays)
{
    VitaHwc* v = (VitaHwc*)dev;
    hwc_display_contents_1_t* list;
    hwc_layer_1_t* target = NULL;

    if (v == NULL || numDisplays < 1 || displays == NULL || displays[0] == NULL)
        return 0;

    list = displays[0];
    for (size_t i = 0; i < list->numHwLayers; i++) {
        if (list->hwLayers[i].compositionType == HWC_FRAMEBUFFER_TARGET) {
            target = &list->hwLayers[i];
            break;
        }
    }
    if (target == NULL)
        return 0;

    if (target->acquireFenceFd >= 0) {
        int ret = wait_fence(target->acquireFenceFd, kFenceTimeoutMs);

        if (ret != 0)
            VITA_LOGW("acquire fence timed out");
        close(target->acquireFenceFd);
        target->acquireFenceFd = -1;
    }

    pthread_mutex_lock(&v->lock);
    if (!v->blank && target->handle != NULL) {
        int ret = present(v, target->handle);

        if (ret != 0)
            VITA_LOGE("present failed: %d", ret);
    }
    pthread_mutex_unlock(&v->lock);

    /*
     * set() is synchronous: it returns only after the flip has completed, so
     * the target buffer is free for SurfaceFlinger to reuse immediately.
     */
    target->releaseFenceFd = -1;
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
        memset(&set, 0, sizeof(set));
        set.crtc_id = v->crtc_id;
        set.fb_id = 0;
        if (xioctl(v->drm_fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0)
            VITA_LOGW("blank SETCRTC failed: %s", strerror(errno));
        v->mode_set = false;
        v->blank = true;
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
             "hwcomposer.vita: %dx%d crtc=%u conn=%u fb=%u%s\n", v->width,
             v->height, v->crtc_id, v->connector_id, v->fb_id,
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
    VITA_LOGI("HWC 1.1 opened");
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
