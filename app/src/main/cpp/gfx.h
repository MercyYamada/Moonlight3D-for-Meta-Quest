// SPDX-License-Identifier: GPL-3.0-only
// GLES3 の描画。GL コンテキストのあるスレッドからだけ呼ぶ。
#pragma once
#include <GLES3/gl3.h>
#include <vector>
#include "mathx.h"

struct RectF;

GLuint linkProgram(const char* vs, const char* fs);      // 失敗なら 0

class Gfx {
public:
    bool init();
    void destroy();

    // xyz を並べた頂点列を 1 色で描く
    void drawColored(const std::vector<float>& xyz, GLenum mode, const Mat4& mvp, float r, float g, float b, float a = 1.0f, int stride = 3);
    // 中心が原点、+Z 側が表の w x h の板にテクスチャを貼る (テクスチャの 1 行目が上端)
    void drawTexturedQuad(GLuint tex, float w, float h, const Mat4& mvp);
    // 画面の格子 (Screen::mesh) の形に「穴」(色 0、アルファ 0) を書く。奥に敷いた合成レイヤーがここから見える。
    // 深度も書くので、後から描く手前の物は映像の前に正しく重なる
    void drawHole(const std::vector<float>& mesh, const Mat4& mvp);
    // 画面の格子に映像を貼る。tex は GL_TEXTURE_EXTERNAL_OES、texMatrix は SurfaceTexture の行列。
    // 画面上の dst の範囲に、映像の src の範囲を出す。dst の外は黒
    void drawVideo(const std::vector<float>& mesh, const Mat4& mvp, GLuint tex, const float texMatrix[16],
                   const RectF& dst, const RectF& src);
    // 床の格子 (1m 間隔、10m 四方)。y = 0 の面に描くので、床の高さは mvp 側で入れる
    void drawFloorGrid(const Mat4& mvp);

private:
    GLuint progColor_ = 0, progTex_ = 0, progVideo_ = 0, vao_ = 0, vbo_ = 0;
    GLint uColMvp_ = -1, uColColor_ = -1, uTexMvp_ = -1, uTexSampler_ = -1;
    GLint uVidMvp_ = -1, uVidTex_ = -1, uVidMatrix_ = -1, uVidDst_ = -1, uVidSrc_ = -1;
    std::vector<float> grid_, axis_;
};
