// SPDX-License-Identifier: GPL-3.0-only
#include "gauge.h"

#include <algorithm>

static constexpr float SIZE_DEG = 3;
static constexpr float DEPTH_SPEED = 1.0f;       // 遠近 [倍率の対数/秒]
static constexpr float LATERAL_SPEED = 0.8f;     // 上下左右 [ラジアン/秒]
static constexpr float SLOW = 0.2f;
static constexpr float MIN_DIST = 0.1f, MAX_DIST = 1e6f;      // 上限は数値の精度のため (1000km)

// 前方 f に対する右と上。首の傾きを含まない
static void levelBasis(const float f[3], float r[3], float u[3]) {
    float n = sqrtf(f[0] * f[0] + f[2] * f[2]);
    if (n < 1e-4f) { r[0] = 1; r[2] = 0; }       // 真上か真下
    else { r[0] = -f[2] / n; r[2] = f[0] / n; }
    r[1] = 0;
    u[0] = r[1] * f[2] - r[2] * f[1];
    u[1] = r[2] * f[0] - r[0] * f[2];
    u[2] = r[0] * f[1] - r[1] * f[0];
}

void Gauge::place(const Mat4& H, float scale) {
    for (int k = 0; k < 3; k++) pos_[k] = H.m[12 + k] - H.m[8 + k] * 2 * scale;
    placed_ = true;
}

float Gauge::distance(const Mat4& H) const {
    float d = 0;
    for (int k = 0; k < 3; k++) d += (pos_[k] - H.m[12 + k]) * (pos_[k] - H.m[12 + k]);
    return sqrtf(d);
}

float Gauge::perpDistance(const Mat4& H, const Mat4& S) const {
    float d = 0;
    for (int k = 0; k < 3; k++) d += (pos_[k] - H.m[12 + k]) * S.m[8 + k];
    return fabsf(d);
}

void Gauge::update(const Mat4& H, const InputState& in, float dt, float scale) {
    if (!placed_) place(H, scale);
    float d = distance(H);
    if (d < 1e-3f * scale) { place(H, scale); d = 2 * scale; }
    const float nd = std::clamp(d * expf(in.ry * DEPTH_SPEED * (in.rGrip > 0.5f ? SLOW : 1) * dt), MIN_DIST * scale, MAX_DIST);
    const float f[3] = {-H.m[8], -H.m[9], -H.m[10]};
    float r[3], u[3];
    levelBasis(f, r, u);
    const float step = nd * LATERAL_SPEED * (in.lGrip > 0.5f ? SLOW : 1) * dt;
    for (int k = 0; k < 3; k++)
        pos_[k] = H.m[12 + k] + (pos_[k] - H.m[12 + k]) * nd / d + (r[k] * in.lx + u[k] * in.ly) * step;
}

void Gauge::triangles(const Mat4& H, std::vector<float>& xyz) const {
    const float d = std::max(1e-9f, distance(H)), size = 2 * d * tanf(SIZE_DEG / 2 * DEG);
    float f[3], r[3], u[3];
    for (int k = 0; k < 3; k++) f[k] = (pos_[k] - H.m[12 + k]) / d;
    levelBasis(f, r, u);
    // 中央にすき間のある十字と、中心の点。全体の幅を 1 とした x, y, 幅, 高さ
    static const float BARS[5][4] = {{0.32f, 0, 0.36f, 0.05f}, {-0.32f, 0, 0.36f, 0.05f},
                                     {0, 0.32f, 0.05f, 0.36f}, {0, -0.32f, 0.05f, 0.36f}, {0, 0, 0.05f, 0.05f}};
    static const float CORNER[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    xyz.clear();
    for (const auto& b : BARS)
        for (const auto& c : CORNER) {
            const float x = (b[0] + c[0] * b[2] / 2) * size, y = (b[1] + c[1] * b[3] / 2) * size;
            for (int k = 0; k < 3; k++) xyz.push_back(pos_[k] + r[k] * x + u[k] * y);
        }
}
