# Copyright (C) 2026 The AndroidOnVita project
#
# Android vendor libraries for the LinuxOnVita SGX543MP4+ 3D stack.
#
# The GL/EGL implementation lives in third_party/linuxonvita/tools/vita-gles.
# Only the Android window-system glue (vita_egl_android.c) and the missing
# GLES1 fixed-point entry points (vita_gl1_android_shim.c) are kept here.
#
# -Bsymbolic is required: libGLESv1_CM_vita and libGLESv2_vita both export
# gl* names, and without it the fixed-function layer could bind its internal
# calls to the GLES2 implementation.

LOCAL_PATH := $(call my-dir)

VITA_GLES_SRC := $(LOCAL_PATH)/../../third_party/linuxonvita/tools/vita-gles

# ---------------------------------------------------------------------------
# libEGL_vita.so
# ---------------------------------------------------------------------------

include $(CLEAR_VARS)

LOCAL_MODULE := EGL_vita
LOCAL_MODULE_FILENAME := libEGL_vita
LOCAL_SRC_FILES := \
    $(VITA_GLES_SRC)/vita_egl.c \
    vita_egl_android.c
LOCAL_C_INCLUDES := $(VITA_HAL_COMMON_INCLUDES) $(LOCAL_PATH) \
    $(VITA_GLES_SRC)
LOCAL_CFLAGS := -std=gnu99 -Wall -Wextra -Wno-unused-parameter \
    -DVITA_GL_ANDROID -DVITA_GL_NO_X11_DLOPEN -fvisibility=hidden
LOCAL_ARM_NEON := true
LOCAL_SHARED_LIBRARIES := GLESv2_vita log
LOCAL_LDLIBS := -lm
LOCAL_LDFLAGS := -Wl,-Bsymbolic

include $(BUILD_SHARED_LIBRARY)

# ---------------------------------------------------------------------------
# libGLESv2_vita.so
# ---------------------------------------------------------------------------

include $(CLEAR_VARS)

LOCAL_MODULE := GLESv2_vita
LOCAL_MODULE_FILENAME := libGLESv2_vita
LOCAL_SRC_FILES := \
    $(VITA_GLES_SRC)/vita_gles2.c \
    $(VITA_GLES_SRC)/vita_glsl_usse.c
LOCAL_C_INCLUDES := $(VITA_HAL_COMMON_INCLUDES) $(LOCAL_PATH) \
    $(VITA_GLES_SRC)
LOCAL_CFLAGS := -std=gnu99 -Wall -Wextra -Wno-unused-parameter \
    -fvisibility=hidden
LOCAL_ARM_NEON := true
LOCAL_SHARED_LIBRARIES := log
LOCAL_LDLIBS := -lm
LOCAL_LDFLAGS := -Wl,-Bsymbolic

include $(BUILD_SHARED_LIBRARY)

# ---------------------------------------------------------------------------
# libGLESv1_CM_vita.so
# ---------------------------------------------------------------------------

include $(CLEAR_VARS)

LOCAL_MODULE := GLESv1_CM_vita
LOCAL_MODULE_FILENAME := libGLESv1_CM_vita
LOCAL_SRC_FILES := \
    $(VITA_GLES_SRC)/vita_gl1.c \
    vita_gl1_android_shim.c
LOCAL_C_INCLUDES := $(VITA_HAL_COMMON_INCLUDES) $(LOCAL_PATH) \
    $(VITA_GLES_SRC)
LOCAL_CFLAGS := -std=gnu99 -Wall -Wextra -Wno-unused-parameter \
    -fvisibility=hidden
LOCAL_ARM_NEON := true
LOCAL_SHARED_LIBRARIES := EGL_vita GLESv2_vita log
LOCAL_LDLIBS := -lm -ldl
LOCAL_LDFLAGS := -Wl,-Bsymbolic

include $(BUILD_SHARED_LIBRARY)

