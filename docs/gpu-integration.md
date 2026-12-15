# GPU and display integration

This page describes how the LinuxOnVita SGX543MP4+ stack is integrated into the
Android 4.2.2 (API 17) port for the PCH-1000.

**Validation status:** the code in this tree has been host syntax-checked, but
it has **not** been booted on Vita hardware. There is no hardware-validated 3D
path yet. Treat stage 2 and stage 3 as opt-in experiments and keep stage 1 as
the recovery configuration.

## Hardware and kernel baseline

| Piece | Value |
| --- | --- |
| Console | PCH-1000, OLED, 960x544 |
| SoC GPU | PowerVR SGX543MP4+, four cores |
| Display memory | 64 MiB CDRAM scanout pool reserved by the Vita DTS |
| Kernel | Linux 6.12 with the LinuxOnVita `vita-drm` series |
| Android | 4.2.2, API 17, armeabi-v7a |

The kernel side is not reimplemented here. The project vendors LinuxOnVita at
commit `56a3074` (2026-12-08) under `third_party/linuxonvita/` and applies its
kernel series:

| Patch | Purpose |
| --- | --- |
| `0001-enable-sd2vita-in-dts.patch` | SD2Vita DTS wiring (kept for the shared kernel tree) |
| `0002-fix-vita-buttons-mask.patch` | Button input mask fix |
| `0003-enable-sd2vita-power-and-voltage.patch` | SD2Vita power/voltage |
| `0004-vita-cpufreq-driver.patch` | CPU frequency driver |
| `0005-vita-drm-display-driver.patch` | `vita-drm`: KMS, IFTU/DSI, PTLA 2D, SGX543 3D UAPI, fbdev |

`0005` is the important one. It adds:

- `drivers/gpu/drm/vita/` with CRTC/connector setup for the DSI panel (and
  HDMI on a connected PSTV, although this project targets the handheld), PTLA
  2D blits, and the SGX543 3D submission path.
- `include/uapi/drm/vita_drm.h`, the UAPI used by both the HALs and the
  userspace GL stack (`VITA_3D_RENDER`, `VITA_3D_DRAW`, `VITA_GEM_CREATE`,
  `VITA_SUBMIT_3D`, `VITA_PTLA_READBACK`, `VITA_SET_GPU_CLK`, ...).
- A 64 MiB `cdram_scanout` reserved-memory pool. DRM dumb buffers and SGX
  render targets come from this pool, which is why the SGX can render directly
  into Android gralloc buffers without a copy.
- DRM fbdev emulation, used by Android's stock framebuffer HAL in stage 1.

The kernel config fragment enables `CONFIG_DRM_VITA=y` and
`CONFIG_DRM_FBDEV_EMULATION=y`; no GPU driver is injected manually into the DTS.

## Graphics stages

The Android side is split into three stages. They share the same kernel and
the same 4.2.2 system image; only HALs and properties differ.

| Stage | Renderer | gralloc / HWC | EGL tag | Status |
| --- | --- | --- | --- | --- |
| 1 | Stock software GLES1 (`libGLES_android.so`) | Stock image HALs + DRM fbdev | `android` | Default; baseline bring-up |
| 2 | Stock software GLES1 | `gralloc.vita` + `hwcomposer.vita` | `android` | Opt-in; DRM page flip, plus Plane B overlay for YV12 |
| 3 | LinuxOnVita SGX543 EGL/GLES2 | `gralloc.vita` + `hwcomposer.vita` | `vita` | Opt-in; 3D acceleration |

Nothing about stage 2 or 3 is automatic. The system image must be modified
offline with `scripts/install-system-hals.sh`, and stage 3 additionally needs an
initramfs built with `GLES_MODE=sgx`.

### Stage 1: stock Android framebuffer path

The SDK system image ships `gralloc.default.so` and the emulator software
renderer. `vita-drm` provides `/dev/fb0` through fbdev emulation, and the init
scripts link it to `/dev/graphics/fb0`. This is the configuration that the
existing 4.2.2 bring-up uses. It only supports GLES1, which is enough for
SurfaceFlinger's `GLES11RenderEngine` and Launcher2.

