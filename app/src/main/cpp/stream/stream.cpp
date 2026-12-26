// SPDX-License-Identifier: GPL-3.0-only
#include "stream/stream.h"
#include "log.h"
#include "stream/audio_player.h"
#include "stream/video_decoder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <thread>
#include "Limelight.h"

namespace {
VideoDecoder sDecoder;
AudioPlayer sAudio;
ANativeWindow* sWindow = nullptr;                 // start から stop までの間だけ使う
std::atomic<bool> sActive{false}, sTerminated{false}, sPoor{false};
std::atomic<int> sError{0}, sFailedStage{0};

// CPU の割り当て待ちを測る。これが大きければ端末側、小さいのにフレームの間隔が空くなら通信側の詰まり
std::thread sWatch;
std::atomic<bool> sWatchQuit{false};
std::atomic<float> sCpuDelay{0};
void watchLoop() {
    using Clock = std::chrono::steady_clock;
    while (!sWatchQuit) {
        const auto t = Clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const float late = std::chrono::duration<float, std::milli>(Clock::now() - t).count() - 5.0f;
        if (late > sCpuDelay) sCpuDelay = late;
    }
}

int drSetup(int format, int w, int h, int, void*, int) { return sDecoder.setup(format, w, h, sWindow) ? 0 : -1; }
void drCleanup() { sDecoder.cleanup(); }
int drSubmit(PDECODE_UNIT du) { return sDecoder.submit(du); }

// 音が出せなくても映像は見られるので、失敗しても接続は続ける
int arInit(int, const POPUS_MULTISTREAM_CONFIGURATION c, void*, int) {
    sAudio.init(c->sampleRate, c->samplesPerFrame);
    return 0;
}
void arCleanup() { sAudio.cleanup(); }
void arPlay(char* data, int length) { sAudio.submit(data, length); }

void clStageStarting(int s) { LOGI("接続: %s ...", LiGetStageName(s)); }
void clStageFailed(int s, int e) { LOGE("接続: %s 失敗 %d", LiGetStageName(s), e); sFailedStage = s; sError = e; }
void clStarted() { LOGI("接続: 完了"); }
void clTerminated(int e) { LOGW("接続: 切断された %d", e); sError = e; sTerminated = true; }
void clStatus(int s) { LOGI("接続: 回線 %s", s == CONN_STATUS_POOR ? "不安定" : "良好"); sPoor = s == CONN_STATUS_POOR; }
__attribute__((format(printf, 1, 2))) void clLog(const char* f, ...) {
    if (!LOG_PRIVATE) return;         // 外部ライブラリの細かいログは、開発版だけ
    va_list a; va_start(a, f);
    __android_log_vprint(ANDROID_LOG_DEBUG, LOG_TAG, f, a);
    va_end(a);
}

std::string errorText(int e) {
    switch (e) {
        case ML_ERROR_GRACEFUL_TERMINATION: return "PC 側で終了しました";
        case ML_ERROR_NO_VIDEO_TRAFFIC:     return "映像が届きません (PC のファイアウォールを確認)";
        case ML_ERROR_NO_VIDEO_FRAME:       return "映像を受け取れません (ビットレートを下げてみてください)";
        case ML_ERROR_UNEXPECTED_EARLY_TERMINATION: return "PC 側ですぐに終了しました";
        case ML_ERROR_PROTECTED_CONTENT:    return "保護された映像のため送れません";
        default: return "接続が切れました (" + std::to_string(e) + ")";
    }
}
}  // namespace

