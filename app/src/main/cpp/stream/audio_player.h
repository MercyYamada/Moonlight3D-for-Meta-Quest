// SPDX-License-Identifier: GPL-3.0-only
// Opus を MediaCodec でデコードし、AAudio で鳴らす。
// 受信スレッド (submit) → デコーダー → 出力スレッド → リングバッファ → AAudio のコールバック
#pragma once
#include <aaudio/AAudio.h>
#include <media/NdkMediaCodec.h>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

// 書く側 1 スレッド、読む側 1 スレッドのリングバッファ (ステレオ)。
// 溜まり具合を見て、遅れを一定に保つ
class AudioRing {
public:
    static constexpr uint32_t SIZE = 1u << 15;            // 約 0.68 秒
    static constexpr uint32_t TARGET = 48 * 30;           // 30ms 溜まってから鳴らし始める
    static constexpr uint32_t HIGH = 48 * 90;             // 90ms を超えて溜まったら TARGET まで詰める
    static constexpr uint32_t FADE = 48 * 5;              // 詰めるときのつなぎ目 5ms

    AudioRing() : buf_(SIZE * 2) {}
    void reset() { r_ = 0; w_ = 0; playing_ = false; gaps_ = 0; }
    void write(const int16_t* pcm, uint32_t frames);      // あふれた分は捨てる
    void read(float* out, uint32_t frames);               // 足りない分は無音
    uint32_t available() const { return w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire); }
    int gaps() const { return gaps_; }                    // 足りなくなって途切れた回数

private:
    std::vector<int16_t> buf_;
    std::atomic<uint32_t> r_{0}, w_{0};                   // 増え続ける位置。添字は SIZE で割った余り
    bool playing_ = false;                                // 読む側だけが使う
    std::atomic<int> gaps_{0};
};

class AudioPlayer {
public:
    // 失敗しても映像は続けられるので、呼ぶ側は接続をやめなくてよい
    bool init(int sampleRate, int samplesPerPacket);
    void submit(const char* data, int length);
    void cleanup();

    bool running() const { return running_; }
    int bufferedMs() const { return (int)(ring_.available() / 48); }
    int gaps() const { return ring_.gaps(); }

private:
    bool openOutput();
    void closeOutput();
    void outputLoop();
    static aaudio_data_callback_result_t onData(AAudioStream*, void* user, void* data, int32_t frames);
    static void onError(AAudioStream*, void* user, aaudio_result_t e);

    AMediaCodec* codec_ = nullptr;
    AAudioStream* out_ = nullptr;
    std::thread thread_;
    AudioRing ring_;
    std::atomic<bool> quit_{false}, running_{false}, reopen_{false};
    uint64_t pts_ = 0;                                    // 渡したサンプル数の累計
    int rate_ = 48000, perPacket_ = 240;
};
