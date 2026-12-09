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

These vendored files carry small Android-port deltas. They are intentionally
kept next to the upstream code so a re-vendor is a simple diff against the
pinned commit:

1. `patches/kernel/0001-enable-sd2vita-in-dts.patch` - the `I2C1` comment in
   the pinned `vita1000.dts` uses an em dash, while the upstream patch context
   has an ASCII hyphen. The deletion line was updated to match the tree; hunk
   offsets and counts are unchanged.
2. `patches/kernel/0004-vita-cpufreq-driver.patch` - the patch repeats the
   `broken-cd`/`cap-sd-highspeed` addition already made by patch `0003`; the
   duplicate hunk is removed so the series applies sequentially.
3. `patches/kernel/0005-vita-drm-display-driver.patch` - the board-DTS tail
   hunks target a slightly different pinned tree (`pstv.dts` has no SDIF nodes
   and `vita1000.dts`/`vita2000.dts` end at `&sdif3`). The hunks are retargeted
   to append the `display0`/`display1` overrides at the real end of each file;
   the driver and UAPI additions are unchanged.
4. `tools/vita-gles/vita_egl.c` - Android platform/surface branches,
   `ANativeWindow` backend hooks, `EGL_NATIVE_BUFFER_ANDROID`, the
   `vita.gles.mode=sgx` property, and an explicit `__system_property_set`
   declaration (API 17's header only declares the getter).
5. `tools/vita-gles/vita_gl1.c` - GCC 16 compatibility fixes (nested struct
   and a missing `glXGetConfig` prototype).
6. The Android-only glue (`vita_egl_android.c`, `vita_gl1_android_shim.c`) and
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