### Stage 2: DRM dumb buffers, page flip, and the Plane B overlay

`gralloc.vita` allocates every buffer as a DRM dumb buffer and exports it as a
dma-buf fd. `hwcomposer.vita` implements HWC 1.1 and owns the
`HWC_FRAMEBUFFER_TARGET` layer:

1. `prepare()` normally marks every application layer `HWC_FRAMEBUFFER`,
   because SurfaceFlinger composes them with GLES.
2. SurfaceFlinger posts its framebuffer target through
   `HWComposer::fbPost()`, which fills `disp.fbTargetHandle` and the target
   layer's acquire fence.
3. `set()` waits for the acquire fence, imports the target dma-buf with
   `PRIME_FD_TO_HANDLE`, creates a DRM framebuffer with `ADDFB2`, and issues
   `drmModePageFlip` with `DRM_MODE_PAGE_FLIP_EVENT`.
4. It waits up to one second for `DRM_EVENT_FLIP_COMPLETE`, then reports the
   target buffer as released by returning a `-1` release fence. Page flips are
   synchronous from SurfaceFlinger's point of view.
5. `eventControl(HWC_EVENT_VSYNC)` returns `-EINVAL`; 4.2.2 then uses its
   software VSync thread.

The first commit after boot may hit an inactive CRTC, where `PAGE_FLIP` is
invalid. In that case `set()` falls back to a full `SETCRTC` with the
connector and mode it discovered at open time. Once a mode is active, every
frame is a page flip. `blank()` clears the CRTC and restores the last
framebuffer on unblank.

#### Plane B overlay

The IFTU exposes a second plane (`iftu-overlay`, Plane B) with a 1/8x-8x
scaler, YUV-to-RGB colour-space conversion, and an immutable z-order above the
primary plane. `hwcomposer.vita` uses it when the topmost application layer is
suitable:

- `HWC_BLENDING_NONE` (opaque), no rotate/flip transform, and fully on-screen;
- a DRM format Plane B supports, and not skipped by SurfaceFlinger;
- by default the layer must be `HAL_PIXEL_FORMAT_YV12`; RGB overlay is opt-in
  because Plane B's ARGB path depends on the kernel `iftu_alpha_mode` module
  parameter and has not been validated on hardware.

`gralloc.vita` now allocates YV12 as one linear dumb buffer: a full-size luma
plane followed by the V and U planes at `stride * height` and
`stride * height + (stride / 2) * (height / 2)`. The kernel's 8-bpp dumb-buffer
pitch alignment (32 bytes) keeps `chroma_pitch = luma_pitch / 2`, which is what
Android's YV12 contract requires. `hwcomposer.vita` passes the same imported
GEM handle for all three ADDFB2 planes with those offsets.

The HWC properties are read when SurfaceFlinger opens the HWC:

| Property | Default | Meaning |
| --- | --- | --- |
| `vita.hwc.overlay` | `1` | Master switch for Plane B overlay |
| `vita.hwc.overlay.rgb` | `0` | Also allow opaque RGB layers on Plane B |

If a `SETPLANE` update fails, the HWC marks the overlay broken, disables the
plane, and calls the HWC `invalidate()` callback so SurfaceFlinger recomposes
the layer with GLES on the next frame. Disabling the plane is itself a
blocking commit; if that fails too, the next `set()` retries the disable. A
broken overlay stays off until the HAL is reopened, so a kernel or hardware
problem cannot trap every frame in a failed overlay path.

Plane B's YUV conversion uses the kernel's fixed BT.709 matrix, so BT.601
standard-definition video may show slightly shifted colours. The HWC 1.1 API
carries no colourimetry information, so the matrix cannot be selected per
frame yet.

