// SPDX-License-Identifier: GPL-3.0-only
#include "video_layer.h"
#include "log.h"

#include <android/native_window_jni.h>
#include <algorithm>

ANativeWindow* VideoLayer::prepare(const XrCore& xr, JNIEnv* env, int w, int h) {
    if (window_ && w == w_ && h == h_) return window_;
    destroy();
    env_ = env;
    if (!xr.extSurface) { LOGE("video: XR_KHR_android_surface_swapchain がありません"); return nullptr; }

    PFN_xrCreateSwapchainAndroidSurfaceKHR create = nullptr;
    xrGetInstanceProcAddr(xr.instance, "xrCreateSwapchainAndroidSurfaceKHR", (PFN_xrVoidFunction*)&create);
    if (!create) { LOGE("video: xrCreateSwapchainAndroidSurfaceKHR がありません"); return nullptr; }

    // format, sampleCount, faceCount, arraySize, mipCount は 0 にする決まり
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    ci.width = (uint32_t)w;
    ci.height = (uint32_t)h;
    jobject s = nullptr;
    if (!xrCheck(xr.instance, create(xr.session, &ci, &swapchain_, &s), "xrCreateSwapchainAndroidSurfaceKHR") || !s) {
        destroy();
        return nullptr;
    }
    surface_ = env->NewGlobalRef(s);
    if (env->GetObjectRefType(s) == JNILocalRefType) env->DeleteLocalRef(s);
    window_ = ANativeWindow_fromSurface(env, surface_);
    if (!window_) { LOGE("video: ANativeWindow_fromSurface 失敗"); destroy(); return nullptr; }
    w_ = w;
    h_ = h;
    LOGI("video: Surface %dx%d を作成", w, h);
    return window_;
}

void VideoLayer::destroy() {
    if (window_) ANativeWindow_release(window_);
    if (surface_) env_->DeleteGlobalRef(surface_);
    if (swapchain_) xrDestroySwapchain(swapchain_);
    window_ = nullptr;
    surface_ = nullptr;
    swapchain_ = XR_NULL_HANDLE;
    w_ = h_ = 0;
}

XrRect2Di VideoLayer::pixels(bool flip, const RectF& s) const {
    const float y = flip ? 1 - (s.y + s.h) : s.y;      // 上下反転を頼むと、切り出し範囲も反転した座標で数える
    XrRect2Di r;
    r.offset = {std::clamp((int32_t)lroundf(s.x * (float)w_), 0, w_ - 1),
                std::clamp((int32_t)lroundf(y * (float)h_), 0, h_ - 1)};
    r.extent = {std::clamp((int32_t)lroundf(s.w * (float)w_), 1, w_ - r.offset.x),
                std::clamp((int32_t)lroundf(s.h * (float)h_), 1, h_ - r.offset.y)};
    return r;
}

void VideoLayer::build(const XrCore& xr, const Screen& s, const Mat4& local,
                       const XrCompositionLayerBaseHeader* out[2]) {
    for (int e = 0; e < 2; e++) {
        RectF dst, src;
        s.eyeRects(e, dst, src);
        const XrEyeVisibility eye = e == 0 ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT;
        XrSwapchainSubImage img{};
        img.swapchain = swapchain_;
        img.imageRect = pixels(xr.extImageLayout, src);
        const float cu = dst.x + dst.w / 2, cv = dst.y + dst.h / 2;      // 見せる範囲の中心
        const float w = s.w() * dst.w, h = s.h() * dst.h;
        if (!s.curved()) {
            XrCompositionLayerQuad& q = quads_[e];
            q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
            q.next = xr.extImageLayout ? &flip_ : nullptr;
            q.space = xr.local;
            q.eyeVisibility = eye;
            q.subImage = img;
            q.pose = toPose(mul(local, s.at(cu, cv)));
            q.size = {w, h};
            out[e] = (const XrCompositionLayerBaseHeader*)&q;
        } else {
            // 円筒の位置は軸の中点。見せる範囲の中心から、その場所の手前 (+Z) へ半径だけ進んだ所
            XrCompositionLayerCylinderKHR& c = cylinders_[e];
            c = {XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
            c.next = xr.extImageLayout ? &flip_ : nullptr;
            c.space = xr.local;
            c.eyeVisibility = eye;
            c.subImage = img;
            c.pose = toPose(mul(mul(local, s.at(cu, cv)), translate(0, 0, s.radius())));
            c.radius = s.radius();
            c.centralAngle = s.curveDeg * DEG * dst.w;
            c.aspectRatio = w / h;
            out[e] = (const XrCompositionLayerBaseHeader*)&c;
        }
    }
}
