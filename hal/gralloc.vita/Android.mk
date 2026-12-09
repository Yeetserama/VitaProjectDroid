# Copyright (C) 2026 The AndroidOnVita project

LOCAL_PATH := $(call my-dir)
include $(CLEAR_VARS)

LOCAL_MODULE := gralloc.vita
LOCAL_MODULE_FILENAME := gralloc.vita
LOCAL_SRC_FILES := gralloc_vita.cpp
LOCAL_C_INCLUDES := $(VITA_HAL_COMMON_INCLUDES)
LOCAL_CFLAGS := -Wall -Wextra -Wno-unused-parameter
LOCAL_CPPFLAGS := -fno-exceptions -fno-rtti
LOCAL_SHARED_LIBRARIES := log

include $(BUILD_SHARED_LIBRARY)
