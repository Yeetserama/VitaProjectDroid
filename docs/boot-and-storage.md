# Boot, kernel, and storage plan

This document describes the design that the scripts and the initramfs overlay
actually implement. It is not a generic Android-on-ARM guide.

## 1. Boot chain

The Vita bootloader stays locked. We reuse LinuxOnVita's soft boot path:

```
VitaOS + Enso
  -> taiHEN plugin: baremetal-loader.skprx
     -> stages payload.bin, zImage, vita.dtb in RAM
     -> reboots the SoC into bare metal
        -> payload.bin (vita-baremetal-linux-loader)
           -> loads zImage and the DTB
           -> jumps to the Linux zImage
              -> Linux 6.12 + embedded initramfs
                 -> rdinit=/init.vita (busybox stage 1)
                    -> mounts ur0, sets up loop devices, zram
                    -> exec /init (Android 4.2.2 init)
```

This is not a bootloader unlock and it does not erase VitaOS. Rebooting the
console returns to VitaOS. The LinuxOnVita VPK installs and launches this chain;
for Android we replace `zImage` and `vita.dtb`, embed a different initramfs, and
add the Android images.

Use the VPK's **CROSS** button to boot the existing `ux0:/linux/` files. The
installer's reinstall/TRIANGLE path overwrites `zImage` and `vita.dtb` with
LinuxOnVita's desktop kernel.

## 2. Files on storage: two different roles

**Boot files (read by VitaOS, before Linux starts):**

```
ux0:/linux/
    baremetal-loader.skprx    from LinuxOnVita
    payload.bin               from LinuxOnVita
    zImage                    our Android-enabled kernel
    vita.dtb                  our patched DTB (bootargs + androidboot.*)
```

The taiHEN loader runs under VitaOS, so it can read the official Sony memory
card. That card is the right place for the boot files: the loader only needs to
read them before the bare-metal handoff.

**Android images (read by Linux, after the handoff):**

```
ur0:/android/
    system.img                ext4, read-only
    userdata.img              ext4, writable
    wpa_supplicant.conf       optional Wi-Fi config
    ui                        optional marker: enable the framework
    boot.log                  synced kernel/service snapshot (vita-log)
    vita-net.log              written by vita-net.sh for headless debugging
    wpa_supplicant.log        copy of the glibc supplicant log
```

`ur0:` is `/dev/mmcblk0p12` (fallbacks `/dev/mmcblk1p12` and
`/dev/mmcblk2p12`), an exFAT partition shared with VitaOS. `/init.vita` mounts
it read-write and attaches the two images to `/dev/loop0` and `/dev/loop1`.
`/cache` is a 64 MB tmpfs mounted by the Android fstab; there is no `cache.img`.

Do **not** put the images on the official Sony memory card. The loader can read
it, but Linux cannot: the card uses Sony's proprietary MSIF protocol and there
is no Linux driver. Once the SoC reboots into bare metal, VitaOS and its MSIF
driver are gone. This is not a mount option or a missing package.

The working split is:

```
Sony memory card (ux0, VitaOS-visible)     ur0 (Linux-visible)
  /linux/zImage                              /android/system.img
  /linux/vita.dtb                            /android/userdata.img
  /linux/payload.bin                         /android/wpa_supplicant.conf
  /linux/baremetal-loader.skprx              /android/ui (optional)
```

Linux mounts ur0 directly, so no StorageMgr/YAMT plugin or SD2Vita adapter is
needed. For the capacity budget and risks, see
[ur0-storage-plan.md](ur0-storage-plan.md).

## 3. Kernel changes for Android

The kernel is the pinned `incognitojam/linux_vita` 6.12 tree plus:

- `third_party/linuxonvita/patches/kernel/0001`-`0005` - LinuxOnVita's SD2Vita,
  button, cpufreq, and `vita-drm` patches. `0005` adds the IFTU/DSI display
  driver, the PTLA 2D engine, and the SGX543 3D UAPI. Patches `0002`/`0003`
  need `git apply --recount`.
