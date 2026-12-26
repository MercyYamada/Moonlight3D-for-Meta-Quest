// SPDX-License-Identifier: GPL-3.0-only
// 距離測定の十字。見かけの大きさを常に一定 (3 度) にして、視差だけで距離を合わせる。
#pragma once
#include <vector>
#include "mathx.h"
#include "ui.h"          // InputState

class Gauge {
public:
    bool active = false;

    void place(const Mat4& headWorld, float scale);         // 顔の正面 2m に置く (scale = 自分の大きさ)
    // 左スティック: 上下左右、右スティック上下: 遠近。同じ手のグリップで低速
    void update(const Mat4& headWorld, const InputState& in, float dt, float scale);

    float distance(const Mat4& headWorld) const;            // 目からの直線距離
    // 画面 (ワールドの行列) に垂直な方向の距離
    float perpDistance(const Mat4& headWorld, const Mat4& screenWorld) const;
    // 十字の形 (三角形、ワールド座標)。首を傾けても水平のまま
    void triangles(const Mat4& headWorld, std::vector<float>& xyz) const;

private:
    float pos_[3] = {0, 0, 0};
    bool placed_ = false;
};
