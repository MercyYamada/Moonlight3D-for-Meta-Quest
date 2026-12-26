// SPDX-License-Identifier: GPL-3.0-only
// 映像用の合成レイヤー。デコーダーが直接書き込む Surface を作り、それを空間に置く。
// シーンの奥に敷き、シーン側に開けた穴 (アルファ 0) から見せる。描画スレッドからだけ呼ぶ。
#pragma once
#include <android/native_window.h>
#include "screen.h"
#include "xr_core.h"

class VideoLayer {
public:
    // 指定の解像度の Surface を用意する。解像度が同じなら使い回す。失敗したら nullptr。
    // デコーダーが使っている間は、違う解像度で呼ばないこと
    ANativeWindow* prepare(const XrCore& xr, JNIEnv* env, int w, int h);
    void destroy();

    // 左目用と右目用のレイヤーを組み立てて返す。local = トラッキング空間 (LOCAL) での画面の行列。
    // 返したポインターは、次に build を呼ぶまで有効
    void build(const XrCore& xr, const Screen& screen, const Mat4& local,
               const XrCompositionLayerBaseHeader* out[2]);

private:
    XrRect2Di pixels(bool flip, const RectF& r) const;

    JNIEnv* env_ = nullptr;
    XrSwapchain swapchain_ = XR_NULL_HANDLE;
    jobject surface_ = nullptr;   // グローバル参照。レイヤーを使う間は手放さない
    ANativeWindow* window_ = nullptr;
    int w_ = 0, h_ = 0;
    XrCompositionLayerQuad quads_[2]{};
    XrCompositionLayerCylinderKHR cylinders_[2]{};
    XrCompositionLayerImageLayoutFB flip_{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB, nullptr,
                                          XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB};
};