- `kernel/ashmem/` - ashmem backported from Linux 4.19 and adapted to 6.12
  (`shrinker_alloc`/`shrinker_register`, `vfs_iter_read`, `shmem_file_setup`).
- `scripts/patch-kernel-tree.py` - wires ashmem into
  `drivers/misc/Kconfig` and `drivers/misc/Makefile`, selects the 32-bit binder
  ABI in `drivers/android/Makefile`, and adds the Vita DTBs to
  `arch/arm/boot/dts/Makefile`.
- `kernel/config/vita-android-4.2.fragment` - merged over
  `arch/arm/configs/vita_defconfig` with `merge_config.sh`.

The fragment covers:

- binder (binder/hwbinder/vndbinder), ashmem, dma-buf, sync file, sw_sync;
- cgroups with the legacy v1 memory controller (`CONFIG_MEMCG_V1=y`), which
  Android 4.2.2 init expects;
- ext4, exFAT, vfat, FUSE, tmpfs xattrs/ACLs, devtmpfs;
- loop devices, zram with lz4, zsmalloc;
- SELinux with `selinux` in `CONFIG_LSM`, permissive boot parameters;
- IPv6, netfilter/NAT, xt_* matches for netd, `dummy`/`tun`;
- mwifiex + SD8787, cfg80211/mac80211, unsigned regulatory DB;
- input evdev/uinput, IKCONFIG, and initramfs conveniences.

`CONFIG_MODULES` is off in the Vita defconfig. Everything must be built in; there
is no `insmod` escape hatch.

### 3.1 ashmem

Linux 6.12 no longer contains `drivers/staging/android/ashmem.c`. Android 4.2.2
still expects `/dev/ashmem`. The project keeps a 4.19-derived driver under
`kernel/ashmem/` and copies it into the kernel tree at build time. This is the
first compile risk in CI; the APIs used were checked against 6.12 but the driver
has not been compiled yet.

Alternative: patch bionic/libcutils to use `memfd`. Android 10+ did this, but
backporting it to 5.1 touches many callers and is more invasive. Do the driver
first.

### 3.2 binder and sync

Binder itself is in mainline, but it has two ABIs: 32-bit (protocol 7) and
64-bit (protocol 8). Linux 6.12 no longer exposes a Kconfig option for the
32-bit one. On a 32-bit ARM kernel without `BINDER_IPC_32BIT`, the driver
advertises protocol 8 and uses 64-bit `binder_uintptr_t`/`binder_size_t`, while
Android 4.2.2's 32-bit `libbinder` requires protocol 7 and 32-bit fields.
`servicemanager` then exits with `binder: driver version differs from user
space`, which is fatal because it is a critical service.

`scripts/patch-kernel-tree.py` therefore appends
`ccflags-y += -DBINDER_IPC_32BIT` to `drivers/android/Makefile`, and
`apply-kernel.sh` refuses to build if the flag is missing. The build
information records `binder ABI: 32-bit (protocol 7)`.

`CONFIG_SW_SYNC` gives Android's `libsync` the `/dev/sw_sync` device it expects.
SurfaceFlinger uses fences even with a CPU composer, so `SYNC_FILE` and
`SW_SYNC` stay enabled.

### 3.3 SELinux

The prebuilt Android 4.2.2 `sepolicy` uses an older policy format. Linux 6.12
supports policy versions 15-33, so the format should be compatible. Loading the
policy on the Vita is still unverified.

Boot parameters:

```
androidboot.selinux=permissive
```

The build produces a second DTB with `androidboot.selinux=disabled` as a
fallback. Do not make SELinux enforcing before the port works.

## 4. Android ramdisk and stage-1 init

### 4.1 Initramfs contents

The kernel embeds a single raw newc cpio built by
`scripts/build-initramfs.sh`:

