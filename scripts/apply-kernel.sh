#!/usr/bin/env bash
# Build the Android 4.2.2 kernel for the PlayStation Vita (PCH-1000).
#
# The kernel is incognitojam/linux_vita (branch vita-port-6.12.0) plus:
#   - LinuxOnVita's kernel patch series (vita-drm display, SGX543 PTLA 2D and
#     the 3D submit UAPI, SD2Vita, buttons, cpufreq),
#   - the Android 4.2 drivers backported by this project (ashmem, logger,
#     lowmemorykiller),
#   - the 32-bit binder ABI, and
#   - kernel/config/vita-android-4.2.fragment.
#
# Usage:
#   scripts/apply-kernel.sh [KERNEL_SRC] [INITRAMFS.cpio] [OUTPUT_DIR]
#
# Environment:
#   CROSS_COMPILE   default arm-linux-gnueabihf-
#   JOBS            default nproc
#   VITA_PATCHES    set to 0 to skip the LinuxOnVita patch series

set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
KERNEL_SRC=${1:-"$ROOT/build/linux_vita"}
INITRAMFS=${2:-"$ROOT/build/initramfs.cpio-4.2.2"}
OUT=${3:-"$ROOT/build/out"}
VITA_PATCHES=${VITA_PATCHES:-1}
PATCH_DIR="$ROOT/third_party/linuxonvita/patches/kernel"
KERNEL_REF="a33b819fd7174f60b1d5bcb613de565b3f046687"
VERSION_SUFFIX="-4.2.2"

echo "apply-kernel.sh: Android 4.2.2 (API 17)"
echo "apply-kernel.sh: KERNEL_SRC=$KERNEL_SRC"
echo "apply-kernel.sh: INITRAMFS=$INITRAMFS"
echo "apply-kernel.sh: OUT=$OUT"

CROSS_COMPILE=${CROSS_COMPILE:-arm-linux-gnueabihf-}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
ARCH=arm

BOOTARGS="earlyprintk console=ttyS0,115200 androidboot.hardware=vita androidboot.selinux=permissive androidboot.console=ttyS0 androidboot.serialno=PCH1000 rdinit=/init.vita"
FRAGMENT="$ROOT/kernel/config/vita-android-4.2.fragment"
LOCALVERSION="-vita-android-4.2"

die() {
    echo "apply-kernel: $*" >&2
    exit 1
}

require_symbol() {
    local sym=$1
    if ! grep -q "^${sym}=y$" "$KERNEL_SRC/.config"; then
        echo "apply-kernel: required kernel symbol ${sym}=y is missing" >&2
        echo "apply-kernel: check the fragment and the kernel build log" >&2
        exit 1
    fi
}

require_absent() {
    local sym=$1
    # A symbol whose dependency is disabled disappears from .config entirely,
    # so absence of an assignment is the success case.  Only =y/=m fail.
    if grep -q "^${sym}=" "$KERNEL_SRC/.config"; then
        echo "apply-kernel: required kernel symbol ${sym} is enabled" >&2
        grep "^${sym}=" "$KERNEL_SRC/.config" >&2
        echo "apply-kernel: check the fragment and the kernel build log" >&2
        exit 1
    fi
}

apply_patch() {
    local patch=$1 normalized
    echo "==> applying $(basename "$patch")"

    # The tarball download is not a git repository, and patches 0002/0003 have
    # stale hunk line counts.  git apply --recount handles both cases and works
    # outside a repository.  Normalize CRLF first: a Git checkout on Windows
    # can leave the vendored patch files with CRLF endings.
    normalized=$(mktemp "${TMPDIR:-/tmp}/vita-patch.XXXXXX")
    sed 's/\r$//' "$patch" > "$normalized"

    if command -v git >/dev/null 2>&1; then
        # Run from the temporary directory and target the kernel tree with
        # --directory.  The build directory may sit inside this project's
        # checkout, and git apply silently skips new files under an ignored
        # path such as build/ when it discovers that outer repository.
        #
        # Some upstream kernel files have CRLF line endings.  A Windows
        # checkout with core.autocrlf=true hides that, but the Linux CI runner
        # does not, so ignore end-of-line differences when matching context.
        if ! (cd "$(dirname "$normalized")" \
                && git apply --recount --unsafe-paths --ignore-space-change \
                    --directory="$KERNEL_SRC" --check "$normalized" \
                && git apply --recount --unsafe-paths --ignore-space-change \
                    --directory="$KERNEL_SRC" "$normalized"); then
            rm -f "$normalized"
            die "patch does not apply: $(basename "$patch")"
        fi
    elif ! patch -p1 -d "$KERNEL_SRC" --batch --forward < "$normalized"; then
        rm -f "$normalized"
        die "patch does not apply: $(basename "$patch")"
    fi
    rm -f "$normalized"
}

