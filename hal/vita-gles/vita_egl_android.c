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
 * Android ANativeWindow backend for the LinuxOnVita EGL/GLES2 stack.
 *
 * Buffers come from gralloc.vita as dma-buf fds.  Each dequeued buffer is
 * imported into the DRM file with PRIME_FD_TO_HANDLE and passed to the SGX
 * context as the render target, so SurfaceFlinger composites straight into
 * the CDRAM buffer that hwcomposer.vita page-flips.
 *
 * The SGX 3D submission is synchronous: vita_gl_ctx_flush() returns after the
 * driver has completed the scene, so queueBuffer() can pass -1 as the release
 * fence.  Acquire fences are waited on by the deprecated dequeue helper before
 * the buffer is imported.
 */

#define LOG_TAG "vita-egl"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <hardware/gralloc.h>
#include <system/graphics.h>
#include <system/window.h>

#include "vita_gl_internal.h"
#include "vita_gralloc_priv.h"

#include "vita_egl_android.h"

/* EGL_NATIVE_BUFFER_ANDROID, from the Android EGL extension. */
#ifndef EGL_NATIVE_BUFFER_ANDROID
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
#endif

static int android_ioctl(int fd, unsigned long request, void* arg)
{
    int ret;

    do {
        ret = ioctl(fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    return ret;
}

static int import_gem(int drm_fd, int fd, uint32_t* gem)
{
    struct drm_prime_handle prime;

    memset(&prime, 0, sizeof(prime));
    prime.fd = fd;
    if (android_ioctl(drm_fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime) < 0)
        return -errno;
    if (prime.handle == 0)
        return -EINVAL;
    *gem = prime.handle;
    return 0;
}

static void close_gem(int drm_fd, uint32_t gem)
{
    struct drm_gem_close close_req;

    if (gem == 0)
        return;
    memset(&close_req, 0, sizeof(close_req));
    close_req.handle = gem;
    android_ioctl(drm_fd, DRM_IOCTL_GEM_CLOSE, &close_req);
}

/*
 * vita_gl_ctx_update_surface() takes the PTLA pixel format, not a DRM fourcc.
 * The SGX always writes ARGB8888 words; the matching DRM fourcc is chosen by
 * gralloc.vita so the scanout engine interprets the bytes the same way.
 */
static uint32_t ptla_format_for(int android_format, uint32_t* bpp)
{
    switch (android_format) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
    case HAL_PIXEL_FORMAT_BGRA_8888:
        *bpp = 4;
        return VITA_PTLA_FMT_ARGB8888;
    case HAL_PIXEL_FORMAT_RGB_565:
        *bpp = 2;
        return VITA_PTLA_FMT_RGB565;
    default:
        *bpp = 0;
        return 0;
    }
}

static uint32_t texture_format_for(int android_format, int drm_format)
{
    /*
     * Prefer the DRM fourcc recorded by gralloc.vita: it describes the
     * actual byte order in memory.  vita.gles.mode makes gralloc allocate
     * ARGB8888 dumb buffers for the SGX, while the stock software renderer
     * allocates RGBA8888 dumb buffers.  Both are HAL_PIXEL_FORMAT_RGBA_8888
     * at the Android API level, so the Android format alone is ambiguous.
     */
    switch (drm_format) {
    case VITA_DRM_FORMAT_ARGB8888:
        return VITA_PTLA_FMT_ARGB8888;
    case VITA_DRM_FORMAT_ABGR8888:
        return VITA_TEX_FMT_ABGR8888;
    case VITA_DRM_FORMAT_XRGB8888:
    case VITA_DRM_FORMAT_XBGR8888:
        return (drm_format == VITA_DRM_FORMAT_XRGB8888)
                   ? VITA_PTLA_FMT_ARGB8888
                   : VITA_TEX_FMT_ABGR8888;
    case VITA_DRM_FORMAT_RGB565:
        return VITA_PTLA_FMT_RGB565;
    default:
        break;
    }

    switch (android_format) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
        /*
         * Android RGBA_8888 stores R,G,B,A bytes.  The SGX texture engine
         * calls that layout ABGR8888 (A in the high byte).
         */
        return VITA_TEX_FMT_ABGR8888;
    case HAL_PIXEL_FORMAT_BGRA_8888:
        return VITA_PTLA_FMT_ARGB8888;
    case HAL_PIXEL_FORMAT_RGB_565:
        return VITA_PTLA_FMT_RGB565;
    default:
        return VITA_TEX_FMT_ABGR8888;
    }
}

