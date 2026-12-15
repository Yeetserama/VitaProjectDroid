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
 * gralloc.vita - DRM dumb-buffer allocator for Android 4.2.2 on the Vita.
 *
 * Every buffer is allocated as a DRM dumb buffer.  The Vita DRM driver backs
 * dumb buffers with the 64 MB CDRAM pool reserved by the LinuxOnVita device
 * tree, which is the memory the SGX543 can scan out and render into.  The
 * buffer is exported as a dma-buf and the GEM handle is dropped immediately;
 * Android only ever sees the dma-buf fd, which survives Binder transport
 * between SurfaceFlinger, applications, the HWC and the EGL driver.
 *
 * The Android pixel format is kept separate from the DRM fourcc.  The DRM
 * fourcc describes the byte order actually present in memory:
 *
 *   software GLES writes RGBA_8888 as R,G,B,A  -> DRM_FORMAT_ABGR8888
 *   SGX543 writes ARGB8888 as B,G,R,A          -> DRM_FORMAT_ARGB8888
 *
 * vita.gles.mode selects the renderer.  The HWC reads the fourcc stored in
 * the handle, so the software (stage 1/2) and SGX (stage 3) paths stay
 * consistent without guessing.
 */

#define LOG_TAG "gralloc.vita"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>

#include <hardware/gralloc.h>
#include <hardware/hardware.h>

#include "vita_gralloc_priv.h"
#include "vita_log.h"

namespace {

const char kDrmNode[] = "/dev/dri/card0";

int g_drm_fd = -1;
pthread_once_t g_drm_once = PTHREAD_ONCE_INIT;
int g_use_sgx = -1;

/*
 * CPU mappings are cached per dma-buf fd.  The same buffer is locked once per
 * frame by SurfaceFlinger and libagl, so re-mmaping every frame would add
 * unnecessary VMA churn.  Fd numbers are unique within a process while the
 * handle is alive, which is the lifetime this cache tracks.
 */
struct VitaMapping {
    int fd;
    void* addr;
    size_t size;
};
const int kMaxMappings = 64;
VitaMapping g_mappings[kMaxMappings];
pthread_mutex_t g_mapping_lock = PTHREAD_MUTEX_INITIALIZER;

void open_drm_once()
{
    g_drm_fd = open(kDrmNode, O_RDWR | O_CLOEXEC);
    if (g_drm_fd < 0) {
        VITA_LOGE("cannot open %s: %s", kDrmNode, strerror(errno));
    }
}

int drm_fd()
{
    pthread_once(&g_drm_once, open_drm_once);
    return g_drm_fd;
}

bool sgx_renderer()
{
    if (g_use_sgx < 0) {
        char value[PROP_VALUE_MAX] = { 0 };
        int len = __system_property_get("vita.gles.mode", value);
        g_use_sgx = (len > 0 && strcmp(value, "sgx") == 0) ? 1 : 0;
    }
    return g_use_sgx != 0;
}

int bytes_per_pixel(int format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
    case HAL_PIXEL_FORMAT_BGRA_8888:
        return 4;
    case HAL_PIXEL_FORMAT_RGB_565:
        return 2;
    default:
        return 0;
    }
}

/*
 * Pick the DRM fourcc that matches the bytes this renderer will leave in the
 * buffer.  The HWC uses this to program the IFTU without converting pixels.
 */
unsigned int drm_format_for(int format)
{
    switch (format) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
        return sgx_renderer() ? VITA_DRM_FORMAT_ARGB8888
                              : VITA_DRM_FORMAT_ABGR8888;
    case HAL_PIXEL_FORMAT_RGBX_8888:
        return sgx_renderer() ? VITA_DRM_FORMAT_XRGB8888
                              : VITA_DRM_FORMAT_XBGR8888;
    case HAL_PIXEL_FORMAT_BGRA_8888:
        // Android BGRA_8888 is B,G,R,A in memory, which is the SGX layout.
        return VITA_DRM_FORMAT_ARGB8888;
    case HAL_PIXEL_FORMAT_RGB_565:
        return VITA_DRM_FORMAT_RGB565;
    case HAL_PIXEL_FORMAT_YV12:
        // Android YV12 is Y, then V, then U, matching DRM_FORMAT_YVU420.
        return VITA_DRM_FORMAT_YVU420;
    default:
        return 0;
    }
}