The scaling and colour conversion happen in the IFTU plane itself. PTLA is not
used for HWC composition; the PTLA engine remains part of the kernel/GL 2D
blit path. Plane B is the only composition offload in stage 2, and it is
limited to one topmost layer.

YV12 buffers are intended for the overlay path. If the layer is not eligible
(for example, a status bar is above it), SurfaceFlinger falls back to GLES
composition. The stock software renderer cannot sample YV12, and the SGX YUV
texture path is unvalidated, so keep video fullscreen while the overlay is in
use.

Stage 2 still uses `libGLES_android.so`, so it does not provide GLES2. Its value
is proving the gralloc/page-flip/overlay path before adding the SGX renderer.

### Stage 3: SGX543 EGL and GLES2

Stage 3 adds the LinuxOnVita userspace stack as Android vendor libraries:

| Android library | Source | Role |
| --- | --- | --- |
| `libEGL_vita.so` | `vita_egl.c` + `vita_egl_android.c` | EGL 1.4/1.5 display/context/surface management, direct DRM ioctls |
| `libGLESv2_vita.so` | `vita_gles2.c`, `vita_glsl_usse.c` | GLES2 command stream, USSE shaders, SGX 3D submit |
| `libGLESv1_CM_vita.so` | `vita_gl1.c` + `vita_gl1_android_shim.c` | Fixed-function layer used by SurfaceFlinger, plus missing GLES1 entry points |

The EGL implementation is self-contained: it does not link libdrm, X11, or GBM
on Android. It talks to `/dev/dri/card0` directly and uses `ANativeWindow` as its
window system.

The presentation path is zero-copy:

1. `eglCreateWindowSurface()` calls `native_window_api_connect()` and dequeues
   an `ANativeWindowBuffer`.
2. The dma-buf fd in the buffer's `vita_handle_t` is imported with
   `PRIME_FD_TO_HANDLE`, and the SGX context is pointed at that GEM handle
   (`vita_gl_ctx_make_current` / `vita_gl_ctx_update_surface`).
3. The SGX renders directly into the CDRAM dumb buffer.
4. `eglSwapBuffers()` submits the scene with `DRM_IOCTL_VITA_SUBMIT_3D`. The
   driver completes the submission synchronously, so `queueBuffer()` passes
   `-1` as the release fence.
5. `hwcomposer.vita` page-flips the same buffer.

SurfaceFlinger binds application buffers as textures with
`eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID)` and
`glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES)`. That path is
implemented in `vita_egl_android.c`; it imports the dma-buf and records the
buffer's actual SGX texture format.

`vita_gl1.c` is a GLX/desktop-GL compatibility layer, not a complete GLES1
implementation. The Android shim supplies the fixed-point and OES entry points
that SurfaceFlinger and simple GLES1 applications expect. GLES2 applications
use `libGLESv2_vita.so` directly.

## Pixel formats and the 32-bit layout trap

Android's `HAL_PIXEL_FORMAT_RGBA_8888` is a semantic format, not a byte order.
The stock software renderer leaves R,G,B,A bytes in memory; the SGX leaves
B,G,R,A (ARGB8888) words. The DRM scanout engine must be told which one it is
looking at.

`gralloc.vita` records the real byte order in the handle as a DRM fourcc:

| Android format | Renderer | DRM fourcc | Memory bytes |
| --- | --- | --- | --- |
| `RGBA_8888` | stock software GLES | `DRM_FORMAT_ABGR8888` | R,G,B,A |
| `RGBA_8888` | SGX543 | `DRM_FORMAT_ARGB8888` | B,G,R,A |
| `RGBX_8888` | stock software GLES | `DRM_FORMAT_XBGR8888` | R,G,B,X |
| `RGBX_8888` | SGX543 | `DRM_FORMAT_XRGB8888` | B,G,R,X |
| `BGRA_8888` | either | `DRM_FORMAT_ARGB8888` | B,G,R,A |
| `RGB_565` | either | `DRM_FORMAT_RGB565` | little-endian RGB565 |
| `YV12` | software codecs / Plane B | `DRM_FORMAT_YVU420` | Y plane, then V, then U |

