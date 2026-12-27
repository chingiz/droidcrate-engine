// Android's log, as far as SwiftShader uses it
#pragma once
#include <android/log.h>
#ifndef LOG_TAG
#define LOG_TAG "swiftshader"
#endif
#define ALOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__))
#define ALOGW(...) ((void)__android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__))
#define ALOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__))
#define ALOGV(...) ((void)0)
