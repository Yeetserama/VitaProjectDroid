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

#ifndef VITA_GRALLOC_PRIV_H_
#define VITA_GRALLOC_PRIV_H_

#include <stdint.h>

#include <cutils/native_handle.h>

/*
 * Buffer handle shared by gralloc.vita, hwcomposer.vita and the Android EGL
 * vendor libraries.
 *
 * Android's native_handle_t layout is:
 *
 *     int version, numFds, numInts;
 *     int data[numFds + numInts];
 *
 * vita_handle_t is deliberately a plain C struct with the exact same leading
 * fields, so it can be cast to and from native_handle_t and marshalled over
 * Binder.  The first payload word is the dma-buf fd.  Keeping the handle
 * C-compatible lets the HALs and libEGL_vita be built with either C or C++
 * without pulling in a C++ runtime for the constructor.
 *
 * The fd is a dma-buf.  It is valid in every process that receives the handle,
 * which lets SurfaceFlinger, the HWC and the EGL implementation map the same
 * CDRAM allocation without a per-process GEM handle.  Scanout is done by
 * importing the dma-buf into the HWC's DRM file with PRIME_FD_TO_HANDLE.
 */
/*
 * Payload layout of vita_handle_t.  The enum lives at file scope because C++
 * scopes enumerators declared inside a struct to that struct, while C does
 * not; file scope keeps the header usable from both languages.
 */
enum {
    // 'VITA' in ASCII.  Bumped only if the layout changes.
    VITA_HANDLE_MAGIC = 0x41544956,
    VITA_HANDLE_NUM_FDS = 1,
    VITA_HANDLE_NUM_INTS = 12,

    VITA_HANDLE_FLAG_SCANOUT = 0x00000001,
    VITA_HANDLE_FLAG_CONTIGUOUS = 0x00000002,

    // Payload indices into data[].
    VITA_HANDLE_FD = 0,
    VITA_HANDLE_MAGIC_INDEX,
    VITA_HANDLE_FLAGS,
    VITA_HANDLE_WIDTH,
    VITA_HANDLE_HEIGHT,
    VITA_HANDLE_STRIDE,
    VITA_HANDLE_FORMAT,
    VITA_HANDLE_USAGE,
    VITA_HANDLE_SIZE,
    VITA_HANDLE_OFFSET,
    VITA_HANDLE_BO_TYPE,
    VITA_HANDLE_DRM_FORMAT,
    VITA_HANDLE_RESERVED,
    VITA_HANDLE_NUM_WORDS
};

typedef struct vita_handle_t {
    // Must match native_handle_t.
    int version;
    int numFds;
    int numInts;

    // data[0] is the dma-buf fd, data[1..12] is the integer payload.
    int data[VITA_HANDLE_NUM_WORDS];
} vita_handle_t;

// Keep the C layout identical to native_handle_t's prefix.
typedef char vita_handle_prefix_check[
    (sizeof(vita_handle_t) == (sizeof(native_handle_t) +
                               sizeof(int) * VITA_HANDLE_NUM_WORDS))
        ? 1
        : -1];

static inline int vita_handle_fd(const struct native_handle* h)
{
    return h->data[VITA_HANDLE_FD];
}

static inline const vita_handle_t* vita_handle_const(
    const struct native_handle* h)
{
    return (const vita_handle_t*)h;
}

static inline int vita_handle_validate(const struct native_handle* h)
{
    const vita_handle_t* v;

    if (h == NULL ||
        h->version != (int)sizeof(native_handle_t) ||
        h->numFds != VITA_HANDLE_NUM_FDS ||
        h->numInts != VITA_HANDLE_NUM_INTS) {
        return 0;
    }
    v = (const vita_handle_t*)h;
    return v->data[VITA_HANDLE_MAGIC_INDEX] == VITA_HANDLE_MAGIC &&
           v->data[VITA_HANDLE_FD] >= 0;
}

static inline int vita_handle_is_scanout(const struct native_handle* h)
{
    return vita_handle_validate(h) &&
           (((const vita_handle_t*)h)->data[VITA_HANDLE_FLAGS] &
            VITA_HANDLE_FLAG_SCANOUT);
}

static inline void vita_handle_init(vita_handle_t* h)
{
    h->version = (int)sizeof(native_handle_t);
    h->numFds = VITA_HANDLE_NUM_FDS;
    h->numInts = VITA_HANDLE_NUM_INTS;
    h->data[VITA_HANDLE_MAGIC_INDEX] = VITA_HANDLE_MAGIC;
}

/*
 * BO types as understood by DRM_IOCTL_VITA_GEM_INFO.  The values are part of
 * the LinuxOnVita UAPI (drm/vita_drm.h); keep them in sync.
 */
#ifndef VITA_GEM_BO_SCANOUT
#define VITA_GEM_BO_SCANOUT 1
#endif
#ifndef VITA_GEM_BO_3D_HEAP
#define VITA_GEM_BO_3D_HEAP 2
#endif
#ifndef VITA_GEM_BO_DRAM
#define VITA_GEM_BO_DRAM 3
#endif

/*
 * DRM formats are duplicated here so the header does not depend on the DRM
 * UAPI include path.  The numeric values are stable Linux fourcc codes.
 */
#ifndef VITA_DRM_FORMAT_ARGB8888
#define VITA_DRM_FORMAT_ARGB8888 0x34325241 /* 'AR24' */
#endif
#ifndef VITA_DRM_FORMAT_XRGB8888
#define VITA_DRM_FORMAT_XRGB8888 0x34325258 /* 'XR24' */
#endif
#ifndef VITA_DRM_FORMAT_ABGR8888
#define VITA_DRM_FORMAT_ABGR8888 0x34324241 /* 'AB24' */
#endif
#ifndef VITA_DRM_FORMAT_XBGR8888
#define VITA_DRM_FORMAT_XBGR8888 0x34324258 /* 'XB24' */
#endif
#ifndef VITA_DRM_FORMAT_RGB565
#define VITA_DRM_FORMAT_RGB565 0x36314752 /* 'RG16' */
#endif
#ifndef VITA_DRM_FORMAT_BGR565
#define VITA_DRM_FORMAT_BGR565 0x36314742 /* 'BG16' */
#endif
#ifndef VITA_DRM_FORMAT_YVU420
#define VITA_DRM_FORMAT_YVU420 0x32315659 /* 'YV12' */
#endif

#endif /* VITA_GRALLOC_PRIV_H_ */
