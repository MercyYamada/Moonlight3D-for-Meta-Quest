// SPDX-License-Identifier: GPL-3.0-only
// 接続中に Wi-Fi の省電力を止めて遅延を抑える (Android の WifiManager.WifiLock)。描画スレッドからだけ呼ぶ。
#pragma once
#include <jni.h>

class WifiLock {
public:
    void set(JNIEnv* env, jobject activity, bool on);     // 同じ状態なら何もしない
    bool held() const { return locks_[0] || locks_[1]; }

private:
    jobject locks_[2] = {};
    bool on_ = false;
};
