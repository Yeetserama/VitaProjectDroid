# Android 4.2.2 (Jelly Bean, API 17) on PS Vita

## Status: Experimental

This document describes the Android 4.2.2 bring-up for the PlayStation Vita,
based on the Android 5.1.1 port but with the necessary kernel and userspace
changes for API 17.

## Key Differences from Android 5.1

| Component | Android 5.1 | Android 4.2 |
|-----------|-------------|-------------|
| **Kernel logger** | userspace `logd` | kernel `CONFIG_LOG` (staging, backported) |
| **Low memory killer** | userspace `lmkd` | kernel `CONFIG_ANDROID_LOW_MEMORY_KILLER` (staging, backported) |
| **Binder ABI** | 32-bit, protocol 7 | 32-bit, protocol 7 |
| **SELinux** | permissive/enforcing | permissive (default in 4.2) |
| **System image** | `android-22` SDK | `android-17` SDK |
| **Ramdisk** | 5.1 ramdisk | 4.2 ramdisk |
| **ART/Dalvik** | ART only | Dalvik only (ART arrived in 4.4) |

## Kernel Requirements

Android 4.2 requires two kernel staging drivers that were removed in Linux 6.12:

1. **logger** (`CONFIG_LOG`) - Provides the flat `/dev/log_main`, `/dev/log_radio`,
   `/dev/log_events`, and `/dev/log_system` nodes. The 4.2 init script links the
   `/dev/log/*` names that liblog opens to these nodes.
2. **lowmemorykiller** (`CONFIG_ANDROID_LOW_MEMORY_KILLER`) - Kills processes based on oom_adj

Both have been backported from Linux 4.19 and placed in:
- `kernel/logger/`
- `kernel/lowmemorykiller/`

The kernel config fragment is `kernel/config/vita-android-4.2.fragment`.

## Building

### Prerequisites

1. Download and verify the API 17 armeabi-v7a SDK image:
   ```bash
   scripts/download-android-4.2.sh
   ```
   This fetches the pinned `armeabi-v7a-17_r06.zip` (size and SHA1 are
   verified), extracts `ramdisk.img`, and creates a fresh 512 MiB ext4
   `userdata.img`. Outputs:
   - `prebuilt/ramdisk-4.2.img` (embedded in the initramfs)
   - `prebuilt/system-4.2.img` (copy to `ur0:/android/system.img`)
   - `prebuilt/userdata-4.2.img` (copy to `ur0:/android/userdata.img`)

   No Android SDK or `sdkmanager` installation is required.

### Build Commands

```bash
# Build the Android 4.2.2 boot package (kernel + initramfs)
scripts/build.sh

# Or with a custom kernel tree
KERNEL_SRC=/path/to/linux_vita scripts/build.sh

# Stage 3: enable the vendor EGL tag in the initramfs
GLES_MODE=sgx scripts/build.sh
```

### Artifacts

The build produces version-suffixed artifacts in `build/out/`:
- `zImage-4.2.2`
- `vita.dtb-4.2.2` (permissive SELinux)
- `vita-selinux-disabled.dtb-4.2.2` (fallback)
- `vita1000.dtb-4.2.2` (unpatched reference)
- `initramfs.cpio-4.2.2`
- `SHA256SUMS-4.2.2`
- `build-info.txt-4.2.2`

The CI artifact `android-4.2.2-boot` also contains copies of
`prebuilt/system-4.2.img` and `prebuilt/userdata-4.2.img`.

The graphics HALs and vendor GL libraries are built separately with
`scripts/build-hals.sh` and installed offline with
`scripts/install-system-hals.sh`; they are not part of the boot package. See
[gpu-integration.md](gpu-integration.md).

## Installation on Vita

1. Copy kernel artifacts to `ux0:/linux/`:
   ```
   zImage-4.2.2 -> ux0:/linux/zImage
   vita.dtb-4.2.2 -> ux0:/linux/vita.dtb
   vita-selinux-disabled.dtb-4.2.2 -> ux0:/linux/vita-selinux-disabled.dtb
   ```

2. Copy Android images to `ur0:/android/`:
   ```
   system-4.2.img -> ur0:/android/system.img
   userdata-4.2.img -> ur0:/android/userdata.img
   ```
   The CI artifact `android-4.2.2-boot` contains both images. When building
   locally they are `prebuilt/system-4.2.img` and `prebuilt/userdata-4.2.img`.

3. Create `ur0:/android/wpa_supplicant.conf` for Wi-Fi:

   ```
   network={
       ssid="YourNetwork"
       psk="YourPassword"
       key_mgmt=WPA-PSK
   }
   ```

   The SD8787 is 2.4 GHz only. Only the network blocks and radio settings
   are used: at boot the port rewrites the control-interface line to
   `ctrl_interface=DIR=/data/system/wpa_supplicant GROUP=1010` so that
   WifiService and the supplicant share the same socket. The file on ur0 is
   re-read on every boot, so add or change networks there; networks saved
   through Settings are not written back to ur0.

