// SPDX-License-Identifier: GPL-3.0-only
#include "passthrough.h"
#include "log.h"

#define XR(call) xrCheck(instance_, (call), #call)

void Passthrough::init(const XrCore& xr) {
    instance_ = xr.instance;
    session_ = xr.session;
    if (!xr.extPassthrough || !xr.passthroughSystem) { LOGI("パススルー: この機種では使えません"); return; }
    auto get = [&](const char* name, auto& f) { return XR_SUCCEEDED(xrGetInstanceProcAddr(instance_, name, (PFN_xrVoidFunction*)&f)) && f; };
    supported_ = get("xrCreatePassthroughFB", create_) && get("xrDestroyPassthroughFB", destroy_) &&
                 get("xrPassthroughStartFB", start_) && get("xrPassthroughPauseFB", pause_) &&
                 get("xrCreatePassthroughLayerFB", createLayer_) && get("xrDestroyPassthroughLayerFB", destroyLayer_) &&
                 get("xrPassthroughLayerResumeFB", resumeLayer_) && get("xrPassthroughLayerPauseFB", pauseLayer_) &&
                 get("xrPassthroughLayerSetStyleFB", style_);
}

bool Passthrough::create() {
    XrPassthroughCreateInfoFB ci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
    if (!XR(create_(session_, &ci, &feature_))) { feature_ = XR_NULL_HANDLE; return false; }
    XrPassthroughLayerCreateInfoFB li{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    li.passthrough = feature_;
    li.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    if (!XR(createLayer_(session_, &li, &layer_))) { layer_ = XR_NULL_HANDLE; release(); return false; }
    return true;
}

void Passthrough::release() {
    if (layer_) destroyLayer_(layer_);
    if (feature_) destroy_(feature_);
    layer_ = XR_NULL_HANDLE;
    feature_ = XR_NULL_HANDLE;
    on_ = false;
}

void Passthrough::destroy() {
    release();
    *this = Passthrough{};
}

bool Passthrough::set(bool on) {
    if (!supported_) return false;
    if (on == on_) return true;
    if (!on) {                                    // 使わない間はカメラを止め、電池と処理を節約する
        XR(pauseLayer_(layer_));
        XR(pause_(feature_));
        on_ = false;
        return true;
    }
    if (!layer_ && !create()) return false;
    if (!XR(start_(feature_)) || !XR(resumeLayer_(layer_))) { release(); return false; }
    on_ = true;
    setLight(light_);
    return true;
}

void Passthrough::setLight(float k) {
    light_ = k;
    if (!on_) return;
    XrPassthroughStyleFB s{XR_TYPE_PASSTHROUGH_STYLE_FB};
    s.textureOpacityFactor = k;                   // 奥は真っ黒なので、薄くすると暗くなる
    XR(style_(layer_, &s));
}

void Passthrough::onEvent(const XrEventDataBuffer& ev) {
    if (ev.type != XR_TYPE_EVENT_DATA_PASSTHROUGH_STATE_CHANGED_FB) return;
    const auto flags = ((const XrEventDataPassthroughStateChangedFB*)&ev)->flags;
    LOGW("パススルーの状態が変わりました: 0x%llx", (unsigned long long)flags);
    if ((flags & XR_PASSTHROUGH_STATE_CHANGED_REINIT_REQUIRED_BIT_FB) && layer_) {
        const bool was = on_;
        release();
        if (was) set(true);
    } else if (flags & XR_PASSTHROUGH_STATE_CHANGED_NON_RECOVERABLE_ERROR_BIT_FB) {
        release();
    }
}

const XrCompositionLayerBaseHeader* Passthrough::layer() {
    comp_ = {XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    comp_.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    comp_.space = XR_NULL_HANDLE;                 // 仕様で空にする決まり
    comp_.layerHandle = layer_;
    return (const XrCompositionLayerBaseHeader*)&comp_;
}