The selector is the `vita.gles.mode` property:

- unset or anything other than `sgx`: software layout (stage 1/2);
- `sgx`: SGX layout (stage 3).

It must be a **static** property, not something set after boot. gralloc caches
the value the first time it allocates in a process. `scripts/build-initramfs.sh`
appends `vita.gles.mode=sgx` to `default.prop` when it is run with
`GLES_MODE=sgx`. `libEGL_vita` also sets it in `eglGetDisplay()` as a
belt-and-braces measure for SurfaceFlinger, whose gralloc allocation happens
after `eglInitialize()`.

There is a matching rule in `vita_egl_android.c`: an EGLImage's texture format
is taken from the handle's fourcc, not from the Android format alone. Without
that, RGBA and BGRA would be swapped when SurfaceFlinger samples application
buffers in stage 3.

**Caveat:** the software and SGX layout assumptions are the least-validated
part of the design. If stage 2 shows red/blue swapped, or stage 3 shows channel
swaps, check `VITA_HANDLE_DRM_FORMAT` in the handle and the fourcc passed to
`ADDFB2` first. Both paths are isolated in `gralloc.vita` and
`vita_egl_android.c`.

## Building

### HALs and vendor GL libraries

Requirements:

- Linux build host (WSL2 or a container is fine);
- Android NDK with API 17 support (r10e or r12b; the scripts also accept an
  NDK r8e tree);
- `ANDROID_NDK` pointing at it, or one of the default paths.

```sh
scripts/download-android-4.2.sh   # once; creates prebuilt/ramdisk-4.2.img etc.
scripts/build-hals.sh
```

Outputs in `build/out/hals/`:

```
gralloc.vita.so
hwcomposer.vita.so
libEGL_vita.so
libGLESv2_vita.so
libGLESv1_CM_vita.so
```

`ndk-build` is invoked with `-C hal`, `APP_PLATFORM=android-17`,
`APP_ABI=armeabi-v7a`, and `APP_STL=none`. The libraries are built with
`-fvisibility=hidden` and `-Wl,-Bsymbolic`; the latter is required because
`libGLESv1_CM_vita.so` and `libGLESv2_vita.so` both export `gl*` symbols.

### Kernel and initramfs

Stage 1/2 initramfs (default):

```sh
scripts/build.sh
```

Stage 3 initramfs:

```sh
GLES_MODE=sgx scripts/build.sh
```

The `GLES_MODE=sgx` build flips `ro.kernel.qemu.gles` to `1` and appends
`vita.gles.mode=sgx` to `default.prop`.

### System image

`install-system-hals.sh` modifies an ext4 system image offline with `debugfs`.
The image must not be mounted or open in an emulator.

```sh
# Stage 2
scripts/install-system-hals.sh --stage 2 prebuilt/system-4.2.img

# Stage 3
scripts/install-system-hals.sh --stage 3 build/out/hals prebuilt/system-4.2.img

# Back to stage 1 (removes all Vita graphics files)
scripts/install-system-hals.sh --stage 1 prebuilt/system-4.2.img
```

Stage 2 installs `gralloc.vita.so` and `hwcomposer.vita.so` into
`/system/lib/hw/` and writes `0 0 android` to `/system/lib/egl/egl.cfg`.
The installer edits the system image directly, so the paths it passes to
`debugfs` are relative to the image root (`/lib/hw/...`, not
`/system/lib/hw/...`); the table above uses the device's mount points.

Stage 3 additionally installs the three vendor libraries into both
`/system/lib/` and `/system/lib/egl/`, and writes:

```
0 0 android
0 1 vita
```

Bionic resolves the vendor libraries' `DT_NEEDED` entries (`libGLESv2_vita.so`,
`libEGL_vita.so`) from `/system/lib`; the copies in `/system/lib/egl` are what
the Android EGL loader `dlopen()`s by tag.

