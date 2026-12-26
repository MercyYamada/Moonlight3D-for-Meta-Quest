// SPDX-License-Identifier: GPL-3.0-only
// 行列 (列優先)。座標系は OpenXR と同じ右手系で、-Z が前、+Y が上。
// XR の型が要る関数 (fromPose, projFov) は xr_core.h にある。
#pragma once
#include <cmath>

static constexpr float PI_F = 3.14159265358979f;
static constexpr float DEG = PI_F / 180.0f;

struct Mat4 { float m[16]; };

inline Mat4 identity() { Mat4 r{}; r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1; return r; }

inline Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; c++)
        for (int row = 0; row < 4; row++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

// 回転と移動だけの行列の逆行列
inline Mat4 invRigid(const Mat4& a) {
    Mat4 r = identity();
    r.m[0] = a.m[0]; r.m[1] = a.m[4]; r.m[2]  = a.m[8];
    r.m[4] = a.m[1]; r.m[5] = a.m[5]; r.m[6]  = a.m[9];
    r.m[8] = a.m[2]; r.m[9] = a.m[6]; r.m[10] = a.m[10];
    float tx = a.m[12], ty = a.m[13], tz = a.m[14];
    r.m[12] = -(r.m[0] * tx + r.m[4] * ty + r.m[8] * tz);
    r.m[13] = -(r.m[1] * tx + r.m[5] * ty + r.m[9] * tz);
    r.m[14] = -(r.m[2] * tx + r.m[6] * ty + r.m[10] * tz);
    return r;
}

inline Mat4 translate(float x, float y, float z) {
    Mat4 r = identity(); r.m[12] = x; r.m[13] = y; r.m[14] = z; return r;
}

inline Mat4 rotX(float a) {
    Mat4 r = identity();
    r.m[5] = cosf(a); r.m[6] = sinf(a); r.m[9] = -sinf(a); r.m[10] = cosf(a);
    return r;
}

// 拡縮を含んでもよい行列の、向きだけを長さ 1 にそろえたもの
inline Mat4 withoutScale(const Mat4& a) {
    Mat4 r = a;
    for (int c = 0; c < 3; c++) {
        const float n = sqrtf(a.m[c * 4] * a.m[c * 4] + a.m[c * 4 + 1] * a.m[c * 4 + 1] + a.m[c * 4 + 2] * a.m[c * 4 + 2]);
        for (int k = 0; k < 3; k++) r.m[c * 4 + k] /= n;
    }
    return r;
}

inline Mat4 scaling(float s) { Mat4 r = identity(); r.m[0] = r.m[5] = r.m[10] = s; return r; }

// 点 (w=1) / 向き (w=0) の変換
inline void xform(const Mat4& a, const float* in, float w, float* out) {
    for (int r = 0; r < 3; r++)
        out[r] = a.m[r] * in[0] + a.m[4 + r] * in[1] + a.m[8 + r] * in[2] + a.m[12 + r] * w;
}

// レイ (始点 o、長さ 1 の向き d) と、中心が原点で +Z が表の w x h の板 (行列 m) の交点。
// 当たれば距離 t と、板の上の位置 u, v (左上が 0,0、右下が 1,1) を返す
inline bool raycastQuad(const Mat4& m, float w, float h, float maxT, const float o[3], const float d[3],
                        float& t, float& u, float& v) {
    const Mat4 inv = invRigid(m);
    float lo[3], ld[3];
    xform(inv, o, 1, lo);
    xform(inv, d, 0, ld);
    if (ld[2] > -1e-6f) return false;               // 平行か、裏側から
    t = -lo[2] / ld[2];
    if (t <= 0 || t > maxT) return false;
    u = (lo[0] + ld[0] * t) / w + 0.5f;
    v = 0.5f - (lo[1] + ld[1] * t) / h;
    return u >= 0 && u <= 1 && v >= 0 && v <= 1;
}