int vita_alloc(int w, int h, int format, int usage,
               vita_handle_t** out_handle, int* out_stride)
{
    int fd = drm_fd();
    bool is_yv12 = (format == HAL_PIXEL_FORMAT_YV12);
    int bpp = is_yv12 ? 1 : bytes_per_pixel(format);
    struct drm_mode_create_dumb create;
    struct drm_prime_handle prime;
    struct drm_gem_close close_req;
    vita_handle_t* handle;
    unsigned int drm_format = drm_format_for(format);
    int stride_px;

    if (fd < 0)
        return -ENODEV;
    if (out_handle == NULL || out_stride == NULL)
        return -EINVAL;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || bpp == 0)
        return -EINVAL;
    if (is_yv12 && ((w & 1) || (h & 1)))
        return -EINVAL;
    if (drm_format == 0)
        return -EINVAL;
    if (usage & GRALLOC_USAGE_PROTECTED)
        return -EINVAL;

    memset(&create, 0, sizeof(create));
    create.width = (uint32_t)w;
    /*
     * A YV12 frame is a WxH luma plane followed by two (W/2)x(H/2) chroma
     * planes.  A DRM dumb buffer is physically linear, so allocate one buffer
     * tall enough for all three planes and let the HWC describe the chroma
     * offsets to ADDFB2.  The kernel aligns 8-bpp pitches to 32 bytes, which
     * keeps chroma_pitch = luma_pitch / 2 (a multiple of 16) valid.
     */
    create.height = is_yv12 ? (uint32_t)(h + h / 2) : (uint32_t)h;
    create.bpp = (uint32_t)(bpp * 8);

    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) < 0) {
        int err = -errno;

        VITA_LOGE("CREATE_DUMB %dx%d bpp=%d failed: %s", w, h, bpp * 8,
                  strerror(errno));
        return err;
    }
    if (is_yv12 && (create.pitch & 1U)) {
        memset(&close_req, 0, sizeof(close_req));
        close_req.handle = create.handle;
        ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close_req);
        VITA_LOGE("YV12 pitch %u is not even", create.pitch);
        return -EINVAL;
    }

    memset(&prime, 0, sizeof(prime));
    prime.handle = create.handle;
    prime.flags = DRM_CLOEXEC | DRM_RDWR;
    prime.fd = -1;
    if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) < 0) {
        int err = -errno;

        VITA_LOGE("PRIME_HANDLE_TO_FD failed: %s", strerror(errno));
        memset(&close_req, 0, sizeof(close_req));
        close_req.handle = create.handle;
        ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close_req);
        return err;
    }

    /*
     * The dma-buf keeps the underlying GEM object alive.  Dropping the handle
     * now means the only user-visible reference is the fd in the handle.
     */
    memset(&close_req, 0, sizeof(close_req));
    close_req.handle = create.handle;
    ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close_req);

    handle = (vita_handle_t*)calloc(1, sizeof(*handle));
    if (handle == NULL) {
        close(prime.fd);
        return -ENOMEM;
    }

    vita_handle_init(handle);
    stride_px = (int)(create.pitch / (uint32_t)bpp);
    handle->data[VITA_HANDLE_FD] = prime.fd;
    handle->data[VITA_HANDLE_FLAGS] =
        (usage & (GRALLOC_USAGE_HW_FB | GRALLOC_USAGE_HW_COMPOSER |
                  GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE))
            ? VITA_HANDLE_FLAG_SCANOUT
            : VITA_HANDLE_FLAG_CONTIGUOUS;
    handle->data[VITA_HANDLE_WIDTH] = w;
    handle->data[VITA_HANDLE_HEIGHT] = h;
    handle->data[VITA_HANDLE_STRIDE] = stride_px;
    handle->data[VITA_HANDLE_FORMAT] = format;
    handle->data[VITA_HANDLE_USAGE] = usage;
    handle->data[VITA_HANDLE_SIZE] = (int)create.size;
    handle->data[VITA_HANDLE_OFFSET] = 0;
    handle->data[VITA_HANDLE_BO_TYPE] = VITA_GEM_BO_SCANOUT;
    handle->data[VITA_HANDLE_DRM_FORMAT] = (int)drm_format;
    handle->data[VITA_HANDLE_RESERVED] = 0;

    *out_handle = handle;
    *out_stride = stride_px;
    VITA_LOGD("alloc %dx%d fmt=%d usage=0x%x stride=%d size=%llu fd=%d",
              w, h, format, usage, stride_px,
              (unsigned long long)create.size, prime.fd);
    return 0;
}

int vita_free(vita_handle_t* handle)
{
    int fd;
    int i;

    if (!vita_handle_validate((native_handle_t*)handle))
        return -EINVAL;

    fd = handle->data[VITA_HANDLE_FD];
    pthread_mutex_lock(&g_mapping_lock);
    for (i = 0; i < kMaxMappings; i++) {
        if (g_mappings[i].fd == fd && g_mappings[i].addr != NULL) {
            munmap(g_mappings[i].addr, g_mappings[i].size);
            g_mappings[i].addr = NULL;
            g_mappings[i].size = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_mapping_lock);

    close(fd);
    free(handle);
    return 0;
}

int vita_lock(vita_handle_t* handle, int usage, int l, int t, int w, int h,
              void** vaddr)
{
    void* map = MAP_FAILED;
    size_t size;
    int i;

    (void)usage;
    if (!vita_handle_validate((native_handle_t*)handle) || vaddr == NULL)
        return -EINVAL;
    if (l < 0 || t < 0 || w < 0 || h < 0)
        return -EINVAL;
    if (l + w > handle->data[VITA_HANDLE_WIDTH] ||
        t + h > handle->data[VITA_HANDLE_HEIGHT])
        return -EINVAL;

    size = (size_t)handle->data[VITA_HANDLE_SIZE];
    pthread_mutex_lock(&g_mapping_lock);

    for (i = 0; i < kMaxMappings; i++) {
        if (g_mappings[i].fd == handle->data[VITA_HANDLE_FD] &&
            g_mappings[i].addr != NULL) {
            *vaddr = g_mappings[i].addr;
            pthread_mutex_unlock(&g_mapping_lock);
            return 0;
        }
    }

    for (i = 0; i < kMaxMappings; i++) {
        if (g_mappings[i].addr == NULL)
            break;
    }
    if (i == kMaxMappings) {
        pthread_mutex_unlock(&g_mapping_lock);
        return -ENOMEM;
    }

    map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
               handle->data[VITA_HANDLE_FD], 0);
    if (map == MAP_FAILED) {
        int err = -errno;

        VITA_LOGE("mmap(%d, %zu) failed: %s", handle->data[VITA_HANDLE_FD],
                  size, strerror(errno));
        pthread_mutex_unlock(&g_mapping_lock);
        return err;
    }

    g_mappings[i].fd = handle->data[VITA_HANDLE_FD];
    g_mappings[i].addr = map;
    g_mappings[i].size = size;
    *vaddr = map;
    pthread_mutex_unlock(&g_mapping_lock);
    return 0;
}