static int surface_format(const struct ANativeWindowBuffer* buffer,
                          const vita_handle_t* handle, uint32_t* format,
                          uint32_t* stride)
{
    int android_format = buffer->format ? buffer->format
                                       : handle->data[VITA_HANDLE_FORMAT];
    uint32_t bpp = 0;
    uint32_t fmt = ptla_format_for(android_format, &bpp);

    if (fmt == 0)
        return -EINVAL;
    *format = fmt;
    *stride = buffer->stride > 0 ? (uint32_t)buffer->stride
                                 : (uint32_t)handle->data[VITA_HANDLE_STRIDE];
    /*
     * vita_gl_ctx_update_surface() passes this to the driver as dst_stride,
     * which is a byte pitch.  ANativeWindowBuffer.stride is in pixels.
     */
    *stride *= bpp;
    return *stride > 0 ? 0 : -EINVAL;
}

static int dequeue_buffer(struct vita_android_surf* surf, int drm_fd)
{
    struct ANativeWindowBuffer* buffer = NULL;
    const vita_handle_t* handle;
    uint32_t gem = 0;
    uint32_t fmt = 0;
    uint32_t stride = 0;
    void* map;
    size_t size;
    int fd;
    int err;

    err = native_window_dequeue_buffer_and_wait(surf->window, &buffer);
    if (err != 0) {
        fprintf(stderr, "[vita-egl] dequeueBuffer failed: %d\n", err);
        return err;
    }
    if (buffer == NULL || buffer->handle == NULL ||
        !vita_handle_validate(buffer->handle)) {
        fprintf(stderr, "[vita-egl] dequeued buffer has no vita handle\n");
        surf->window->cancelBuffer(surf->window, buffer, -1);
        return -EINVAL;
    }

    handle = (const vita_handle_t*)buffer->handle;
    fd = handle->data[VITA_HANDLE_FD];
    size = (size_t)handle->data[VITA_HANDLE_SIZE];
    if (fd < 0 || size == 0) {
        surf->window->cancelBuffer(surf->window, buffer, -1);
        return -EINVAL;
    }
    if (surface_format(buffer, handle, &fmt, &stride) < 0) {
        fprintf(stderr, "[vita-egl] unsupported buffer format %d\n",
                buffer->format);
        surf->window->cancelBuffer(surf->window, buffer, -1);
        return -EINVAL;
    }

    err = import_gem(drm_fd, fd, &gem);
    if (err != 0) {
        fprintf(stderr, "[vita-egl] PRIME_FD_TO_HANDLE(%d) failed: %s\n", fd,
                strerror(-err));
        surf->window->cancelBuffer(surf->window, buffer, -1);
        return err;
    }

    map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        fprintf(stderr, "[vita-egl] mmap(%d, %zu) failed: %s\n", fd, size,
                strerror(errno));
        close_gem(drm_fd, gem);
        surf->window->cancelBuffer(surf->window, buffer, -1);
        return -errno;
    }

    surf->buffer = buffer;
    surf->gem = gem;
    surf->map = map;
    surf->map_size = size;
    surf->width = (uint32_t)buffer->width;
    surf->height = (uint32_t)buffer->height;
    surf->stride = stride;
    surf->fmt = fmt;
    return 0;
}

int vita_android_surface_init(struct vita_android_surf* surf,
                              struct ANativeWindow* window, int drm_fd)
{
    int width = 0;
    int height = 0;
    int format = 0;
    int err;

    if (surf == NULL || window == NULL || drm_fd < 0)
        return -EINVAL;
    memset(surf, 0, sizeof(*surf));

    if (window->common.magic != ANDROID_NATIVE_WINDOW_MAGIC) {
        fprintf(stderr, "[vita-egl] %p is not an ANativeWindow\n", window);
        return -EINVAL;
    }
    if (window->query(window, NATIVE_WINDOW_WIDTH, &width) < 0 ||
        window->query(window, NATIVE_WINDOW_HEIGHT, &height) < 0) {
        fprintf(stderr, "[vita-egl] cannot query window geometry\n");
        return -EINVAL;
    }
    if (window->query(window, NATIVE_WINDOW_FORMAT, &format) < 0)
        format = HAL_PIXEL_FORMAT_RGBA_8888;

    /*
     * The framebuffer target is rendered by GLES and consumed by the HWC.
     * SurfaceFlinger already set these bits on the consumer side; setting
     * them again on the producer side keeps the usage that reaches gralloc
     * explicit.
     */
    native_window_set_usage(window, GRALLOC_USAGE_HW_FB |
                                        GRALLOC_USAGE_HW_RENDER |
                                        GRALLOC_USAGE_HW_COMPOSER);
    native_window_set_buffers_format(window, format);

    err = native_window_api_connect(window, NATIVE_WINDOW_API_EGL);
    if (err != 0) {
        fprintf(stderr, "[vita-egl] native_window_api_connect failed: %d\n",
                err);
        return err;
    }
    surf->window = window;
    surf->connected = 1;

