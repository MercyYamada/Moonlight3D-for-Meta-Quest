// SPDX-License-Identifier: GPL-3.0-only
// H.264 / HEVC をハードウェアでデコードし、Surface へ直接出力する。
// 入力は moonlight-common-c の受信スレッド、出力は専用スレッドで扱う。
// (出力を次の入力のついでに引き取る作りだと、表示が 1 フレーム遅れる)
#pragma once
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include "Limelight.h"

// 前回読んでからの集計 (乱れの原因調べ用)
struct FrameWindow {
    int received = 0, shown = 0;
    int skipped = 0;              // まとめて届いたため、表示せずに飛ばした数
    int lost = 0;                 // 届かなかったフレーム
    float maxGapMs = 0;           // フレームが届く間隔の最大
};

class VideoDecoder {
public:
    bool setup(int videoFormat, int width, int height, ANativeWindow* window);
    int submit(PDECODE_UNIT du);                // DR_OK か DR_NEED_IDR
    void cleanup();
    // 動作中に出力先を替える。true の後は、前の window を使わなくなっている
    bool setOutput(ANativeWindow* window);

    bool hevc() const { return hevc_; }
    bool rendered() const { return framesShown_ > 0; }     // 今の出力先に 1 枚でも出したか
    bool failed() const { return failed_; }
    uint32_t framesShown() const { return framesShown_; }
    float decodeMs() const { return decodeMs_; }           // 入力から出力までの時間 (ならした値)

    FrameWindow takeWindow();

private:
    void outputLoop();

    AMediaCodec* codec_ = nullptr;
    std::thread output_;
    std::atomic<bool> quit_{false}, failed_{false}, hevc_{false};
    std::atomic<uint32_t> framesShown_{0};
    std::atomic<float> decodeMs_{0};
    std::mutex codecMutex_;                  // codec_ の作成・破棄と、出力先の切り替えを重ねない
    std::mutex windowMutex_;
    FrameWindow window_;
    uint64_t lastArrivalUs_ = 0;             // 以下 2 つは受信スレッドだけが使う
    int lastFrameNumber_ = 0;
};