1. Unpack `prebuilt/ramdisk-4.2.img` (stock Android 4.2.2 ARM ramdisk).
2. Remove goldfish/ranchu files.
3. Add `initramfs-overlay-4.2/`: `/init.vita`, `/init.vita.rc`, `/fstab.vita`,
   `/ueventd.vita.rc`, `/default.prop`, `/vita-log.sh`, `/vita-net.sh`,
   `/vita-ui.sh`, and the input keylayout/IDC files.
4. Add static ARM busybox as `/sbin/busybox` and `/bin/sh`.
5. Add the glibc Wi-Fi userspace and firmware from `vendor/vita-linux/` under
   `/vita-linux/` and `/lib/firmware/`.

When `build-initramfs.sh` runs with `GLES_MODE=sgx`, it also sets
`ro.kernel.qemu.gles=1` and appends `vita.gles.mode=sgx` to `default.prop`.
That is what lets the Android 4.2.2 EGL loader read `egl.cfg` and select the
`vita` tag for stage 3. Stage 1/2 builds leave both properties at their stock
software values.

Every cpio entry is written with uid/gid 0. The kernel is configured with
`CONFIG_INITRAMFS_SOURCE="vita-initramfs.cpio"`; because the name ends in
`.cpio`, `usr/Makefile` treats the file as a direct archive and does not try to
run `gen_init_cpio` on it.

### 4.2 `/init.vita`

The kernel's `rdinit=/init.vita` makes the busybox script PID 1. It:

1. mounts devtmpfs, proc, and sysfs;
2. finds `mmcblk{0,1,2}p12` and mounts it at `/mnt/ur0` with `rw,noatime`;
3. verifies `system.img` and `userdata.img`;
4. attaches them to `/dev/loop0` (read-only) and `/dev/loop1` (writable);
5. enables 128 MiB zram swap and sets `vm.swappiness=100`;
6. `exec /init`.

Android's init mounts a fresh tmpfs over `/dev` and mounts proc/sys itself
later. The loop associations and the `/mnt/ur0` mount survive.

If stage 1 fails, it logs the reason to `/dev/kmsg` and the console and drops to
a busybox shell. That is deliberate: without USB or a working adbd there is no
other debug channel.

### 4.3 fstab

`/fstab.vita` is mounted by Android init from the `on fs` action:

```fstab
/dev/block/loop0  /system  ext4  ro,barrier=1                              wait
/dev/block/loop1  /data    ext4  noatime,nosuid,nodev,barrier=1,noauto_da_alloc  wait
tmpfs             /cache   tmpfs rw,nosuid,nodev,noatime,mode=0755,size=64m      defaults
```

The `wait` flag waits for the loop block device that ueventd creates. Do not add
`check`: the Android ramdisk has no `e2fsck`.

### 4.4 Android init additions

`init.rc` imports `/init.${ro.hardware}.rc`; `androidboot.hardware=vita` selects
`/init.vita.rc`. It:

- mounts debugfs in `on init`;
- runs `mount_all /fstab.vita` in `on fs`;
- creates `/data/system` as `0771 system:system` and the
  `/data/system/devices/{keylayout,idc}` directories before system_server would;
- symlinks the input config files from the initramfs into
  `/data/system/devices/...`;
- in `on boot`, stops `zygote`, `surfaceflinger`, `media`, `drm`, and
  `ril-daemon`, and starts `adbd`;
- makes `/dev/graphics/fb0` writable by the `graphics` group;
- starts `vita-ui` and `vita-net` as `late_start` oneshots.

`class_start late_start` runs from the `nonencrypted` action after `on boot`, so
the Wi-Fi script sees a mounted `/data` and `/system`.

Headless gating uses properties that the stock `property_contexts` accepts
through its `default_prop` catch-all:

```sh
adb shell setprop vita.ui 1
```