    err = dequeue_buffer(surf, drm_fd);
    if (err != 0) {
        native_window_api_disconnect(window, NATIVE_WINDOW_API_EGL);
        surf->window = NULL;
        surf->connected = 0;
        return err;
    }
    return 0;
}

void vita_android_surface_bind(struct vita_android_surf* surf,
                               struct vita_gl_context* gl, int drm_fd)
{
    if (surf == NULL || surf->gem == 0 || gl == NULL)
        return;
    /*
     * make_current also initializes the context's DRM file and stream BO on
     * the first call, which update_surface() alone does not do.
     */
    vita_gl_ctx_make_current(gl, drm_fd, surf->gem, surf->stride, surf->fmt,
                             surf->width, surf->height, surf->map);
}

int vita_android_surface_swap(struct vita_android_surf* surf,
                              struct vita_gl_context* gl, int drm_fd)
{
    int err;

    if (surf == NULL || surf->window == NULL || surf->buffer == NULL)
        return -EINVAL;

    /*
     * Submit and wait for the scene before handing the buffer to the display.
     * The driver's submit path is synchronous, so there is no fence to pass.
     */
    if (gl != NULL)
        vita_gl_ctx_flush(gl);

    err = surf->window->queueBuffer(surf->window, surf->buffer, -1);
    if (err != 0) {
        fprintf(stderr, "[vita-egl] queueBuffer failed: %d\n", err);
        return err;
    }

    if (surf->map != NULL)
        munmap(surf->map, surf->map_size);
    close_gem(drm_fd, surf->gem);
    surf->buffer = NULL;
    surf->gem = 0;
    surf->map = NULL;
    surf->map_size = 0;

    err = dequeue_buffer(surf, drm_fd);
    if (err != 0)
        return err;

    /* Make the next back buffer current for the following frame. */
    vita_android_surface_bind(surf, gl, drm_fd);
    return 0;
}

void vita_android_surface_destroy(struct vita_android_surf* surf, int drm_fd)
{
    if (surf == NULL)
        return;
    if (surf->window != NULL && surf->buffer != NULL)
        surf->window->cancelBuffer(surf->window, surf->buffer, -1);
    surf->buffer = NULL;
    if (surf->map != NULL)
        munmap(surf->map, surf->map_size);
    surf->map = NULL;
    surf->map_size = 0;
    close_gem(drm_fd, surf->gem);
    surf->gem = 0;
    if (surf->window != NULL && surf->connected) {
        native_window_api_disconnect(surf->window, NATIVE_WINDOW_API_EGL);
        surf->connected = 0;
    }
    surf->window = NULL;
}

void* vita_android_create_image(int drm_fd, struct ANativeWindowBuffer* buffer)
{
    const vita_handle_t* handle;
    struct drm_vita_gem_info info;
    struct vita_egl_image* image;
    uint32_t gem = 0;
    uint32_t bpp = 0;
    uint32_t format;
    int fd;

    if (buffer == NULL || buffer->handle == NULL ||
        !vita_handle_validate(buffer->handle))
        return NULL;

    handle = (const vita_handle_t*)buffer->handle;
    fd = handle->data[VITA_HANDLE_FD];
    if (fd < 0)
        return NULL;
    format = buffer->format ? buffer->format
                            : handle->data[VITA_HANDLE_FORMAT];
    if (ptla_format_for(format, &bpp) == 0 || bpp == 0)
        return NULL;
    if (import_gem(drm_fd, fd, &gem) != 0)
        return NULL;

    memset(&info, 0, sizeof(info));
    info.handle = gem;
    if (android_ioctl(drm_fd, DRM_IOCTL_VITA_GEM_INFO, &info) < 0 ||
        info.sgx_va == 0) {
        fprintf(stderr, "[vita-egl] buffer is not SGX-addressable\n");
        close_gem(drm_fd, gem);
        return NULL;
    }

    image = (struct vita_egl_image*)calloc(1, sizeof(*image));
    if (image == NULL) {
        close_gem(drm_fd, gem);
        return NULL;
    }

    image->magic = VITA_EGL_IMAGE_MAGIC;
    image->drm_fd = drm_fd;
    image->gem_handle = gem;
    image->sgx_va = info.sgx_va;
    image->width = (uint32_t)buffer->width;
    image->height = (uint32_t)buffer->height;
    image->stride = (uint32_t)(buffer->stride > 0
                                   ? buffer->stride
                                   : handle->data[VITA_HANDLE_STRIDE]) *
                    bpp;
    image->offset = 0;
    image->hw_fmt = texture_format_for(format,
                                       handle->data[VITA_HANDLE_DRM_FORMAT]);
    image->owns_handle = 1;
    return image;
}
