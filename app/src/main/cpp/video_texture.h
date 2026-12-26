// SPDX-License-Identifier: GPL-3.0-only
// 従来方式の映像。デコーダーの出力を SurfaceTexture で受け、シーンの中に自分で描く。
// 合成レイヤーで表せない凸面と球面に使う。GL コンテキストのある描画スレッドからだけ呼ぶ。
#pragma once
#include <jni.h>
#include <android/native_window.h>
#include <android/surface_texture.h>
#include <GLES3/gl3.h>

class VideoTexture {
public:
    ANativeWindow* prepare(JNIEnv* env, int w, int h);     // 解像度が同じなら使い回す
    void destroy();

    void update();                                         // 最新のフレームを取り込む
    GLuint texture() const { return tex_; }                // GL_TEXTURE_EXTERNAL_OES
    const float* matrix() const { return matrix_; }        // 左下原点の 0〜1 → テクスチャ座標 (4x4、列優先)

private:
    JNIEnv* env_ = nullptr;
    GLuint tex_ = 0;
    jobject object_ = nullptr;                             // SurfaceTexture のグローバル参照
    ASurfaceTexture* st_ = nullptr;
    ANativeWindow* window_ = nullptr;
    int w_ = 0, h_ = 0;
    float matrix_[16]{};
};