### Why the loader needs `ro.kernel.qemu.gles=1`

Android 4.2.2's EGL loader (`frameworks/native/opengl/libs/EGL/Loader.cpp`)
has two modes:

- `ro.kernel.qemu == 1` and `ro.kernel.qemu.gles == 0`: force the `android`
  tag and never read `egl.cfg`. This is the emulator software path.
- Otherwise: parse `/system/lib/egl/egl.cfg`; the last non-`android` tag wins,
  falling back to `android` if the file is absent.

The default `default.prop` therefore sets `ro.kernel.qemu=1` and
`ro.kernel.qemu.gles=0`, which deliberately selects stock software GLES. A
stage 3 build must set `ro.kernel.qemu.gles=1` (via `GLES_MODE=sgx`) so that
`egl.cfg` selects `vita`.

Stage 2 does not need this: it keeps EGL on the `android` software tag and only
replaces gralloc/HWC.

`hw_get_module()` also forms HAL names from `ro.hardware`, which the kernel
command line sets to `vita`. Stage 1 works with `ro.hardware=vita` because the
loader falls back to `<id>.default.so` when `<id>.vita.so` is absent. Installing
the Vita HALs therefore swaps the graphics backend without changing the kernel
command line.

## Limitations and open work

- **No hardware validation.** None of the stages have been booted on a Vita
  since the integration. Do not describe this as working 3D yet.
- **Stage 1/2 are GLES1 only.** The stock software renderer cannot run GLES2
  applications.
- **Stage 3 is not a complete GLES1 implementation.** `vita_gl1.c` covers the
  fixed-function pipeline used by SurfaceFlinger; `vita_gl1_android_shim.c`
  fills in the missing entry points. Arbitrary GLES1 games may still hit an
  unimplemented call.
- **Synchronous GPU submit.** `vita_gl_ctx_flush()` waits for the driver, and
  `queueBuffer()` passes `-1` as the release fence. This is correct but adds
  latency; a fence-based submit path is future work.
- **Fake VSync.** `hwcomposer.vita` does not provide a VSync event source, so
  SurfaceFlinger runs its software VSync thread.
- **CDRAM pressure.** gralloc buffers, textures, and SGX render targets all
  share the 64 MiB pool. Large textures or many buffers can exhaust it; there
  is no swap or fallback allocator in this design.
- **PCH-1000 only.** The HWC prefers the DSI connector and falls back to HDMI,
  but the Android configuration, density, and input mapping target the OLED
  handheld. PSTV is not supported by this branch.
- **HDMI/audio/camera/sensors** remain out of scope.

## Debugging

On a booted stage 3 image:

```sh
adb shell getprop | grep -E 'qemu|gles|vita'
adb shell dumpsys SurfaceFlinger
adb logcat -s gralloc.vita vita-egl hwcomposer.vita SurfaceFlinger
```

Useful checks:

- `/system/lib/egl/egl.cfg` must contain the `vita` line for stage 3.
- `vita.gles.mode` must be `sgx` before SurfaceFlinger starts in stage 3.
- `gralloc.vita` logs the allocated width, height, format, stride, and fd.
- `hwcomposer.vita` logs the connector/CRTC it selected and `ADDFB2`/
  `PAGE_FLIP` failures with `errno`.
- `scripts/fb0-to-png.py` can capture `/dev/fb0` from a Linux-side shell when
  SurfaceFlinger is not running.

If stage 2 or 3 produces a blank panel but the kernel logs a successful mode
set, fall back to stage 1 and compare `ADDFB2` pitches and fourccs. A pitch
mismatch is usually a stride unit error (pixels versus bytes); a wrong fourcc
shows up as swapped color channels.

## Licensing

- LinuxOnVita kernel patches: GPL-2.0.
- `third_party/linuxonvita/tools/vita-gles/`: MIT.
- Android HALs and the Android window-system glue in `hal/`: Apache-2.0.

Keep the upstream copyright headers when modifying vendored files.
