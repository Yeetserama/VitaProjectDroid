# Copyright (C) 2026 The AndroidOnVita project
#
# Android 4.2.2 is API 17.  Only armeabi-v7a is supported on the Vita.

APP_PLATFORM := android-17
APP_ABI := armeabi-v7a
APP_STL := none
APP_OPTIM := release

APP_CFLAGS := -Wall -Wextra -Wno-unused-parameter
APP_CPPFLAGS := -std=gnu++98 -Wall -Wextra -Wno-unused-parameter
