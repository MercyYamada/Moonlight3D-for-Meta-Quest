// SPDX-License-Identifier: GPL-3.0-only
#include "wifi_lock.h"
#include "log.h"

static bool failed(JNIEnv* env, const char* what) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    LOGE("WifiLock: %s", what);
    return true;
}

void WifiLock::set(JNIEnv* env, jobject activity, bool on) {
    if (on == on_) return;
    on_ = on;
    env->PushLocalFrame(16);
    if (!on) {
        for (jobject& l : locks_) {
            if (!l) continue;
            env->CallVoidMethod(l, env->GetMethodID(env->GetObjectClass(l), "release", "()V"));
            failed(env, "release");
            env->DeleteGlobalRef(l);
            l = nullptr;
        }
        LOGI("WifiLock: 解除");
        env->PopLocalFrame(nullptr);
        return;
    }
    jclass actCls = env->GetObjectClass(activity);
    jobject ctx = env->CallObjectMethod(activity,
        env->GetMethodID(actCls, "getApplicationContext", "()Landroid/content/Context;"));
    jobject wm = env->CallObjectMethod(ctx,
        env->GetMethodID(env->FindClass("android/content/Context"), "getSystemService",
                         "(Ljava/lang/String;)Ljava/lang/Object;"), env->NewStringUTF("wifi"));
    if (!failed(env, "WifiManager") && wm) {
        jmethodID create = env->GetMethodID(env->FindClass("android/net/wifi/WifiManager"), "createWifiLock",
                                            "(ILjava/lang/String;)Landroid/net/wifi/WifiManager$WifiLock;");
        static const int MODES[2] = {4 /* FULL_LOW_LATENCY */, 3 /* FULL_HIGH_PERF */};   // 本家と同じく両方使う
        for (int i = 0; i < 2; i++) {
            jobject l = env->CallObjectMethod(wm, create, (jint)MODES[i], env->NewStringUTF("Moonlight3D"));
            if (failed(env, "createWifiLock") || !l) continue;
            env->CallVoidMethod(l, env->GetMethodID(env->GetObjectClass(l), "acquire", "()V"));
            if (failed(env, "acquire")) continue;
            locks_[i] = env->NewGlobalRef(l);
        }
    }
    LOGI("WifiLock: 低遅延=%s 高性能=%s", locks_[0] ? "取得" : "失敗", locks_[1] ? "取得" : "失敗");
    env->PopLocalFrame(nullptr);
}
