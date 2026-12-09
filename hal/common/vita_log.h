/*
 * Copyright (C) 2026 The AndroidOnVita project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef VITA_LOG_H_
#define VITA_LOG_H_

#ifndef LOG_TAG
#define LOG_TAG "vita"
#endif

#ifdef __ANDROID__
#include <android/log.h>
#define VITA_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define VITA_LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define VITA_LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define VITA_LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG, __VA_ARGS__)
#else
#include <stdio.h>
#define VITA_LOGE(...) do { fprintf(stderr, LOG_TAG ": "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define VITA_LOGW(...) do { fprintf(stderr, LOG_TAG ": "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define VITA_LOGI(...) do { fprintf(stdout, LOG_TAG ": "); fprintf(stdout, __VA_ARGS__); fputc('\n', stdout); } while (0)
#define VITA_LOGD(...) do { } while (0)
#endif

#endif /* VITA_LOG_H_ */
