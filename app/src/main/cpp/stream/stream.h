// SPDX-License-Identifier: GPL-3.0-only
// moonlight-common-c とのつなぎ。common-c の作りに合わせて、同時に 1 本だけ。
#pragma once
#include <android/native_window.h>
#include <cstdint>
#include <string>
#include "net/launch.h"
#include "stream/video_decoder.h"

namespace stream {

struct Stats {
    bool hevc = false;
    FrameWindow window;           // 前回の stats() からの集計
    float cpuDelayMs = 0;         // 5ms おきに起きるはずのスレッドが、最大どれだけ遅れて起きたか
    float decodeMs = 0;
    int rttMs = -1;               // 不明なら -1
    bool audioOk = false;
    int audioMs = 0;              // 再生待ちの音声の量
    int audioGaps = 0;            // 接続してから音が途切れた回数
    bool poor = false;            // 回線が不安定
};

// start と stop は時間がかかるので別スレッドから呼ぶ。
// start が true を返したら、必ず stop を呼んでから次を始める
bool start(const std::string& ip, const LaunchInfo& launch, const StreamConfig& cfg, ANativeWindow* window,
           std::string& error);
void stop();
void interrupt();                 // 実行中の start を早く終わらせる。どのスレッドからでもよい

bool active();                    // start が成功していて、まだ stop していない
bool videoReady();                // 今の出力先に映像が 1 枚以上出ている
bool setOutput(ANativeWindow* window);   // 接続中に映像の出力先を替える
bool ended(std::string& reason);  // 相手から切られたか、デコーダーが止まった
Stats stats();                    // active のときだけ呼ぶ

}  // namespace stream
