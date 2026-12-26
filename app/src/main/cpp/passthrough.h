// SPDX-License-Identifier: GPL-3.0-only
// 現実の部屋を映すパススルー (XR_FB_passthrough)。一番奥に敷き、シーンのアルファが 0 の所から見せる。
// カメラの画像はアプリには渡らない (Quest のシステムが直接合成する)。
#pragma once
#include "xr_core.h"

class Passthrough {
public:
    void init(const XrCore& xr);                  // 対応を調べるだけで、まだ動かさない
    void destroy();
    bool supported() const { return supported_; }
    bool on() const { return on_; }
    bool set(bool on);                            // 失敗したら false (切のまま)
    void setLight(float k);                       // 部屋の明るさ 0〜1
    void onEvent(const XrEventDataBuffer& ev);
    // 毎フレーム、on() のときだけ一番奥に足す
    const XrCompositionLayerBaseHeader* layer();

private:
    bool create();
    void release();

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSession session_ = XR_NULL_HANDLE;
    XrPassthroughFB feature_ = XR_NULL_HANDLE;
    XrPassthroughLayerFB layer_ = XR_NULL_HANDLE;
    XrCompositionLayerPassthroughFB comp_{};
    bool supported_ = false, on_ = false;
    float light_ = 1;

    PFN_xrCreatePassthroughFB create_ = nullptr;
    PFN_xrDestroyPassthroughFB destroy_ = nullptr;
    PFN_xrPassthroughStartFB start_ = nullptr;
    PFN_xrPassthroughPauseFB pause_ = nullptr;
    PFN_xrCreatePassthroughLayerFB createLayer_ = nullptr;
    PFN_xrDestroyPassthroughLayerFB destroyLayer_ = nullptr;
    PFN_xrPassthroughLayerResumeFB resumeLayer_ = nullptr;
    PFN_xrPassthroughLayerPauseFB pauseLayer_ = nullptr;
    PFN_xrPassthroughLayerSetStyleFB style_ = nullptr;
};
