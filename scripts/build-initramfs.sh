#!/usr/bin/env bash
# Assemble the Android 4.2.2 initramfs for the PlayStation Vita.
#
# Inputs:
#   prebuilt/ramdisk-4.2.img   stock Android 4.2.2 SDK ramdisk (gzip cpio)
#   prebuilt/busybox-armv7l    static ARM busybox used by /init.vita
#   initramfs-overlay-4.2/     Vita-specific init, fstab, input files
#   vendor/vita-linux/         glibc wpa_supplicant + firmware
#
# Output:
#   A raw newc cpio archive with uid/gid 0 for every entry.  The kernel build
#   embeds it directly (CONFIG_INITRAMFS_SOURCE=...cpio).
#
# Usage:
#   scripts/build-initramfs.sh [OUTPUT.cpio] [STAGING_DIR]
#   GLES_MODE=sgx scripts/build-initramfs.sh   # stage 3: enable egl.cfg

set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OUT=${1:-"$ROOT/build/initramfs.cpio-4.2.2"}
STAGE=${2:-"$ROOT/build/initramfs-root-4.2.2"}

echo "build-initramfs.sh: Android 4.2.2 (API 17)"
echo "build-initramfs.sh: OUT=$OUT"
echo "build-initramfs.sh: STAGE=$STAGE"

RAMDISK="$ROOT/prebuilt/ramdisk-4.2.img"
# armeabi-v7a/ramdisk.img from armeabi-v7a-17_r06.zip
RAMDISK_SHA256="083839999806D2B04E94B422B7154A5E92B53D1564EB981D81FFF216EDA623F3"
OVERLAY="$ROOT/initramfs-overlay-4.2"
BUSYBOX="$ROOT/prebuilt/busybox-armv7l"
BUSYBOX_SHA256="CD04052B8B6885F75F50B2A280BFCBF849D8710C8E61D369C533ACF307EDA064"
VENDOR="$ROOT/vendor/vita-linux"

die() {
    echo "build-initramfs: $*" >&2
    exit 1
}

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        die "need sha256sum or shasum to verify prebuilt inputs"
    fi
}

check_sha256() {
    local file=$1 expected=$2 actual
    actual=$(sha256_of "$file" | tr '[:lower:]' '[:upper:]')
    [ "$actual" = "$expected" ] || die "SHA-256 mismatch for $file: got $actual, expected $expected"
}

command -v python3 >/dev/null 2>&1 || die "python3 is required"
[ -f "$RAMDISK" ] || die "missing $RAMDISK (run scripts/download-android-4.2.sh first)"
[ -f "$BUSYBOX" ] || die "missing $BUSYBOX"
[ -d "$OVERLAY" ] || die "missing $OVERLAY"
[ -d "$VENDOR" ] || die "missing $VENDOR"

check_sha256 "$RAMDISK" "$RAMDISK_SHA256"
check_sha256 "$BUSYBOX" "$BUSYBOX_SHA256"

echo "==> unpacking Android 4.2.2 ramdisk"
rm -rf "$STAGE"
mkdir -p "$STAGE"
python3 "$ROOT/scripts/unpack_cpio.py" "$RAMDISK" "$STAGE"

# The Vita never runs on goldfish/ranchu.  Removing these also prevents a
# stale fstab or ueventd rule from being picked up by accident.
rm -f \
    "$STAGE/init.goldfish.rc" \
    "$STAGE/init.ranchu.rc" \
    "$STAGE/ueventd.goldfish.rc" \
    "$STAGE/ueventd.ranchu.rc" \
    "$STAGE/fstab.goldfish" \
    "$STAGE/fstab.ranchu"

[ -x "$STAGE/init" ] || die "Android init missing from ramdisk"
[ -x "$STAGE/sbin/adbd" ] || die "adbd missing from ramdisk"

echo "==> adding Vita overlay for Android 4.2.2"
cp -a "$OVERLAY/." "$STAGE/"

# Stage 3 (SGX GLES2) selects libEGL_vita through /system/lib/egl/egl.cfg.
# Android 4.2.2's loader ignores egl.cfg and forces the software renderer
# while ro.kernel.qemu.gles=0, so flip that property for the SGX build.
#
# vita.gles.mode tells gralloc.vita which byte order the renderer leaves in
# the scanout buffers.  It has to be a static property: every process reads it
# before its first allocation, and stage 3's SGX render targets are ARGB8888.
GLES_MODE=${GLES_MODE:-sw}
case "$GLES_MODE" in
    sw)
        ;;
    sgx)
        echo "==> GLES mode: sgx (egl.cfg tag 'vita')"
        sed -i 's/^ro\.kernel\.qemu\.gles=0$/ro.kernel.qemu.gles=1/' \
            "$STAGE/default.prop"
        grep -q '^ro\.kernel\.qemu\.gles=1$' "$STAGE/default.prop" || \
            die "could not enable ro.kernel.qemu.gles in default.prop"
        printf '\n# Stage 3: SGX543 renders ARGB8888 into CDRAM dumb buffers.\nvita.gles.mode=sgx\n' \
            >> "$STAGE/default.prop"
        ;;
    *)
        die "GLES_MODE must be 'sw' or 'sgx'"
        ;;
