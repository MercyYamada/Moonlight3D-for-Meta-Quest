// SPDX-License-Identifier: GPL-3.0-only
#include "stream/audio_player.h"
#include "log.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <media/NdkMediaFormat.h>
#include <sys/resource.h>
#include <unistd.h>

// ---------------------------------------------------------------- リングバッファ
void AudioRing::write(const int16_t* pcm, uint32_t frames) {
    const uint32_t w = w_.load(std::memory_order_relaxed);
    const uint32_t n = std::min(frames, SIZE - (w - r_.load(std::memory_order_acquire)));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t k = ((w + i) & (SIZE - 1)) * 2;
        buf_[k] = pcm[i * 2];
        buf_[k + 1] = pcm[i * 2 + 1];
    }
    w_.store(w + n, std::memory_order_release);
}

void AudioRing::read(float* out, uint32_t frames) {
    uint32_t r = r_.load(std::memory_order_relaxed);
    uint32_t avail = w_.load(std::memory_order_acquire) - r;
    if (!playing_ && avail >= std::max(TARGET, frames)) playing_ = true;
    if (!playing_) { memset(out, 0, frames * 2 * sizeof(float)); return; }

    auto at = [&](uint32_t pos, int ch) { return (float)buf_[(pos & (SIZE - 1)) * 2 + (uint32_t)ch] / 32768.0f; };
    uint32_t skip = 0;
    const uint32_t keep = std::max(TARGET, frames);
    if (avail > std::max(HIGH, frames * 3)) skip = avail - keep;      // 遅れが溜まった。新しい所まで飛ぶ

    const uint32_t n = std::min(frames, avail - skip);
    const uint32_t fade = skip ? std::min(FADE, n) : 0;
    for (uint32_t i = 0; i < n; i++)
        for (int c = 0; c < 2; c++) {
            float v = at(r + skip + i, c);
            if (i < fade) {                                           // 飛ぶ前の音から滑らかにつなぐ
                const float t = (float)i / (float)fade;
                v = at(r + i, c) * (1 - t) + v * t;
            }
            out[i * 2 + (uint32_t)c] = v;
        }
    if (n < frames) {
        memset(out + n * 2, 0, (frames - n) * 2 * sizeof(float));
        playing_ = false;                                             // また TARGET まで溜めてから
        gaps_++;
    }
    r_.store(r + skip + n, std::memory_order_release);
}

// ---------------------------------------------------------------- AAudio
aaudio_data_callback_result_t AudioPlayer::onData(AAudioStream*, void* user, void* data, int32_t frames) {
    ((AudioPlayer*)user)->ring_.read((float*)data, (uint32_t)frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

// イヤホンの抜き差しなどで出力先が変わったとき。ここでは閉じられないので、出力スレッドに任せる
void AudioPlayer::onError(AAudioStream*, void* user, aaudio_result_t e) {
    LOGW("audio: 出力が切れた %s", AAudio_convertResultToText(e));
    ((AudioPlayer*)user)->reopen_ = true;
}

bool AudioPlayer::openOutput() {
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, rate_);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, onData, this);
    AAudioStreamBuilder_setErrorCallback(b, onError, this);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &out_);
    AAudioStreamBuilder_delete(b);
    if (r == AAUDIO_OK) {
        const int32_t burst = AAudioStream_getFramesPerBurst(out_);
        AAudioStream_setBufferSizeInFrames(out_, burst * 2);
        r = AAudioStream_requestStart(out_);
        LOGI("audio: 出力開始 burst=%d %s", burst, AAudio_convertResultToText(r));
    }
    if (r != AAUDIO_OK) {
        LOGE("audio: 出力を開けません %s", AAudio_convertResultToText(r));
        closeOutput();
        return false;
    }
    return true;
}

void AudioPlayer::closeOutput() {
    if (out_) AAudioStream_close(out_);
    out_ = nullptr;
}