or the presence of `ur0:/android/ui` before boot. The `on property:vita.ui=1`
action starts zygote and SurfaceFlinger. `class_start` skips services marked
`SVC_DISABLED`, and `stop` sets that flag even for a service that has not
started, so the framework really stays down until requested.

### 4.5 adbd

The stock ramdisk has `/sbin/adbd` in class `core`, disabled. `default.prop` sets:

```
ro.secure=0
ro.debuggable=1
ro.adb.secure=0
service.adb.tcp.port=5555
```

`init.vita.rc` runs `start adbd` in `on boot`. adbd listens on TCP without
system_server, so it is the primary debug channel. There is no USB gadget
support in the Vita kernel config.

## 5. Display path

Two display drivers are involved:

1. The bare-metal loader initializes a simple framebuffer at
   `0x20000000` (`simple-framebuffer` under `/chosen`), so the kernel can show
   early boot and panic output.
2. The LinuxOnVita `vita-drm` patch (`0005-vita-drm-display-driver.patch`) adds
   the real KMS driver. It binds the IFTU/DSI display controller, removes the
   conflicting simple framebuffer, and exposes the display through DRM.

The Vita DTS reserves 64 MiB of CDRAM for scanout (`cdram_scanout` at
`0x20400000`). DRM dumb buffers used by Android's gralloc come from this pool,
and the SGX543 can render into them directly because the driver maps the same
physical allocation into the GPU address space. `vita-drm` enables fbdev
emulation on top of KMS, so Android's stock framebuffer HAL still has a
`/dev/fb0`; `ueventd` exposes it as `/dev/graphics/fb0` and `init.vita.rc`
fixes the permissions.

This branch supports three graphics configurations:

- **Stage 1 (default):** the stock software GLES1 renderer writes to the DRM
  fbdev buffer. No page flip, but it is the recovery baseline.
- **Stage 2:** `gralloc.vita` allocates DRM dumb buffers and
  `hwcomposer.vita` page-flips them. The same software renderer is used.
- **Stage 3:** the LinuxOnVita SGX543 EGL/GLES2 stack renders directly into
  the gralloc dumb buffer; `hwcomposer.vita` page-flips it. This is the 3D
  path.

The console must not draw over the panel once Android starts. The kernel
fragment disables `CONFIG_FRAMEBUFFER_CONSOLE`; the early console is
`console=ttyS0,115200` plus `earlyprintk`, with `tty0` available only when
debugging a boot failure. See [gpu-integration.md](gpu-integration.md) for the
HAL/EGL design and the pixel-format rules.
## 6. Input

- Touch: `vita-syscon-ts` reports MT protocol B positions in 0..1920 x 0..1080.
  Android's InputReader scales them to the 960x544 logical display. The IDC file
  marks it as a touchscreen and `device.internal=1`.
- Buttons: `vita-buttons` reports the Linux key codes used by the keylayout:
  D-pad 544-547, A/B/X/Y 304/305/307/308, L1/R1 310/311, Select/Start/Mode
  314/315/316, Volume 115/114, Power 116.
- Analog sticks and the rear touchpad are not mapped yet. A `uinput` daemon can
  translate them later; `CONFIG_INPUT_UINPUT` is enabled.

EventHub looks first in `$ANDROID_ROOT/usr/...` and then in
`$ANDROID_DATA/system/devices/...`. `/system` is a read-only loop mount, so the
initramfs copies live under `/usr/...` and are symlinked into
`/data/system/devices/...` by `init.vita.rc`.

## 7. Wi-Fi

- Kernel: `mwifiex` creates `mlan0`; firmware
  `mrvl/sd8787_uapsta.bin` and `regulatory.db` are in the initramfs under
  `/lib/firmware`.
- Userspace: the prebuilt bionic image has no usable supplicant integration for
  this kernel, so the initramfs carries LinuxOnVita 1.5.0's glibc
  `wpa_supplicant` and its dependency closure under `/vita-linux/`.