esac

# A Git checkout on Windows does not preserve execute bits.  Restore them here
# so the checks below do not fail on an otherwise correct tree.
chmod 0755 "$STAGE/init.vita" "$STAGE/vita-log.sh" "$STAGE/vita-net.sh" \
    "$STAGE/vita-ui.sh" "$STAGE/vita-dhcp.sh" 2>/dev/null || true

echo "==> installing busybox"
mkdir -p "$STAGE/sbin" "$STAGE/bin"
cp "$BUSYBOX" "$STAGE/sbin/busybox"
chmod 0755 "$STAGE/sbin/busybox"
# /init.vita has a #!/bin/sh shebang, so this must exist before the script
# runs.  busybox --install -s /bin adds the rest of the applets at boot.
ln -sfn /sbin/busybox "$STAGE/bin/sh"

echo "==> installing glibc Wi-Fi userspace"
mkdir -p "$STAGE/vita-linux" "$STAGE/vita-linux/lib" "$STAGE/vita-linux/usr/lib"
cp -a "$VENDOR/." "$STAGE/vita-linux/"
rm -f "$STAGE/vita-linux/README.md"
chmod 0755 \
    "$STAGE/vita-linux/usr/sbin/wpa_supplicant" \
    "$STAGE/vita-linux/lib/ld-linux-armhf.so.3" 2>/dev/null || true
ln -sfn libatomic.so.1.2.0 "$STAGE/vita-linux/lib/libatomic.so.1"
ln -sfn libnl-3.so.200.26.0 "$STAGE/vita-linux/usr/lib/libnl-3.so.200"
ln -sfn libnl-genl-3.so.200.26.0 "$STAGE/vita-linux/usr/lib/libnl-genl-3.so.200"

# The kernel firmware loader only looks in /lib/firmware, not in the private
# /vita-linux tree.  Keep a copy there for mwifiex and cfg80211.
mkdir -p "$STAGE/lib"
cp -a "$VENDOR/lib/firmware" "$STAGE/lib/"

echo "==> checking required files"
REQUIRED_FILES="
    $STAGE/init
    $STAGE/init.vita
    $STAGE/init.vita.rc
    $STAGE/fstab.vita
    $STAGE/ueventd.vita.rc
    $STAGE/default.prop
    $STAGE/vita-log.sh
    $STAGE/vita-ui.sh
    $STAGE/vita-dhcp.sh
    $STAGE/wpa_supplicant.conf
    $STAGE/bin/sh
    $STAGE/sbin/busybox
    $STAGE/sbin/adbd
    $STAGE/sbin/ueventd
    $STAGE/usr/keylayout/PlayStation_Vita_Buttons__Syscon_.kl
    $STAGE/usr/idc/PlayStation_Vita_Touchscreen__Syscon_.idc
    $STAGE/vita-linux/usr/sbin/wpa_supplicant
    $STAGE/vita-linux/lib/ld-linux-armhf.so.3
    $STAGE/vita-linux/usr/lib/libssl.so.3
    $STAGE/vita-linux/usr/lib/libcrypto.so.3
    $STAGE/lib/firmware/mrvl/sd8787_uapsta.bin
    $STAGE/lib/firmware/regulatory.db
"
for path in $REQUIRED_FILES; do
    # Use -L as well: bin/sh is an absolute symlink to /sbin/busybox, and -e
    # on the build host would follow it into the host's own root filesystem.
    [ -e "$path" ] || [ -L "$path" ] || die "missing required initramfs file: ${path#"$STAGE"/}"
done

for script in init.vita vita-log.sh vita-net.sh vita-ui.sh vita-dhcp.sh; do
    [ -x "$STAGE/$script" ] || die "$script is not executable"
done
[ -x "$STAGE/vita-linux/usr/sbin/wpa_supplicant" ] || die "wpa_supplicant is not executable"

echo "==> packing newc cpio"
mkdir -p "$(dirname "$OUT")"
python3 "$ROOT/scripts/pack_cpio.py" "$STAGE" "$OUT"

echo
echo "initramfs: $OUT"
ls -lh "$OUT"
echo "sha256: $(sha256_of "$OUT")"
