#!/usr/bin/env bash
# Build the Android 4.2.2 Vita HALs and the LinuxOnVita EGL/GLES2 libraries.
#
# Any Android NDK with API 17 support works.  The CI uses r12b; r10e and r8e
# also work when their host binaries run on the build machine.
# Set ANDROID_NDK to its path, or ANDROID_NDK_HOME / ANDROID_NDK_ROOT.
#
# Usage:
#   scripts/build-hals.sh
#   ANDROID_NDK=/opt/android-ndk-r12b scripts/build-hals.sh
#   JOBS=4 scripts/build-hals.sh
#
# Output (build/out/hals):
#   gralloc.vita.so
#   hwcomposer.vita.so
#   libEGL_vita.so
#   libGLESv2_vita.so
#   libGLESv1_CM_vita.so

set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BUILD_DIR=${BUILD_DIR:-"$ROOT/build"}
OUT=${HAL_OUT:-"$BUILD_DIR/out/hals"}
NDK=${ANDROID_NDK:-${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}}

die() {
    echo "build-hals: $*" >&2
    exit 1
}

if [ -z "$NDK" ]; then
    # Common install locations; the user can override with ANDROID_NDK.
    for candidate in \
        "$ROOT/build/android-ndk-r12b" \
        "$ROOT/build/android-ndk-r10e" \
        "$ROOT/build/android-ndk-r8e" \
        /opt/android-ndk-r12b \
        /opt/android-ndk-r10e \
        /opt/android-ndk-r8e \
        "$HOME/android-ndk-r12b" \
        "$HOME/android-ndk-r10e" \
        "$HOME/android-ndk-r8e"; do
        if [ -x "$candidate/ndk-build" ]; then
            NDK=$candidate
            break
        fi
    done
fi
[ -n "$NDK" ] || die "Android NDK not found; set ANDROID_NDK to an NDK with API 17 support"
[ -x "$NDK/ndk-build" ] || die "not an NDK directory (missing ndk-build): $NDK"

JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
OBJ_DIR="$BUILD_DIR/ndk-obj"
LIBS_DIR="$BUILD_DIR/ndk-libs"

echo "build-hals: Android 4.2.2 (API 17), armeabi-v7a"
echo "build-hals: NDK=$NDK"
echo "build-hals: OUT=$OUT"

rm -rf "$OBJ_DIR" "$LIBS_DIR" "$OUT"
mkdir -p "$OBJ_DIR" "$LIBS_DIR" "$OUT"

# -C keeps ndk-build inside hal/, so relative LOCAL_SRC_FILES and the
# Application.mk next to Android.mk are picked up normally.
"$NDK/ndk-build" \
    -C "$ROOT/hal" \
    -j"$JOBS" \
    NDK_PROJECT_PATH="$ROOT/hal" \
    APP_BUILD_SCRIPT="$ROOT/hal/Android.mk" \
    NDK_APPLICATION_MK="$ROOT/hal/Application.mk" \
    NDK_OUT="$OBJ_DIR" \
    NDK_LIBS_OUT="$LIBS_DIR" \
    V=1

for lib in gralloc.vita.so hwcomposer.vita.so \
           libEGL_vita.so libGLESv2_vita.so libGLESv1_CM_vita.so; do
    [ -f "$LIBS_DIR/armeabi-v7a/$lib" ] || die "ndk-build did not produce $lib"
    cp "$LIBS_DIR/armeabi-v7a/$lib" "$OUT/"
done

echo
echo "HALs ready in $OUT"
ls -l "$OUT"