namespace stream {

bool start(const std::string& ip, const LaunchInfo& l, const StreamConfig& cfg, ANativeWindow* window,
           std::string& error) {
    if (sActive) { error = "前の接続が残っています"; return false; }
    sTerminated = false;
    sPoor = false;
    sError = 0;
    sFailedStage = 0;
    sWindow = window;

    SERVER_INFORMATION si;
    LiInitializeServerInformation(&si);
    si.address = ip.c_str();
    si.serverInfoAppVersion = l.appVersion.c_str();
    si.serverInfoGfeVersion = l.gfeVersion.empty() ? nullptr : l.gfeVersion.c_str();
    si.rtspSessionUrl = l.rtspUrl.empty() ? nullptr : l.rtspUrl.c_str();
    si.serverCodecModeSupport = l.codecModes;

    STREAM_CONFIGURATION sc;
    LiInitializeStreamConfiguration(&sc);
    sc.width = cfg.width;
    sc.height = cfg.height;
    sc.fps = cfg.fps;
    sc.bitrate = cfg.kbps;
    sc.packetSize = 1024;
    sc.streamingRemotely = STREAM_CFG_AUTO;
    sc.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
    sc.supportedVideoFormats = VIDEO_FORMAT_H264 | VIDEO_FORMAT_H265;
    sc.colorSpace = COLORSPACE_REC_709;
    sc.colorRange = COLOR_RANGE_LIMITED;
    sc.encryptionFlags = ENCFLG_AUDIO;
    memcpy(sc.remoteInputAesKey, l.key.data(), 16);
    memcpy(sc.remoteInputAesIv, l.iv.data(), 16);

    CONNECTION_LISTENER_CALLBACKS cl;
    LiInitializeConnectionCallbacks(&cl);
    cl.stageStarting = clStageStarting;
    cl.stageFailed = clStageFailed;
    cl.connectionStarted = clStarted;
    cl.connectionTerminated = clTerminated;
    cl.connectionStatusUpdate = clStatus;
    cl.logMessage = clLog;

    DECODER_RENDERER_CALLBACKS dr;
    LiInitializeVideoCallbacks(&dr);
    dr.setup = drSetup;
    dr.cleanup = drCleanup;
    dr.submitDecodeUnit = drSubmit;
    dr.capabilities = CAPABILITY_DIRECT_SUBMIT;

    AUDIO_RENDERER_CALLBACKS ar;
    LiInitializeAudioCallbacks(&ar);
    ar.init = arInit;
    ar.cleanup = arCleanup;
    ar.decodeAndPlaySample = arPlay;
    ar.capabilities = CAPABILITY_DIRECT_SUBMIT | CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION;

    const int r = LiStartConnection(&si, &sc, &cl, &dr, &ar, nullptr, 0, nullptr, 0);
    if (r != 0) {                                    // 失敗時の後片付けは common-c が済ませている
        const int s = sFailedStage;
        error = s > 0 ? std::string("接続に失敗: ") + LiGetStageName(s) + " (" + std::to_string(sError) + ")"
                      : "接続に失敗しました (" + std::to_string(r) + ")";
        sWindow = nullptr;
        return false;
    }
    sCpuDelay = 0;
    sWatchQuit = false;
    sWatch = std::thread(watchLoop);
    sActive = true;
    return true;
}

void stop() {
    if (!sActive) return;
    sWatchQuit = true;
    if (sWatch.joinable()) sWatch.join();
    LiStopConnection();
    sWindow = nullptr;
    sActive = false;
}

void interrupt() { LiInterruptConnection(); }
bool active() { return sActive; }
bool videoReady() { return sActive && sDecoder.rendered(); }

bool setOutput(ANativeWindow* window) {
    if (!sActive || !sDecoder.setOutput(window)) return false;
    LiRequestIdrFrame();          // 静止画だと次のフレームがしばらく来ないので、すぐに 1 枚もらう
    return true;
}

bool ended(std::string& reason) {
    if (!sActive) return false;
    if (sTerminated) { reason = errorText(sError); return true; }
    if (sDecoder.failed()) { reason = "映像のデコードに失敗しました (Logcat を確認)"; return true; }
    return false;
}

Stats stats() {
    Stats s;
    s.hevc = sDecoder.hevc();
    s.window = sDecoder.takeWindow();
    s.cpuDelayMs = sCpuDelay.exchange(0);
    s.decodeMs = sDecoder.decodeMs();
    uint32_t rtt = 0, var = 0;
    if (sActive && LiGetEstimatedRttInfo(&rtt, &var)) s.rttMs = (int)rtt;
    s.audioOk = sAudio.running();
    s.audioMs = sAudio.bufferedMs();
    s.audioGaps = sAudio.gaps();
    s.poor = sPoor;
    return s;
}

}  // namespace stream