// ---------------------------------------------------------------- デコード
bool AudioPlayer::init(int sampleRate, int samplesPerPacket) {
    cleanup();
    quit_ = false;
    reopen_ = false;
    pts_ = 0;
    rate_ = sampleRate;
    perPacket_ = samplesPerPacket > 0 ? samplesPerPacket : 240;
    ring_.reset();

    codec_ = AMediaCodec_createDecoderByType("audio/opus");
    if (!codec_) { LOGE("audio: Opus デコーダーを作れません"); return false; }
    AMediaFormat* f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "audio/opus");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, sampleRate);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
    // csd-0: OpusHead (版 1、2ch、pre-skip 0、サンプルレート、ゲイン 0、mapping 0)
    unsigned char head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0};
    for (int i = 0; i < 4; i++) head[12 + i] = (unsigned char)(sampleRate >> (8 * i));
    int64_t zero = 0;                                      // csd-1: 遅延、csd-2: シーク時の先読み
    AMediaFormat_setBuffer(f, "csd-0", head, sizeof head);
    AMediaFormat_setBuffer(f, "csd-1", &zero, sizeof zero);
    AMediaFormat_setBuffer(f, "csd-2", &zero, sizeof zero);
    media_status_t st = AMediaCodec_configure(codec_, f, nullptr, nullptr, 0);
    AMediaFormat_delete(f);
    if (st == AMEDIA_OK) st = AMediaCodec_start(codec_);
    if (st != AMEDIA_OK || !openOutput()) {
        LOGE("audio: 開始に失敗 %d", (int)st);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        return false;
    }
    running_ = true;
    thread_ = std::thread([this] { outputLoop(); });
    return true;
}

void AudioPlayer::submit(const char* data, int length) {
    if (!running_ || length <= 0) return;                  // 長さ 0 は欠けたパケットの知らせ
    const uint64_t us = pts_ * 1000000u / (uint64_t)rate_;
    pts_ += (uint64_t)perPacket_;
    const ssize_t i = AMediaCodec_dequeueInputBuffer(codec_, 2000);
    if (i < 0) return;                                     // 詰まっていたら、この 1 個は捨てる
    size_t cap = 0;
    uint8_t* buf = AMediaCodec_getInputBuffer(codec_, (size_t)i, &cap);
    const size_t n = buf && (size_t)length <= cap ? (size_t)length : 0;
    if (n) memcpy(buf, data, n);
    AMediaCodec_queueInputBuffer(codec_, (size_t)i, 0, n, us, 0);
}

void AudioPlayer::outputLoop() {
    setpriority(PRIO_PROCESS, (id_t)gettid(), -16);        // Android の音声スレッドと同じ程度
    while (!quit_) {
        if (reopen_.exchange(false)) {
            closeOutput();
            if (!openOutput()) {                           // 切り替わりの途中かもしれないので、少し待ってやり直す
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                reopen_ = true;
            }
        }
        AMediaCodecBufferInfo info{};
        const ssize_t i = AMediaCodec_dequeueOutputBuffer(codec_, &info, 10000);
        if (i >= 0) {
            size_t cap = 0;
            const uint8_t* p = AMediaCodec_getOutputBuffer(codec_, (size_t)i, &cap);
            if (p && info.size > 0) ring_.write((const int16_t*)(p + info.offset), (uint32_t)info.size / 4);
            AMediaCodec_releaseOutputBuffer(codec_, (size_t)i, false);
        } else if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* f = AMediaCodec_getOutputFormat(codec_);
            LOGI("audio: 出力形式 %s", AMediaFormat_toString(f));
            AMediaFormat_delete(f);
        } else if (i != AMEDIACODEC_INFO_TRY_AGAIN_LATER && i != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            LOGE("audio: デコードに失敗 %zd", i);
            running_ = false;
            break;
        }
    }
}

void AudioPlayer::cleanup() {
    quit_ = true;
    running_ = false;
    if (thread_.joinable()) thread_.join();
    closeOutput();
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        LOGI("audio: 終了 (途切れ %d 回)", ring_.gaps());
    }
}
