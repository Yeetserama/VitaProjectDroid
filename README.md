# AndroidOnVita — Android 4.2.2 with SGX543 acceleration

Run a full Android system on a modded PlayStation Vita. This branch targets
**Android 4.2.2 (Jelly Bean, API 17)** on a **PCH-1000 (OLED)** and integrates
LinuxOnVita's `vita-drm` display driver and SGX543MP4+ 3D/GLES2 userspace stack.

**Status:** build integration is complete; **no GPU or 4.2.2 boot has been
validated on hardware yet.** The graphics HALs and vendor GL libraries are
opt-in, and the default image stays on the stock software renderer so the
device remains recoverable while the new path is tested. Stage 2's HWC also
supports a topmost YV12 overlay through the IFTU Plane B; RGB overlay is behind
a separate property and remains unvalidated.

Not affiliated with Sony or Google. You need your own console, your own legally
obtained firmware, and you must be comfortable with the risk of data loss.

---

## What this branch is

The project started as an Android 5.1.1 bring-up and was ported to Android
4.2.2. The 4.2.2 work is the current target:

- The kernel is Linux 6.12 with the LinuxOnVita patch series, including
  `vita-drm` (KMS, PTLA 2D, SGX543 3D UAPI) and the 64 MiB CDRAM scanout pool.
- The Android userspace is the prebuilt API 17 `armeabi-v7a` SDK image.
- The original 4.2.2 bring-up (initramfs, loop-mounted system/userdata images,
  input, Wi-Fi) is preserved.
- New in this branch: `gralloc.vita`, `hwcomposer.vita`, and the
  `libEGL_vita` / `libGLESv2_vita` / `libGLESv1_CM_vita` vendor libraries.

The earlier Android 5.1.1 experiment is preserved in git history and under
[`docs/legacy/`](docs/legacy/). It is not built by this branch's scripts or CI.

## Hardware and scope

| Piece | Value |
| --- | --- |
| Console | PCH-1000, OLED, 960x544, 512 MiB RAM |
| CPU | 4x Cortex-A9 |
| GPU | PowerVR SGX543MP4+, four cores |
| Firmware | 3.60/3.65 with HENkaku + Enso, "Enable Unsafe Homebrew" on |
| Kernel | Linux 6.12 via LinuxOnVita / `incognitojam/linux_vita` |
| Android | 4.2.2, API 17, armeabi-v7a, Dalvik |
| Storage | Android images on internal `ur0:`; boot files on the Sony card |

PSTV/HDMI, SD2Vita, audio, camera, motion sensors, Bluetooth, battery, and
suspend are out of scope for this branch.

## Graphics stages

The kernel exposes the real hardware path; the Android side is staged so each
layer can be tested independently. See
[`docs/gpu-integration.md`](docs/gpu-integration.md) for the full design.

| Stage | Renderer | Display path | Default |
| --- | --- | --- | --- |
| 1 | Stock software GLES1 | Stock HALs + DRM fbdev | **Yes** |
| 2 | Stock software GLES1 | `gralloc.vita` + `hwcomposer.vita`, DRM page flip + Plane B YV12 overlay | No |
| 3 | LinuxOnVita SGX543 GLES2 | Same HALs, SGX renders directly into gralloc buffers | No |

Stage 3 uses the Android EGL loader's vendor mechanism:
`/system/lib/egl/egl.cfg` selects the `vita` tag, and an initramfs built with
`GLES_MODE=sgx` enables that path in Android 4.2.2's loader.

## Design at a glance

| Piece | Decision |
| --- | --- |
| Kernel | LinuxOnVita / `incognitojam/linux_vita` 6.12, pinned and patched |
| Android userspace | Prebuilt SDK image `system-images;android-17;default;armeabi-v7a` |
| Boot files | `ux0:/linux/zImage` + `vita.dtb`, read by the VitaOS-side loader |
| Android images | `ur0:/android/system.img` (read-only ext4) and `userdata.img` (writable) |
| `/cache` | 64 MiB tmpfs from `fstab.vita` |
| Stage-1 init | Static busybox `/init.vita`, then `exec /init` |
| Graphics | Three opt-in stages; stage 1 is the recovery baseline |
| Wi-Fi | LinuxOnVita glibc `wpa_supplicant` + SD8787 firmware |
| Input | Vita keylayout/IDC in the initramfs |
| SELinux | Permissive for bring-up; a disabled-SELinux DTB is also built |
| Build | `scripts/build.sh` on Linux; optional NDK HAL build |

### Boot chain

```
VitaOS + Enso
  -> baremetal-loader.skprx (taiHEN plugin)
     -> payload.bin
        -> loads ux0:/linux/zImage + ux0:/linux/vita.dtb
           -> Linux 6.12 + vita-drm
              -> /init.vita (busybox stage 1)
                 -> mounts devtmpfs/proc/sys and ur0 read-write
                 -> losetup /dev/loop0 system.img, /dev/loop1 userdata.img
                 -> enables 128 MiB zram swap
                 -> exec /init (Android 4.2.2)
                    -> imports /init.vita.rc
                    -> mount_all /fstab.vita
                    -> zygote / SurfaceFlinger / adbd
```

The VPK's **CROSS** button boots the files already in `ux0:/linux/`. Do not use
the installer's reinstall/TRIANGLE path unless you want to overwrite
`zImage`/`vita.dtb` with LinuxOnVita's desktop kernel.

## Build

### Boot package

Requirements on the build host: bash, Python 3, make, an ARM cross compiler
(`arm-linux-gnueabihf-gcc`), bc, bison, flex, libssl-dev, libelf-dev, and
`device-tree-compiler` (`fdtput`).

