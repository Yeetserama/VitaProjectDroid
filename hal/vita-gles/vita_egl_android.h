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
 * Android window-system backend for the LinuxOnVita EGL/GLES2 stack.
 *
 * vita_egl.c is portable EGL with GBM, X11 and surfaceless backends.  On
 * Android the native window is an ANativeWindow whose BufferQueue is fed by
 * SurfaceFlinger's FramebufferSurface.  This file owns the dequeue/import/
 * queue cycle and hands the imported GEM handle to vita_gl_ctx_update_surface()
 * so the SGX renders directly into the buffer SurfaceFlinger will page-flip.
 */

#ifndef VITA_EGL_ANDROID_H_
#define VITA_EGL_ANDROID_H_

#include <stddef.h>
#include <stdint.h>

/* EGL_NATIVE_BUFFER_ANDROID, from the Android EGL extension. */
#ifndef EGL_NATIVE_BUFFER_ANDROID
#define EGL_NATIVE_BUFFER_ANDROID 0x3140
#endif

struct ANativeWindow;
struct ANativeWindowBuffer;
struct vita_gl_context;

struct vita_android_surf {
    struct ANativeWindow* window;
    struct ANativeWindowBuffer* buffer;
    int connected;

    uint32_t gem;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t fmt;

    void* map;
    size_t map_size;
};

/*
 * Connects to the window, dequeues the first buffer and imports it.  Returns
 * 0 on success or a negative errno.  On failure the surface is left
 * disconnected.
 */
int vita_android_surface_init(struct vita_android_surf* surf,
                              struct ANativeWindow* window, int drm_fd);

/* Binds the current buffer to the GL context.  Safe to call repeatedly. */
void vita_android_surface_bind(struct vita_android_surf* surf,
                               struct vita_gl_context* gl, int drm_fd);

/*
 * Flushes the GL context, queues the rendered buffer, dequeues the next one
 * and binds it.  Returns 0 on success or a negative errno.
 */
int vita_android_surface_swap(struct vita_android_surf* surf,
                              struct vita_gl_context* gl, int drm_fd);

/* Cancels/closes anything still owned by the surface. */
void vita_android_surface_destroy(struct vita_android_surf* surf, int drm_fd);

/*
 * Creates a vita_egl_image for an Android native buffer.  Used by
 * eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID), which is how SurfaceTexture
 * imports layers as GL_TEXTURE_EXTERNAL_OES textures.
 */
void* vita_android_create_image(int drm_fd, struct ANativeWindowBuffer* buffer);

#endif /* VITA_EGL_ANDROID_H_ */
