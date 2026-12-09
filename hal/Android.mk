# Copyright (C) 2026 The AndroidOnVita project
#
# Vita HALs are built with the Android NDK (ndk-build).  The outputs are
# collected by scripts/build-hals.sh and installed into the Android 4.2.2
# system image by scripts/install-system-hals.sh.

LOCAL_PATH := $(call my-dir)

# Every HAL uses the vendored AOSP 4.2.2 headers and the LinuxOnVita DRM UAPI.
VITA_HAL_COMMON_INCLUDES := \
    $(LOCAL_PATH)/common \
    $(LOCAL_PATH)/include \
    $(LOCAL_PATH)/include/uapi \
    $(LOCAL_PATH)/../third_party/linuxonvita/include/uapi

include $(call all-subdir-makefiles)
