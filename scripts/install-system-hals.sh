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
#      Android EGL loader read lib/egl/egl.cfg inside the image (mounted at
#      /system/lib/egl/egl.cfg on the device).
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

# The system image contains the contents of /system, not a /system directory
# of its own.  All paths below are therefore relative to the image root: the
# device's /system/lib/hw/... is /lib/hw/... inside this image.

WORK="$ROOT/build/system-hals-stage"
rm -rf "$WORK"
mkdir -p "$WORK"

LOG="$WORK/debugfs.log"
: > "$LOG"

# Run one debugfs request at a time.  The old single batch file hid which
# command failed and debugfs kept going after errors, so a failed write looked
# like a successful install.  Each helper below checks the result and prints
# the tail of the debugfs log on failure.
debugfs_run() {
    debugfs -w -R "$1" "$IMAGE" >>"$LOG" 2>&1
}

debugfs_exists() {
    debugfs -R "stat $1" "$IMAGE" 2>/dev/null | grep -q 'Inode:'
}

debugfs_fail() {
    echo "--- debugfs log (last 20 lines) ---" >&2
    tail -n 20 "$LOG" >&2 || true
    echo "-----------------------------------" >&2
    die "$1"
}

ensure_dir() {
    if ! debugfs_exists "$1"; then
        debugfs_run "mkdir $1" || debugfs_fail "could not create $1"
    fi
    debugfs_exists "$1" || debugfs_fail "directory does not exist after mkdir: $1"
}

remove_file() {
    if debugfs_exists "$1"; then
        debugfs_run "rm $1" || debugfs_fail "could not remove $1"
    fi
}

stage_file() {
    local src=$1 dst=$2
    [ -f "$src" ] || die "missing $src (run scripts/build-hals.sh)"
    remove_file "$dst"
    debugfs_run "write $src $dst" || debugfs_fail "could not write $dst"
    debugfs_exists "$dst" || debugfs_fail "file is missing after write: $dst"
    # do_write_internal already creates the file 0755, which Android accepts
    # for a shared library.  Do not fail the install if an older debugfs does
    # not understand the mode field.
    debugfs_run "sif $dst mode 0100644" \
        || echo "install-system-hals: warning: could not set mode on $dst" >&2
}

ensure_dir /lib/egl
ensure_dir /lib/hw

# Remove everything first so switching from stage 3 back to stage 1 really
# restores the stock EGL driver.
for path in \
    /lib/hw/gralloc.vita.so \
    /lib/hw/hwcomposer.vita.so \
    /lib/libEGL_vita.so \
    /lib/libGLESv2_vita.so \
    /lib/libGLESv1_CM_vita.so \
    /lib/egl/libEGL_vita.so \
    /lib/egl/libGLESv2_vita.so \
    /lib/egl/libGLESv1_CM_vita.so; do
    remove_file "$path"
done

case "$STAGE" in
    1)
        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
EOF
        ;;
    2)
        # Stage 2 keeps Android's software GLES1 but replaces the buffer
        # allocator and composer so frames can be page-flipped through DRM.
        stage_file "$HALS/gralloc.vita.so" /lib/hw/gralloc.vita.so
        stage_file "$HALS/hwcomposer.vita.so" /lib/hw/hwcomposer.vita.so
        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
EOF
        ;;
    3)
        stage_file "$HALS/gralloc.vita.so" /lib/hw/gralloc.vita.so
        stage_file "$HALS/hwcomposer.vita.so" /lib/hw/hwcomposer.vita.so

        # The Android loader dlopens the tag libraries from the device's
        # /system/lib/egl, but bionic resolves their DT_NEEDED entries from
        # /system/lib.  Both are lib/... inside this image.
        for lib in libEGL_vita.so libGLESv2_vita.so libGLESv1_CM_vita.so; do
            stage_file "$HALS/$lib" "/lib/$lib"
            stage_file "$HALS/$lib" "/lib/egl/$lib"
        done

        cat > "$WORK/egl.cfg" <<'EOF'
0 0 android
0 1 vita
EOF
        ;;
esac

stage_file "$WORK/egl.cfg" /lib/egl/egl.cfg

if [ "$STAGE" = "1" ]; then
    for path in \
        /lib/hw/gralloc.vita.so \
        /lib/hw/hwcomposer.vita.so \
        /lib/libEGL_vita.so \
        /lib/libGLESv2_vita.so \
        /lib/libGLESv1_CM_vita.so; do
        if debugfs_exists "$path"; then
            debugfs_fail "failed to remove $path"
        fi
    done
else
    debugfs_exists /lib/hw/gralloc.vita.so \
        || debugfs_fail "gralloc.vita.so not installed"
    debugfs_exists /lib/hw/hwcomposer.vita.so \
        || debugfs_fail "hwcomposer.vita.so not installed"
fi

if [ "$STAGE" = "3" ]; then
    for path in \
        /lib/libEGL_vita.so \
        /lib/libGLESv2_vita.so \
        /lib/libGLESv1_CM_vita.so \
        /lib/egl/libEGL_vita.so \
        /lib/egl/libGLESv2_vita.so \
        /lib/egl/libGLESv1_CM_vita.so; do
        debugfs_exists "$path" || debugfs_fail "$path not installed"
    done
fi

debugfs_exists /lib/egl/egl.cfg \
    || debugfs_fail "egl.cfg not installed"

echo "==> stage $STAGE installed"
if [ "$STAGE" = "3" ]; then
    echo "    reminder: build the initramfs with GLES_MODE=sgx"
fi