```sh
scripts/download-android-4.2.sh   # once: ramdisk + system + userdata images
scripts/build.sh                  # stage 1/2 initramfs and kernel
```

Stage 3 initramfs:

```sh
GLES_MODE=sgx scripts/build.sh
```

Artifacts in `build/out/`:

```
zImage-4.2.2
vita.dtb-4.2.2                       permissive SELinux
vita-selinux-disabled.dtb-4.2.2      fallback
vita1000.dtb-4.2.2                   unpatched reference
initramfs.cpio-4.2.2
SHA256SUMS-4.2.2
build-info.txt-4.2.2
```

### Graphics HALs (optional)

The Vita HALs and vendor GL libraries need an Android NDK with API 17 support
(r10e or r12b; r8e also works if it runs on your host).

```sh
ANDROID_NDK=/path/to/ndk scripts/build-hals.sh
```

Outputs in `build/out/hals/`: `gralloc.vita.so`, `hwcomposer.vita.so`,
`libEGL_vita.so`, `libGLESv2_vita.so`, `libGLESv1_CM_vita.so`.

The boot package does **not** include them. Install them into a copy of the
system image offline:

```sh
# Stage 2: DRM page flip under the software renderer
scripts/install-system-hals.sh --stage 2 prebuilt/system-4.2.img

# Stage 3: SGX EGL/GLES2
scripts/install-system-hals.sh --stage 3 build/out/hals prebuilt/system-4.2.img

# Revert to stock graphics
scripts/install-system-hals.sh --stage 1 prebuilt/system-4.2.img
```

Stage 3 also requires the `GLES_MODE=sgx` initramfs. Keep a stage 1 image and
initramfs available as the recovery path.

## Install and first boot

1. Back up the current `ux0:/linux/` directory. Keep LinuxOnVita's working
   `zImage`/`vita.dtb` pair so you can switch back.
2. Copy the new `zImage-4.2.2` and `vita.dtb-4.2.2` to `ux0:/linux/` as
   `zImage` and `vita.dtb`. Keep `baremetal-loader.skprx` and `payload.bin`.
3. Copy `prebuilt/system-4.2.img` and `prebuilt/userdata-4.2.img` to
   `ur0:/android/` as `system.img` and `userdata.img`.
4. Optional: copy a `wpa_supplicant.conf` to `ur0:/android/` (template in
   `initramfs-overlay-4.2/wpa_supplicant.conf`).
5. Launch LinuxOnVita from LiveArea and press **CROSS**.
6. Connect over adb:

```sh
adb connect <vita-ip>:5555
adb shell
```

7. To start the UI manually (or if the image was configured headless):

```sh
adb shell setprop vita.ui 1
```

If the permissive DTB fails at SELinux policy load, retry with
`vita-selinux-disabled.dtb-4.2.2` renamed to `vita.dtb`. To return to VitaOS,
reboot the console; hold **L** during power-on if a taiHEN plugin misbehaves.

## What is verified, and what is not

Verified in this tree:

- the five LinuxOnVita kernel patches apply to the pinned 6.12 tree;
- the HALs and vendor GL libraries pass host syntax checks;
- the 4.2.2 boot package and system image layout are wired;
- the Android 4.2.2 EGL loader/HWC/gralloc contracts have been checked against
  the AOSP source.

Not verified:

- Android 4.2.2 boot on hardware in this branch;
- stage 2 page flip and color order;
- stage 3 SGX rendering, GLES2, or SurfaceFlinger composition;
- long-running stability, thermal behavior, or CDRAM pressure.

Do not present this as working 3D acceleration until those tests are done.

## Repository layout

```
hal/                       Vita gralloc, HWC, and Android EGL/GLES glue
third_party/linuxonvita/   pinned LinuxOnVita kernel patches and vita-gles stack
initramfs-overlay-4.2/     Android 4.2.2 initramfs overlay
kernel/                    4.2.2 config, ashmem, logger, lowmemorykiller
scripts/                   download, kernel, initramfs, HAL, and image scripts
docs/                      design notes (legacy 5.1 material under docs/legacy)
```

## Documentation

- [`docs/android-4.2.md`](docs/android-4.2.md) — 4.2.2 bring-up, kernel
  requirements, build, install, and known issues.
- [`docs/gpu-integration.md`](docs/gpu-integration.md) — LinuxOnVita DRM/SGX
  integration, graphics stages, pixel formats, and debugging.
- [`hal/vita-gles/README.md`](hal/vita-gles/README.md) — vendor GL libraries
  and the local deltas from upstream LinuxOnVita.
- [`docs/boot-and-storage.md`](docs/boot-and-storage.md) — boot chain, loop
  images, display, input, and Wi-Fi paths.
- [`docs/drivers-and-firmware.md`](docs/drivers-and-firmware.md) — available
  drivers, firmware blobs, and the SGX userspace boundary.
- [`docs/ur0-storage-plan.md`](docs/ur0-storage-plan.md) — ur0-only image
  layout and capacity budget.
- [`docs/sources.md`](docs/sources.md) — upstream projects and references.
- [`docs/legacy/`](docs/legacy/) — the earlier Android 5.1.1 research notes.

## Safety

Booting bare-metal Linux bypasses VitaOS storage drivers. Keep a current
console backup. Keep at least 300–500 MB free on ur0 for VitaOS and exFAT
metadata, and use clean shutdowns. A hung boot can corrupt an exFAT partition;
restore from the backup rather than repeatedly power-cycling.

## Licensing

- LinuxOnVita kernel patches: GPL-2.0.
- `third_party/linuxonvita/tools/vita-gles/`: MIT.
- Android HALs and glue in `hal/`: Apache-2.0.
- Android SDK images are Google's, under their own terms.
