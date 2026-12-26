// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <android/log.h>

#define LOG_TAG "Moonlight3D"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN,  LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// PC の名前や IP アドレスなど、個人の環境がわかる物。配布用 (リリース版) では出さない。
// 鍵、PIN、URL の ? より後ろは、開発版でもログに出さないこと
#ifdef NDEBUG
static constexpr bool LOG_PRIVATE = false;
#else
static constexpr bool LOG_PRIVATE = true;
#endif
#define LOGP(...) do { if (LOG_PRIVATE) LOGI(__VA_ARGS__); } while (0)