[ -d "$KERNEL_SRC" ] || die "kernel tree not found: $KERNEL_SRC"
KERNEL_SRC=$(cd "$KERNEL_SRC" && pwd)
[ -f "$KERNEL_SRC/Makefile" ] || die "$KERNEL_SRC is not a kernel tree"
[ -f "$INITRAMFS" ] || die "initramfs not found: $INITRAMFS (run build-initramfs.sh first)"
command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1 || die "cross compiler ${CROSS_COMPILE}gcc not found"
command -v fdtput >/dev/null 2>&1 || die "fdtput not found (install device-tree-compiler)"
command -v fdtget >/dev/null 2>&1 || die "fdtget not found (install device-tree-compiler)"

mkdir -p "$OUT"

if [ "$VITA_PATCHES" = "1" ]; then
    if [ -f "$KERNEL_SRC/drivers/gpu/drm/vita/vita_drm.c" ]; then
        echo "==> LinuxOnVita patch series already present"
    else
        [ -d "$PATCH_DIR" ] || die "LinuxOnVita patch directory missing: $PATCH_DIR"
        for patch in "$PATCH_DIR"/*.patch; do
            [ -f "$patch" ] || die "no LinuxOnVita patches in $PATCH_DIR"
            apply_patch "$patch"
        done
        [ -f "$KERNEL_SRC/drivers/gpu/drm/vita/vita_drm.c" ] \
            || die "vita-drm was not created by the LinuxOnVita patch series"
        [ -f "$KERNEL_SRC/include/uapi/drm/vita_drm.h" ] \
            || die "vita_drm UAPI header was not created"
    fi
else
    echo "==> VITA_PATCHES=0: assuming the LinuxOnVita series is already applied"
fi

echo "==> copying Android 4.2 drivers"
for driver in ashmem logger lowmemorykiller; do
    rm -rf "$KERNEL_SRC/drivers/misc/$driver"
    cp -a "$ROOT/kernel/$driver" "$KERNEL_SRC/drivers/misc/$driver"
done

echo "==> wiring Android drivers and Vita DTBs into the tree"
python3 "$ROOT/scripts/patch-kernel-tree.py" "$KERNEL_SRC"

grep -qF -- '-DBINDER_IPC_32BIT' "$KERNEL_SRC/drivers/android/Makefile" \
    || die "drivers/android/Makefile does not select the 32-bit binder ABI"

echo "==> configuring kernel"
make -C "$KERNEL_SRC" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" vita_defconfig >/dev/null

# Install the assembled initramfs where the kernel's usr/Makefile expects it.
# The .cpio suffix is important: usr/Makefile then uses the file directly
# instead of treating it as a gen_init_cpio file list.
cp "$INITRAMFS" "$KERNEL_SRC/vita-initramfs.cpio"

"$KERNEL_SRC/scripts/kconfig/merge_config.sh" \
    -m -O "$KERNEL_SRC" \
    "$KERNEL_SRC/.config" "$FRAGMENT"

"$KERNEL_SRC/scripts/config" --file "$KERNEL_SRC/.config" \
    --set-str LOCALVERSION "$LOCALVERSION"

make -C "$KERNEL_SRC" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig

"$KERNEL_SRC/scripts/config" --file "$KERNEL_SRC/.config" \
    --set-str INITRAMFS_SOURCE "vita-initramfs.cpio" \
    --enable INITRAMFS_COMPRESSION_NONE \
    --disable INITRAMFS_COMPRESSION_GZIP \
    --disable INITRAMFS_COMPRESSION_BZIP2 \
    --disable INITRAMFS_COMPRESSION_LZMA \
    --disable INITRAMFS_COMPRESSION_XZ \
    --disable INITRAMFS_COMPRESSION_LZO \
    --disable INITRAMFS_COMPRESSION_LZ4 \
    --disable INITRAMFS_COMPRESSION_ZSTD \
    --set-val INITRAMFS_ROOT_UID 0 \
    --set-val INITRAMFS_ROOT_GID 0

make -C "$KERNEL_SRC" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig

echo "==> checking required kernel configuration"
for sym in \
    CONFIG_ASHMEM \
    CONFIG_ANDROID_BINDER_IPC \
    CONFIG_ANDROID_LOW_MEMORY_KILLER \
    CONFIG_ARM_VITA_CPUFREQ \
    CONFIG_BLK_DEV_LOOP \
    CONFIG_CGROUPS \
    CONFIG_MEMCG \
    CONFIG_MEMCG_V1 \
    CONFIG_CGROUP_CPUACCT \
    CONFIG_DEBUG_FS \
    CONFIG_DEVTMPFS \
    CONFIG_DMA_SHARED_BUFFER \
    CONFIG_DRM \
    CONFIG_DRM_FBDEV_EMULATION \
    CONFIG_DRM_VITA \
    CONFIG_EXFAT_FS \
    CONFIG_EXT4_FS \
    CONFIG_EXT4_FS_SECURITY \
    CONFIG_FB \
    CONFIG_FUSE_FS \
    CONFIG_INPUT_EVDEV \
    CONFIG_INPUT_MISC \
    CONFIG_INPUT_UINPUT \
    CONFIG_LOG \
    CONFIG_MWIFIEX \
    CONFIG_MWIFIEX_SDIO \
    CONFIG_SECURITY_SELINUX \
    CONFIG_SECURITY_SELINUX_DEVELOP \
    CONFIG_SW_SYNC \
    CONFIG_SYNC_FILE \
    CONFIG_TMPFS \
    CONFIG_VFAT_FS \
    CONFIG_ZRAM; do
    require_symbol "$sym"
done

# SurfaceFlinger owns the panel.  fbcon would draw printk over it and there is
# no VT switch back to the UI.
require_absent CONFIG_FRAMEBUFFER_CONSOLE

# btmrvl_sdio shares the SD8787 firmware with mwifiex.  If it binds, its
# probe blocks for ~100 s waiting for a BT image, then fails and resets the
# card, taking Wi-Fi down every ~2 minutes.
for sym in CONFIG_BT_MRVL CONFIG_BT_MRVL_SDIO; do
    require_absent "$sym"
done

# cfg80211 power save lets the SD8787 sleep between beacons; on this firmware
# it can drop unicast frames, which looks like a working DHCP lease but a dead
# ping/adb connection.  Keep the station awake.
require_absent CONFIG_CFG80211_DEFAULT_PS

grep -q '^CONFIG_INITRAMFS_SOURCE="vita-initramfs.cpio"$' "$KERNEL_SRC/.config" \
    || die "CONFIG_INITRAMFS_SOURCE was not set"
grep -q '^CONFIG_LSM=".*selinux' "$KERNEL_SRC/.config" \
    || die "SELinux is not in CONFIG_LSM"
grep -q '^CONFIG_ANDROID_BINDER_DEVICES="binder' "$KERNEL_SRC/.config" \
    || die "CONFIG_ANDROID_BINDER_DEVICES was not set"

echo "==> building zImage and vita1000.dtb"
make -C "$KERNEL_SRC" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" \
    zImage vita1000.dtb

ZIMAGE="$KERNEL_SRC/arch/arm/boot/zImage"
DTB="$KERNEL_SRC/arch/arm/boot/dts/vita1000.dtb"
[ -f "$ZIMAGE" ] || die "build did not produce $ZIMAGE"
[ -f "$DTB" ] || die "build did not produce $DTB"

echo "==> checking the LinuxOnVita display/GPU device tree"
# compatible is a string list, and fdtget prints every entry on one line
# ("vita,sgx543 img,sgx543").  Compare words instead of the whole property.
fdt_has_string() {
    local value
    value=$(fdtget -t s "$DTB" "$1" "$2" 2>/dev/null) || return 1
    case " $value " in
        *" $3 "*) return 0 ;;
    esac
    return 1
}

fdt_has_string /soc/gpu compatible vita,sgx543 \
    || die "vita-drm GPU node missing from $DTB"
fdt_has_string /soc/display@e5020000 compatible vita,iftu-display \
    || die "vita-drm display node missing from $DTB"
[ "$(fdtget -t s "$DTB" /soc/display@e5020000 status)" = "okay" ] \
    || die "vita-drm display node is not enabled in $DTB"

echo "==> collecting artifacts"
cp "$ZIMAGE" "$OUT/zImage${VERSION_SUFFIX}"
cp "$DTB" "$OUT/vita1000.dtb${VERSION_SUFFIX}"
cp "$DTB" "$OUT/vita.dtb${VERSION_SUFFIX}"
cp "$INITRAMFS" "$OUT/initramfs.cpio${VERSION_SUFFIX}"

fdtput -t s "$OUT/vita.dtb${VERSION_SUFFIX}" /chosen bootargs "$BOOTARGS"

cp "$OUT/vita.dtb${VERSION_SUFFIX}" "$OUT/vita-selinux-disabled.dtb${VERSION_SUFFIX}"
fdtput -t s "$OUT/vita-selinux-disabled.dtb${VERSION_SUFFIX}" /chosen bootargs \
    "${BOOTARGS/androidboot.selinux=permissive/androidboot.selinux=disabled}"

{
    echo "android version: 4.2.2 (API 17)"
    echo "kernel: incognitojam/linux_vita vita-port-6.12.0"
    echo "kernel commit: $KERNEL_REF"
    echo "gpu/display: LinuxOnVita vita-drm + SGX543 patch series"
    echo "gpu uapi: third_party/linuxonvita/include/uapi/drm/vita_drm.h"
    echo "built: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "toolchain: $("${CROSS_COMPILE}gcc" --version | head -n 1)"
    echo "binder ABI: 32-bit (protocol 7)"
    echo "logger: kernel CONFIG_LOG (4.2 userspace)"
    echo "lowmemorykiller: kernel CONFIG_ANDROID_LOW_MEMORY_KILLER"
    echo "wifi: v6 (disable_scan_offload=1, adb listener check, main-lookup rule repair, carrier-gated dhcpcd, watchdog)"
    echo "wifi ps: disabled (CONFIG_CFG80211_DEFAULT_PS is not set)"
    echo "bt: Marvell SD8787 SDIO transport disabled (shares firmware with mwifiex)"
    echo "initramfs bytes: $(stat -c %s "$OUT/initramfs.cpio${VERSION_SUFFIX}" 2>/dev/null || wc -c < "$OUT/initramfs.cpio${VERSION_SUFFIX}")"
    echo "zImage bytes: $(stat -c %s "$OUT/zImage${VERSION_SUFFIX}" 2>/dev/null || wc -c < "$OUT/zImage${VERSION_SUFFIX}")"
    echo
    echo "bootargs (vita.dtb):"
    echo "$BOOTARGS"
    echo
    echo "bootargs (vita-selinux-disabled.dtb):"
    echo "${BOOTARGS/androidboot.selinux=permissive/androidboot.selinux=disabled}"
} > "$OUT/build-info.txt${VERSION_SUFFIX}"

(
    cd "$OUT"
    sha256sum zImage${VERSION_SUFFIX} vita.dtb${VERSION_SUFFIX} vita1000.dtb${VERSION_SUFFIX} \
        vita-selinux-disabled.dtb${VERSION_SUFFIX} initramfs.cpio${VERSION_SUFFIX} \
        > SHA256SUMS${VERSION_SUFFIX}
)

echo
echo "artifacts in $OUT:"
ls -lh "$OUT"/zImage${VERSION_SUFFIX} "$OUT"/vita*.dtb${VERSION_SUFFIX} \
    "$OUT"/initramfs.cpio${VERSION_SUFFIX} "$OUT"/SHA256SUMS${VERSION_SUFFIX}
cat "$OUT/SHA256SUMS${VERSION_SUFFIX}"
