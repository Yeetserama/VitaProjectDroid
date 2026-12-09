# Vita GL/EGL vendor libraries

This directory adds the Android window-system glue for LinuxOnVita's SGX543
userspace stack. The actual GL/EGL implementation is vendored under
`third_party/linuxonvita/tools/vita-gles/` at LinuxOnVita commit `56a3074`
(2026-12-08, v1.8.0 line, includes the 3D/GLES2 work).

The output is the Android 4.2.2 EGL vendor triple:

| Module | File | Installed as |
| --- | --- | --- |
| `EGL_vita` | `libEGL_vita.so` | `/system/lib/egl/libEGL_vita.so` + `/system/lib/libEGL_vita.so` |
| `GLESv2_vita` | `libGLESv2_vita.so` | `/system/lib/egl/libGLESv2_vita.so` + `/system/lib/libGLESv2_vita.so` |
| `GLESv1_CM_vita` | `libGLESv1_CM_vita.so` | `/system/lib/egl/libGLESv1_CM_vita.so` + `/system/lib/libGLESv1_CM_vita.so` |

`scripts/build-hals.sh` builds them with `ndk-build`. Stage 3 installs them and
points `/system/lib/egl/egl.cfg` at the `vita` tag. See
[`docs/gpu-integration.md`](../../docs/gpu-integration.md) for the full boot,
format, and loader design.

## Android-only sources

### `vita_egl_android.c` / `.h`

Implements the `ANativeWindow` backend used by `vita_egl.c` when compiled with
`-DVITA_GL_ANDROID`:

- `vita_android_surface_init()` connects to the BufferQueue, forces the
  framebuffer usage bits, dequeues the first buffer, imports its dma-buf with
  `DRM_IOCTL_PRIME_FD_TO_HANDLE`, and maps it for the SGX context.
- `vita_android_surface_bind()` calls `vita_gl_ctx_make_current()` with the
  imported GEM handle and byte pitch.
- `vita_android_surface_swap()` flushes the scene, calls `queueBuffer(...,
  -1)` because the driver submit is synchronous, then dequeues the next back
  buffer.
- `vita_android_create_image()` implements
  `EGL_NATIVE_BUFFER_ANDROID` for `eglCreateImageKHR()`. It uses the
  `vita_handle_t`'s DRM fourcc to choose the SGX texture format, so
  `RGBA_8888` buffers are sampled correctly whether they were written by the
  software renderer or by the SGX.

The Android buffer ABI is described in `hal/common/vita_gralloc_priv.h`
(one dma-buf fd and twelve payload ints). The EGL surface does not blit: it
renders straight into the gralloc dumb buffer that the HWC will scan out.

### `vita_gl1_android_shim.c`

`vita_gl1.c` is a GLX/desktop-GL compatibility layer, not a complete GLES1
implementation. SurfaceFlinger 4.2.2's `GLES11RenderEngine` still needs the
fixed-point and OES entry points that Android's `libGLESv1_CM` normally
exports. The shim supplies:

- `glColor4x`, `glClearColorx`, `glClearDepthx`, `glDepthRangex`,
  `glFogx[v]`, `glFrustumx`, `glOrthox`, `glRotatex`, `glScalex`,
  `glTranslatex`, `glMultiTexCoord4x`, `glTexEnvx[v]`, `glTexParameterx`,
  `glGetFixedv`, `glGetTexParameterxv`;
- OES framebuffer aliases (`glBindFramebufferOES`, etc.);
- a few desktop-only extern wrappers (`glClearDepth`, `glDepthRange`,
  `glMultiTexCoord2f`) that the fixed-function layer calls internally.

No GLES1 state machine is duplicated here. The shim only forwards to the
vendored implementation; `libGLESv1_CM_vita.so` links `libGLESv2_vita.so` for
the underlying GLES2 exports.

## Local deltas from upstream LinuxOnVita

These changes are applied directly to the vendored files. They are small and
kept next to the upstream code so the stack can be re-vendored by diffing this
directory against `tools/vita-gles/` at the pinned commit.

