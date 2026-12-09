# LinuxOnVita (vendored)

This directory pins the parts of
[`devwithzachary/LinuxOnVita`](https://github.com/devwithzachary/LinuxOnVita)
that the Android 4.2.2 port needs:

- **Commit:** `56a3074` (2026-12-08), the v1.8.0 line with SGX543 3D, GLES2,
  and the `vita-drm` display driver. The pin includes PR #28 (`c16b130`).
- **Upstream license:** GPL-3.0 for the repository (`COPYING.LinuxOnVita`).
  The kernel patch headers are GPL-2.0; the files under `tools/vita-gles/` are
  MIT (SPDX headers in each file).

## Contents

| Path | Purpose |
| --- | --- |
| `patches/kernel/0001`-`0005` | Kernel series applied by `scripts/apply-kernel.sh` |
| `configs/kernel/vita_defconfig` | Base LinuxOnVita kernel config |
| `include/uapi/drm/vita_drm.h` | `vita-drm` UAPI, shared with the Android HALs |
| `tools/vita-gles/` | EGL, GLES2, fixed-function GL, and USSE shader stack |
| `docs/` | Upstream GPU/3D design notes |
| `COPYING.LinuxOnVita` | Upstream license text |

Kernel patches `0002` and `0003` have malformed hunk line counts in their
headers; apply them with `git apply --recount` (the build script does).

## Local changes

The Android port modifies three vendored files. They are intentionally kept
next to the upstream code so a re-vendor is a simple diff against
`tools/vita-gles/` at the pinned commit:

1. `tools/vita-gles/vita_egl.c` - Android platform/surface branches,
   `ANativeWindow` backend hooks, `EGL_NATIVE_BUFFER_ANDROID`, and the
   `vita.gles.mode=sgx` property.
2. `tools/vita-gles/vita_gl1.c` - GCC 16 compatibility fixes (nested struct
   and a missing `glXGetConfig` prototype).
3. The Android-only glue (`vita_egl_android.c`, `vita_gl1_android_shim.c`) and
   build rules live in `hal/vita-gles/`, not here.

See `hal/vita-gles/README.md` for the exact deltas and
`docs/gpu-integration.md` for the integration design.

## Updating

1. Check out the new LinuxOnVita commit in a scratch tree.
2. Copy the kernel patches, `vita_defconfig`, the DRM UAPI, and
   `tools/vita-gles/` over this directory.
3. Re-apply the local deltas listed above.
4. Re-run the host syntax checks and update the pin in this file and in
   `docs/sources.md`.