4. Boot via LinuxOnVita (press CROSS to boot the new zImage). The framework
   and launcher start automatically, with the on-screen navigation bar
   enabled (`qemu.hw.mainkeys=0`).

## Known Issues

1. **Dalvik only**: API 17 has no ART runtime. The heap properties in
   `default.prop` are sized for a 512 MB Dalvik device; there is no
   `dex2oat` step to tune.

2. **Graphics**: three opt-in stages are wired. Stage 1 keeps the stock
   software GLES1 renderer and the DRM fbdev path. Stage 2 adds
   `gralloc.vita` + `hwcomposer.vita` (DRM dumb buffers and page flip) under
   the same software renderer, and can hand a topmost opaque YV12 layer to the
   IFTU Plane B overlay. Stage 3 adds the LinuxOnVita SGX543 EGL/GLES2 stack.
   The default image remains stage 1 until stage 2/3 are validated on hardware.
   See [docs/gpu-integration.md](gpu-integration.md).

3. **SELinux**: Android 4.2 SELinux policy is older. The permissive DTB should work.

4. **Memory**: 4.2 has a smaller memory footprint than 5.1, which is an advantage
   on the Vita's 512 MB RAM.

5. **Netd routing**: Android 4.2's netd does not have the same RouteController
   issue as 5.1, but the routing repair code is kept for safety.

## Testing

After boot, connect via adb:
```bash
adb connect <vita-ip>:5555
adb shell
```

Check kernel log:
```bash
adb shell cat /mnt/ur0/android/boot.log
```

The UI starts automatically. `vita.ui=1` is set by `init.vita.rc` at the end
of `on boot`, after the headless safety stops, which starts SurfaceFlinger,
media, and zygote. For a headless debug boot, remove that `setprop` line from
`initramfs-overlay-4.2/init.vita.rc`; `adb shell setprop vita.ui 1` still
starts the framework manually.

## Directory Structure

```
androidonvita/
├── kernel/
│   ├── config/
│   │   └── vita-android-4.2.fragment  # 4.2.2 kernel config
│   ├── ashmem/
│   ├── logger/                        # backported 4.19 staging driver
│   └── lowmemorykiller/               # backported 4.19 staging driver
├── initramfs-overlay-4.2/             # Android 4.2.2 initramfs overlay
├── hal/
│   ├── common/                        # gralloc handle ABI
│   ├── gralloc.vita/                  # DRM dumb-buffer gralloc
│   ├── hwcomposer.vita/               # HWC 1.1 page-flip + Plane B overlay HAL
│   ├── vita-gles/                     # Android EGL/GLES vendor libraries
│   └── include/                       # AOSP 4.2.2 + DRM UAPI headers
├── third_party/linuxonvita/           # pinned LinuxOnVita v1.8.0 stack
├── prebuilt/
│   ├── ramdisk-4.2.img                # 4.2 ramdisk (downloaded)
│   ├── system-4.2.img                 # 4.2 system image (downloaded)
│   ├── userdata-4.2.img               # fresh /data image (created)
│   └── busybox-armv7l
├── scripts/
│   ├── build.sh                       # kernel + initramfs build
│   ├── build-hals.sh                  # ndk-build for the Vita HALs/GL libs
│   ├── build-initramfs.sh             # initramfs assembly (GLES_MODE=sgx)
│   ├── install-system-hals.sh         # offline debugfs stage 1/2/3 install
│   ├── apply-kernel.sh                # kernel build
│   ├── patch-kernel-tree.py           # kernel tree patching
│   └── download-android-4.2.sh        # download 4.2 SDK images
└── docs/
    ├── android-4.2.md                 # this file
    └── gpu-integration.md             # LinuxOnVita DRM/SGX integration
```

## Branch Strategy

The 4.2.2 port is developed on `android-4.2.2` and the GPU integration work on
`gpu/linuxonvita-sgx`. Older Android versions (5.1, 2.2) are not part of this
tree's build scripts or CI; `scripts/build.sh` always targets Android 4.2.2.

## References

- [Android 4.2 Platform Highlights](https://android-developers.googleblog.com/2012/11/introducing-android-42-new-and-improved.html)
- [Linux 4.19 logger driver](https://github.com/torvalds/linux/blob/v4.19/drivers/staging/android/logger.c)
- [Linux 4.19 lowmemorykiller driver](https://github.com/torvalds/linux/blob/v4.19/drivers/staging/android/lowmemorykiller.c)