### `third_party/linuxonvita/tools/vita-gles/vita_egl.c`

1. Include `<sys/system_properties.h>` on Android and declare
   `__system_property_set` explicitly; API 17's header declares only the
   getter, although libc exports both.
2. Add `VITA_PLAT_ANDROID` and `VITA_SURF_ANDROID` and the
   `struct vita_android_surf` field in the display/surface objects.
3. `eglGetDisplay()` on Android ignores `display_id`, requests a surfaceless
   platform display, marks it `VITA_PLAT_ANDROID`, and sets
   `vita.gles.mode=sgx` (gralloc uses this to pick the scanout byte order).
4. `eglCreateWindowSurface()` treats the native window as an `ANativeWindow`,
   initializes the BufferQueue path, and tags the surface as
   `VITA_SURF_ANDROID`.
5. `bind_surface_to_gl()`, `eglMakeCurrent()`, `eglSwapBuffers()`, and
   `eglDestroySurface()` dispatch to the Android helpers.
6. `eglCreateImageKHR()` accepts `EGL_NATIVE_BUFFER_ANDROID` with an
   `ANativeWindowBuffer*` and calls `vita_android_create_image()`.
7. `eglGetConfigAttrib(EGL_NATIVE_VISUAL_ID)` returns
   `HAL_PIXEL_FORMAT_RGBA_8888`, the format SurfaceFlinger's framebuffer
   target uses in 4.2.2.
8. The Android extension string advertises
   `EGL_ANDROID_image_native_buffer`, and `eglQuerySurface` reports
   `EGL_BUFFER_DESTROYED` for `EGL_SWAP_BEHAVIOR`.

### `third_party/linuxonvita/tools/vita-gles/vita_gl1.c`

1. `struct gl1_attrib_frame` was moved out of the anonymous `g_gl1` struct.
   GCC 16 treats the nested definition as a duplicate member and refuses to
   compile the file; the layout is unchanged.
2. Added a forward declaration for `glXGetConfig()`; GCC 16 rejects the
   implicit declaration in `glXGetFBConfigAttrib()`.

These are compiler-compatibility fixes, not behavior changes. Re-check both
when updating the vendored tree.

## Build flags

`Android.mk` uses:

- `-DVITA_GL_ANDROID` to select the Android platform/surface paths;
- `-DVITA_GL_NO_X11_DLOPEN` so the EGL implementation has no X11 or SysV SHM
  dependency;
- `-std=gnu99`, `-fvisibility=hidden`, `VITA_GL_EXPORT` for the public ABI;
- `-Wl,-Bsymbolic` so the GLES1 layer binds its internal `gl*` calls to its own
  implementation rather than to `libGLESv2_vita.so`'s exports;
- `LOCAL_ARM_NEON := true` for the NEON paths (guarded by
  `__ARM_NEON` in the source).

`libEGL_vita.so` links `libGLESv2_vita.so` and `liblog`; `libGLESv2_vita.so`
links `liblog`; `libGLESv1_CM_vita.so` links `libEGL_vita.so`,
`libGLESv2_vita.so`, `liblog`, and `libdl`. Everything is built for API 17,
armeabi-v7a, with `APP_STL := none`.

## Testing

There is no host-side unit test for the GL stack; it needs the SGX hardware.
The Android-only files are host syntax-checked as part of the integration
workflow:

```sh
gcc -fsyntax-only -std=gnu99 -D__linux__ \
    -DVITA_GL_ANDROID -DVITA_GL_NO_X11_DLOPEN \
    -I build/hoststubs -I hal/include -I hal/include/uapi -I hal/common \
    -I hal/vita-gles -I third_party/linuxonvita/tools/vita-gles \
    -I third_party/linuxonvita/include/uapi \
    hal/vita-gles/vita_egl_android.c
```

The real build is `scripts/build-hals.sh`. On-device validation is still
pending; see the "Limitations" section of `docs/gpu-integration.md`.
