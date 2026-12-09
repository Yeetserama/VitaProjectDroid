# prebuilt

Small, redistributable pieces committed so the build only needs the kernel
source, an ARM cross compiler, and the downloaded Android 4.2.2 SDK images.

| File | Size | SHA-256 | Origin |
| --- | --- | --- | --- |
| `busybox-armv7l` | 1,152,216 | `CD04052B8B6885F75F50B2A280BFCBF849D8710C8E61D369C533ACF307EDA064` | <https://busybox.net/downloads/binaries/1.31.0-defconfig-multiarch-musl/busybox-armv7l> |

`busybox-armv7l` is a statically linked ARM EABI executable with no
interpreter (verified with `pyelftools`). It provides the stage-1 shell,
`mount`, `losetup`, `mkswap`, `swapon`, `mdev`, and the other applets used by
`/init.vita`.

The Android 4.2.2 ramdisk and system image are **not** committed. Run
`scripts/download-android-4.2.sh` once; it downloads the pinned
`armeabi-v7a-17_r06.zip` (124,437,041 bytes, SHA1
`a18a3fd0958ec4ef52507f58e414fc5c7dfd59d6`), verifies it, extracts the ramdisk
and system image, and creates a fresh 512 MiB ext4 userdata image:

| Output | Purpose |
| --- | --- |
| `ramdisk-4.2.img` | unpacked into the initramfs |
| `system-4.2.img` | copy to `ur0:/android/system.img` |
| `userdata-4.2.img` | copy to `ur0:/android/userdata.img` |

No Android SDK, `sdkmanager`, or license prompt is involved. The downloaded
images are ignored by git.