int vita_unlock(vita_handle_t* handle)
{
    if (!vita_handle_validate((native_handle_t*)handle))
        return -EINVAL;
    /*
     * The mapping is cached per dma-buf fd so repeated per-frame locks do not
     * churn the VMA list.  It is released in vita_free().
     */
    return 0;
}

int vita_register_buffer(gralloc_module_t const* module, buffer_handle_t handle)
{
    (void)module;
    return vita_handle_validate((native_handle_t*)handle) ? 0 : -EINVAL;
}

int vita_unregister_buffer(gralloc_module_t const* module,
                           buffer_handle_t handle)
{
    (void)module;
    (void)handle;
    return 0;
}

int vita_lock_wrapper(gralloc_module_t const* module, buffer_handle_t handle,
                      int usage, int l, int t, int w, int h, void** vaddr)
{
    (void)module;
    return vita_lock((vita_handle_t*)handle, usage, l, t, w, h, vaddr);
}

int vita_unlock_wrapper(gralloc_module_t const* module, buffer_handle_t handle)
{
    (void)module;
    return vita_unlock((vita_handle_t*)handle);
}

int vita_perform(struct gralloc_module_t const* module, int operation, ...)
{
    (void)module;
    (void)operation;
    return -EINVAL;
}

int vita_alloc_device_alloc(alloc_device_t* dev, int w, int h, int format,
                            int usage, buffer_handle_t* handle, int* stride)
{
    vita_handle_t* vh = NULL;
    int err;

    (void)dev;
    err = vita_alloc(w, h, format, usage, &vh, stride);
    if (err != 0)
        return err;
    *handle = (buffer_handle_t)vh;
    return 0;
}

int vita_alloc_device_free(alloc_device_t* dev, buffer_handle_t handle)
{
    (void)dev;
    return vita_free((vita_handle_t*)handle);
}

void vita_alloc_device_dump(alloc_device_t* dev, char* buff, int buff_len)
{
    (void)dev;
    if (buff != NULL && buff_len > 0)
        snprintf(buff, (size_t)buff_len,
                 "gralloc.vita: DRM dumb buffers, 64 MB CDRAM pool\n");
}

int vita_device_close(hw_device_t* device)
{
    free(device);
    return 0;
}

int vita_gralloc_open(const hw_module_t* module, const char* id,
                      hw_device_t** device)
{
    alloc_device_t* dev;

    if (id == NULL || strcmp(id, GRALLOC_HARDWARE_GPU0) != 0)
        return -EINVAL;
    if (module == NULL || device == NULL)
        return -EINVAL;

    dev = (alloc_device_t*)calloc(1, sizeof(*dev));
    if (dev == NULL)
        return -ENOMEM;

    dev->common.tag = HARDWARE_DEVICE_TAG;
    dev->common.version = 0;
    dev->common.module = const_cast<hw_module_t*>(module);
    dev->common.close = vita_device_close;
    dev->alloc = vita_alloc_device_alloc;
    dev->free = vita_alloc_device_free;
    dev->dump = vita_alloc_device_dump;

    *device = &dev->common;
    return 0;
}

hw_module_methods_t g_gralloc_methods = {
    .open = vita_gralloc_open,
};

}  // namespace

/*
 * HAL module descriptor.  C linkage is required: libhardware resolves this
 * symbol by name.
 */
extern "C" {

__attribute__((visibility("default"))) gralloc_module_t HAL_MODULE_INFO_SYM = {
    {
        HARDWARE_MODULE_TAG,
        HARDWARE_MODULE_API_VERSION(0, 1),
        HARDWARE_HAL_API_VERSION,
        GRALLOC_HARDWARE_MODULE_ID,
        "Vita DRM gralloc",
        "AndroidOnVita",
        &g_gralloc_methods,
        NULL,
        { 0 },
    },
    vita_register_buffer,
    vita_unregister_buffer,
    vita_lock_wrapper,
    vita_unlock_wrapper,
    vita_perform,
    { NULL },
};

}  // extern "C"
