// SPDX-License-Identifier: GPL-3.0-only
// 左コントローラーに付くパネル。DrawList を Android の Canvas で描き、GL テクスチャへ転送する。
#pragma once
#include <jni.h>
#include <GLES3/gl3.h>
#include <cstdint>
#include <string>
#include <vector>
#include "mathx.h"
#include "ui.h"

static constexpr float PANEL_W = 0.21f, PANEL_H = PANEL_W * PANEL_TEX_H / PANEL_TEX_W;   // 実寸 [m]

class Panel {
public:
    bool init(JNIEnv* env);
    void destroy();

    // 中身が前回と同じなら何もしない。変わっていれば間隔を空けて描き直す
    void update(const DrawList& d, int hover, double now);
    bool ready() const { return allocated_; }
    GLuint texture() const { return tex_; }

    // レイ (始点 o、向き d) とパネルの交点。当たれば距離 t とテクスチャ上の位置を返す
    static bool raycast(const Mat4& panel, const float o[3], const float d[3], float& t, float& px, float& py);

private:
    void render(const DrawList& d, int hover);
    void text(const std::string& s, float x, float y, uint32_t color, float size);
    void rect(float x, float y, float w, float h, uint32_t color);
    bool checkExc(const char* where);

    JNIEnv* env_ = nullptr;
    jobject bitmap_ = nullptr, canvas_ = nullptr, paint_ = nullptr;
    jmethodID drawColor_ = nullptr, drawText_ = nullptr, drawRect_ = nullptr;
    jmethodID setColor_ = nullptr, setTextSize_ = nullptr, copyPixels_ = nullptr;
    std::vector<uint8_t> px_;
    GLuint tex_ = 0;
    bool allocated_ = false;
    std::string lastKey_;
    int lastHover_ = BTN_NONE;
    double lastUpdate_ = -1;
};
