#!/usr/bin/env bash
# Install (or remove) the Vita graphics HALs in an Android 4.2.2 system image.
#
# The system image is modified offline with debugfs.  The image must not be
# mounted or open in an emulator while this runs.
#
# Stages:
#   1  stock Android: software GLES1 + the image's gralloc/HWC.  This also
#      removes any Vita graphics files a previous run installed.
#   2  gralloc.vita + hwcomposer.vita, stock software GLES1 (DRM page flip).
#   3  stage 2 plus the LinuxOnVita SGX543 EGL/GLES2 stack.  The initramfs
#      must be built with GLES_MODE=sgx so ro.kernel.qemu.gles=1 makes the
#      Android EGL loader read /system/lib/egl/egl.cfg.
#
# Usage:
#   scripts/install-system-hals.sh --stage 2 /path/to/system.img
#   scripts/install-system-hals.sh --stage 3 build/out/hals system.img
#
# Requires debugfs from e2fsprogs.

set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
STAGE=1
HALS=""

usage() {
    cat <<EOF
usage: $0 [--stage 1|2|3] [HAL_DIR] SYSTEM_IMG

  --stage N   graphics stage to install (default: 1)
  HAL_DIR     directory containing the ndk-build outputs
              (default: build/out/hals)
EOF
}

die() {
    echo "install-system-hals: $*" >&2
    exit 1
}

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)
            [ $# -ge 2 ] || die "--stage needs a value"
            STAGE=$2
            shift 2
            ;;
        --stage=*)
            STAGE=${1#--stage=}
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            die "unknown option: $1"
            ;;
        *)
            break
            ;;
    esac
done

case "$STAGE" in
    1|2|3) ;;
    *) die "stage must be 1, 2 or 3" ;;
esac

if [ $# -eq 1 ]; then
    IMAGE=$1
elif [ $# -eq 2 ]; then
    HALS=$1
    IMAGE=$2
else
    usage >&2
    exit 1
fi

HALS=${HALS:-"$ROOT/build/out/hals"}
[ -f "$IMAGE" ] || die "system image not found: $IMAGE"
command -v debugfs >/dev/null 2>&1 || die "debugfs is required (install e2fsprogs)"

WORK="$ROOT/build/system-hals-stage"
rm -rf "$WORK"
mkdir -p "$WORK"

CMDS="$WORK/debugfs.cmd"
: > "$CMDS"

need_file() {
    [ -f "$HALS/$1" ] || die "missing $HALS/$1 (run scripts/build-hals.sh)"
}

# debugfs's 'write' refuses to overwrite, so every install is rm+write.  A
# failed rm on a fresh image is expected.
stage_file() {
    local src=$1 dst=$2
    printf 'rm %s\n' "$dst" >> "$CMDS"
    printf 'write %s %s\n' "$src" "$dst" >> "$CMDS"
    printf 'sif %s mode 0100644\n' "$dst" >> "$CMDS"
}

mkdir_cmd() {
    printf 'mkdir %s\n' "$1" >> "$CMDS"
}

remove_cmd() {
    printf 'rm %s\n' "$1" >> "$CMDS"
}

printf 'mkdir /system/lib/egl\n' >> "$CMDS"
printf 'mkdir /system/lib/hw\n' >> "$CMDS"

# Remove everything first so switching from stage 3 back to stage 1 really
# restores the stock EGL driver.
for path in \
    /system/lib/hw/gralloc.vita.so \
    /system/lib/hw/hwcomposer.vita.so \
    /system/lib/libEGL_vita.so \
    /system/lib/libGLESv2_vita.so \
    /system/lib/libGLESv1_CM_vita.so \
    /system/lib/egl/libEGL_vita.so \
    /system/lib/egl/libGLESv2_vita.so \
    /system/lib/egl/libGLESv1_CM_vita.so \
    /system/lib/egl/egl.cfg; do
    remove_cmd "$path"
done

case "$STAGE" in
    1)
        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
EOF
        ;;
    2)
        need_file gralloc.vita.so
        need_file hwcomposer.vita.so
        stage_file "$HALS/gralloc.vita.so" /system/lib/hw/gralloc.vita.so
        stage_file "$HALS/hwcomposer.vita.so" /system/lib/hw/hwcomposer.vita.so
        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
EOF
        ;;
    3)
        need_file gralloc.vita.so
        need_file hwcomposer.vita.so
        need_file libEGL_vita.so
        need_file libGLESv2_vita.so
        need_file libGLESv1_CM_vita.so

        stage_file "$HALS/gralloc.vita.so" /system/lib/hw/gralloc.vita.so
        stage_file "$HALS/hwcomposer.vita.so" /system/lib/hw/hwcomposer.vita.so

        # The Android loader dlopens the tag libraries from /system/lib/egl,
        # but bionic resolves their DT_NEEDED entries from /system/lib.
        for lib in libEGL_vita.so libGLESv2_vita.so libGLESv1_CM_vita.so; do
            stage_file "$HALS/$lib" "/system/lib/$lib"
            stage_file "$HALS/$lib" "/system/lib/egl/$lib"
        done

        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
0 1 vita
EOF
        ;;
esac

stage_file "$WORK/egl.cfg" /system/lib/egl/egl.cfg

echo "==> applying stage $STAGE to $IMAGE"
debugfs -w -f "$CMDS" "$IMAGE" >/dev/null 2>&1 || true

check_present() {
    debugfs -R "stat $1" "$IMAGE" 2>/dev/null | grep -q 'Inode:'
}

check_absent() {
    if debugfs -R "stat $1" "$IMAGE" 2>/dev/null | grep -q 'Inode:'; then
        die "failed to remove $1"
    fi
}

if [ "$STAGE" = "1" ]; then
    for path in \
        /system/lib/hw/gralloc.vita.so \
        /system/lib/hw/hwcomposer.vita.so \
        /system/lib/libEGL_vita.so \
        /system/lib/libGLESv2_vita.so \
        /system/lib/libGLESv1_CM_vita.so; do
        check_absent "$path"
    done
else
    check_present /system/lib/hw/gralloc.vita.so || die "gralloc.vita.so not installed"
    check_present /system/lib/hw/hwcomposer.vita.so || die "hwcomposer.vita.so not installed"
fi

if [ "$STAGE" = "3" ]; then
    for path in \
        /system/lib/libEGL_vita.so \
        /system/lib/libGLESv2_vita.so \
        /system/lib/libGLESv1_CM_vita.so \
        /system/lib/egl/libEGL_vita.so \
        /system/lib/egl/libGLESv2_vita.so \
        /system/lib/egl/libGLESv1_CM_vita.so; do
        check_present "$path" || die "$path not installed"
    done
fi

check_present /system/lib/egl/egl.cfg || die "egl.cfg not installed"

echo "==> stage $STAGE installed"
if [ "$STAGE" = "3" ]; then
    echo "    reminder: build the initramfs with GLES_MODE=sgx"
fi
