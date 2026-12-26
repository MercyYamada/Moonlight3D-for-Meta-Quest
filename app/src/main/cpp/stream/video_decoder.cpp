// SPDX-License-Identifier: GPL-3.0-only
#include "stream/video_decoder.h"
#include "log.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <media/NdkMediaFormat.h>
#include <sys/resource.h>
#include <unistd.h>

static uint64_t nowUs() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

// 呼んだスレッドの優先度を、Android の表示用スレッドと同じ程度に上げる
static void raisePriority(const char* name) {
    if (setpriority(PRIO_PROCESS, (id_t)gettid(), -8) != 0) LOGW("優先度を上げられません (%s): %s", name, strerror(errno));
}

FrameWindow VideoDecoder::takeWindow() {
    std::lock_guard<std::mutex> l(windowMutex_);
    FrameWindow w = window_;
    window_ = FrameWindow{};
    return w;
}

bool VideoDecoder::setup(int videoFormat, int width, int height, ANativeWindow* window) {
    cleanup();
    quit_ = false;
    failed_ = false;
    framesShown_ = 0;
    decodeMs_ = 0;
    takeWindow();
    lastArrivalUs_ = 0;
    lastFrameNumber_ = 0;
    const char* mime = videoFormat & VIDEO_FORMAT_MASK_H264 ? "video/avc"
                     : videoFormat & VIDEO_FORMAT_MASK_H265 ? "video/hevc" : nullptr;
    if (!mime || !window) { LOGE("decoder: 形式 0x%x window %p", videoFormat, (void*)window); return false; }
    hevc_ = (videoFormat & VIDEO_FORMAT_MASK_H265) != 0;

    std::lock_guard<std::mutex> lock(codecMutex_);
    codec_ = AMediaCodec_createDecoderByType(mime);
    if (!codec_) { LOGE("decoder: %s を作れません", mime); return false; }
    AMediaFormat* f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, height);
    AMediaFormat_setInt32(f, "low-latency", 1);
    // 色の決まり (接続時に頼む内容と同じ): BT.709、リミテッドレンジ、SDR
    AMediaFormat_setInt32(f, "color-standard", 1);
    AMediaFormat_setInt32(f, "color-range", 2);
    AMediaFormat_setInt32(f, "color-transfer", 3);
    media_status_t st = AMediaCodec_configure(codec_, f, window, nullptr, 0);
    AMediaFormat_delete(f);
    if (st == AMEDIA_OK) st = AMediaCodec_start(codec_);
    if (st != AMEDIA_OK) {
        LOGE("decoder: 開始に失敗 %d", (int)st);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        return false;
    }
    output_ = std::thread([this] { outputLoop(); });
    LOGI("decoder: %s %dx%d 開始", mime, width, height);
    return true;
}

int VideoDecoder::submit(PDECODE_UNIT du) {
    const uint64_t now = nowUs();
    if (lastArrivalUs_ == 0) raisePriority("受信");
    {
        std::lock_guard<std::mutex> l(windowMutex_);
        window_.received++;
        if (lastArrivalUs_) window_.maxGapMs = std::max(window_.maxGapMs, (float)(now - lastArrivalUs_) / 1000.0f);
        if (lastFrameNumber_ && du->frameNumber > lastFrameNumber_ + 1) window_.lost += du->frameNumber - lastFrameNumber_ - 1;
    }
    lastArrivalUs_ = now;
    lastFrameNumber_ = du->frameNumber;

    if (!codec_ || failed_) return DR_OK;
    const ssize_t i = AMediaCodec_dequeueInputBuffer(codec_, 10000);      // 10ms
    if (i < 0) {
        LOGW("decoder: 入力が詰まったためフレーム %d を捨てます", du->frameNumber);
        return DR_NEED_IDR;
    }
    size_t cap = 0;
    uint8_t* buf = AMediaCodec_getInputBuffer(codec_, (size_t)i, &cap);
    if (!buf || (size_t)du->fullLength > cap) {
        LOGE("decoder: 入力バッファが小さい (%d > %zu)", du->fullLength, cap);
        AMediaCodec_queueInputBuffer(codec_, (size_t)i, 0, 0, 0, 0);
        return DR_NEED_IDR;
    }
    size_t n = 0;
    for (PLENTRY e = du->bufferList; e; e = e->next) {
        if (n + (size_t)e->length > cap) break;
        memcpy(buf + n, e->data, (size_t)e->length);
        n += (size_t)e->length;
    }
    // 時刻はデコード時間を測るために投入時刻を使う。すぐ表示するので、元の時刻は要らない
    const media_status_t st = AMediaCodec_queueInputBuffer(codec_, (size_t)i, 0, n, nowUs(), 0);
    if (st != AMEDIA_OK) { LOGE("decoder: queueInputBuffer %d", (int)st); failed_ = true; }
    return DR_OK;
}

void VideoDecoder::outputLoop() {
    raisePriority("出力");
    AMediaCodecBufferInfo info{};
    ssize_t held = -1;                    // デコード済みで、まだ表示していないバッファ
    while (!quit_) {
        // 1 枚取れたら、もう次ができていないかだけ確かめ、できていれば古い方は捨てる
        const ssize_t i = AMediaCodec_dequeueOutputBuffer(codec_, &info, held >= 0 ? 0 : 10000);
        if (i >= 0) {
            if (held >= 0) {
                AMediaCodec_releaseOutputBuffer(codec_, (size_t)held, false);
                std::lock_guard<std::mutex> l(windowMutex_);
                window_.skipped++;
            }
            held = i;
            const float ms = (float)(int64_t)(nowUs() - (uint64_t)info.presentationTimeUs) / 1000.0f;
            const float prev = decodeMs_;
            decodeMs_ = prev == 0 ? ms : prev * 0.95f + ms * 0.05f;
            continue;
        }
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat* f = AMediaCodec_getOutputFormat(codec_);
            LOGI("decoder: 出力形式 %s", AMediaFormat_toString(f));
            AMediaFormat_delete(f);
            continue;
        }
        if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (held >= 0) {
            const media_status_t st = AMediaCodec_releaseOutputBuffer(codec_, (size_t)held, true);
            held = -1;
            if (st == AMEDIA_OK) {
                framesShown_++;
                std::lock_guard<std::mutex> l(windowMutex_);
                window_.shown++;
            }
            else { LOGE("decoder: releaseOutputBuffer %d", (int)st); failed_ = true; break; }
        }
        if (i != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
            LOGE("decoder: dequeueOutputBuffer %zd", i);
            failed_ = true;
            break;
        }
    }
    if (held >= 0) AMediaCodec_releaseOutputBuffer(codec_, (size_t)held, false);
}

void VideoDecoder::cleanup() {
    quit_ = true;
    if (output_.joinable()) output_.join();
    std::lock_guard<std::mutex> lock(codecMutex_);
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
        LOGI("decoder: 終了");
    }
}

bool VideoDecoder::setOutput(ANativeWindow* window) {
    std::lock_guard<std::mutex> lock(codecMutex_);
    if (!codec_ || !window) return false;
    const media_status_t st = AMediaCodec_setOutputSurface(codec_, window);
    if (st != AMEDIA_OK) { LOGE("decoder: 出力先を替えられません %d", (int)st); return false; }
    framesShown_ = 0;
    return true;
}