- `vita-net.sh` runs as a `late_start` oneshot:
  - creates `/data/misc/dhcp` and `/data/misc/dhcpcd` (`1014:1014`, mode 0770)
    before `dhcpcd` drops to `AID_DHCP`;
  - waits for `mlan0`/`wlan0`;
  - rewrites `ur0:/android/wpa_supplicant.conf` to put the control socket under
    `/data/misc/wifi/sockets`;
  - launches the supplicant through `/vita-linux/lib/ld-linux-armhf.so.3` and
    waits for its control socket;
  - retries Android's `dhcpcd` until an IPv4 address appears;
  - writes `/data/misc/wifi/vita-net.log`, mirrors it to
    `ur0:/android/vita-net.log`, and copies the supplicant log to
    `ur0:/android/wpa_supplicant.log`.
- `netd` expects the out-of-tree `xt_qtaguid` module. Expect errors; adbd and
  basic networking should still work. Framework-level Wi-Fi settings are a later
  problem.

## 8. Debugging

- **Framebuffer console:** `console=tty0` plus fbcon. This is the only early
  output without soldering. It is overwritten if the Android UI starts.
- **UART0:** `console=ttyS0,115200 earlyprintk keep_bootcon`. Requires soldering
  to the test points; LinuxOnVita documents the pins.
- **ADB over TCP:** `adb connect <vita-ip>:5555`, then `adb shell`, `logcat -d`,
  `dmesg`. Requires Android init to reach `on boot` and Wi-Fi to associate.
- **Stage-1 shell:** on failure, `/init.vita` drops to busybox on the framebuffer
  console. Check `/dev/mmcblk*`, `losetup`, `dmesg`, and
  `/mnt/ur0/android/`.
- **Boot loop recovery:** hold **L** while powering on to bypass taiHEN plugins
  and return to LiveArea. Restore the known-good LinuxOnVita kernel/DTB pair.

## 9. Build and install sequence

1. Run `scripts/download-android-4.2.sh` once, then `scripts/build.sh` on
   Linux/WSL2/Docker, or download the CI artifact.
2. For stage 2/3, build the HALs with `scripts/build-hals.sh` and install them
   into a copy of the system image with `scripts/install-system-hals.sh`.
   Stage 3 also needs `GLES_MODE=sgx scripts/build.sh`.
3. Back up `ux0:/linux/`.
4. Copy `zImage-4.2.2` and `vita.dtb-4.2.2` to `ux0:/linux/` as `zImage` and
   `vita.dtb`. Keep the LinuxOnVita `payload.bin` and
   `baremetal-loader.skprx`.
5. Copy `system.img` and `userdata.img` to `ur0:/android/`.
6. Optionally copy `wpa_supplicant.conf` to `ur0:/android/`.
7. Launch LinuxOnVita, press **CROSS**, and watch the early console.
8. Connect adb, capture `dmesg`/`logcat`, and fix the first failure.
9. Only after the headless Android boot is stable, try `vita.ui=1` and test the
   graphics stages one at a time, starting with stage 1.

Keep a known-good LinuxOnVita `zImage`/`vita.dtb` pair on the card so you can
switch back and confirm the loader still works.

## 10. Known unknowns

- Android 4.2.2 has not been booted on hardware in this branch.
- Stage 2 page flip and the software-layout fourcc (`ABGR8888`) are unverified.
- Stage 3 SGX rendering, GLES2, and SurfaceFlinger composition are unverified.
- The 64 MiB CDRAM pool is shared by scanout buffers, textures, and 3D render
  targets; large workloads may exhaust it.
- The Android `sepolicy` has not been loaded on the Vita in this branch.
- `adbd`, `netd`, and the glibc supplicant have not been validated with the
  4.2.2 image.
- `/data` is a 512 MiB image; the first Dalvik boot and dexopt may fill it
  faster than expected.
