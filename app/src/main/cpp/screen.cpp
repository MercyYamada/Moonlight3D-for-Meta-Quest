// SPDX-License-Identifier: GPL-3.0-only
#include "screen.h"

#include <algorithm>

// 速さは画面の高さに比例させる (高さ 1m のときの値)。画面と自分で同じ値を使い、速さの感じをそろえる
static constexpr float DEPTH_MOVE = 2.5f;             // 前後 [m/秒]
static constexpr float PARALLEL_MOVE = 1.6f;          // 画面と平行 [m/秒]
static constexpr float TURN_DEG_PER_SEC = 60;         // 自分の回転
// 画面が遠いときに遅く見えすぎないよう、画面の移動は距離に応じた速さを下回らないようにする
static constexpr float FAR_DEPTH = 0.7f, FAR_SLIDE = 0.21f;       // [距離に対する割合/秒]
static constexpr float SCALE_SPEED = 1.2f;            // 拡縮 [倍率の対数/秒]
static constexpr float CONV_SPEED = 0.04f, CONV_MAX = 0.25f;
// 上限は、数値の精度 (有効 7 桁) を保つためだけのもの。1000km 先まで行ける
static constexpr float MIN_DIST = 0.1f, MAX_DIST = 1e6f;
static constexpr float MIN_HEIGHT = 1e-4f, MAX_HEIGHT = 1e6f;

static Mat4 rotY(float a) {
    Mat4 r = identity();
    r.m[0] = cosf(a); r.m[2] = -sinf(a); r.m[8] = sinf(a); r.m[10] = cosf(a);
    return r;
}

// ---------------------------------------------------------------- 形
float Screen::w() const {
    if (aspect > 0) return height * ASPECTS[aspect];  // 形を直接指定しているので、Full の補正はしない
    const float base = height * videoAspect;
    return full && mode == STEREO_SBS ? base * 0.5f : base;
}

float Screen::h() const { return aspect == 0 && full && mode == STEREO_TAB ? height * 0.5f : height; }

float Screen::radius() const { return (sphere ? std::max(w(), h()) : w()) / (fabsf(curveDeg) * DEG); }

// 弧の長さを保って曲げる。凹面は端が見る人の側 (+Z) へ、凸面は奥へ行く
void Screen::point(float u, float v, float p[3]) const {
    const float x = (u - 0.5f) * w(), y = (0.5f - v) * h();
    if (!curved()) { p[0] = x; p[1] = y; p[2] = 0; return; }
    const float R = radius(), phi = x / R, sign = curveDeg > 0 ? 1.0f : -1.0f;
    const float cl = sphere ? cosf(y / R) : 1;
    p[0] = R * sinf(phi) * cl;
    p[1] = sphere ? R * sinf(y / R) : y;
    p[2] = sign * R * (1 - cosf(phi) * cl);
}

Mat4 Screen::at(float u, float v) const {
    float p[3];
    point(u, v, p);
    const Mat4 T = translate(p[0], p[1], p[2]);
    if (!curved()) return T;
    const float R = radius(), sign = curveDeg > 0 ? 1.0f : -1.0f;
    const Mat4 r = mul(T, rotY(-sign * (u - 0.5f) * w() / R));
    return sphere ? mul(r, rotX(sign * (0.5f - v) * h() / R)) : r;
}

void Screen::eyeRects(int e, RectF& dst, RectF& src) const {
    const int img = swapEyes ? 1 - e : e;             // この目に見せる画像 (0 = 左目用)
    // 画面上の u に、片目画像の u + o を出す
    const float o = (e == 0 ? 0.5f : -0.5f) * convergence;
    RectF s;
    dst = RectF{};
    if (clip == CLIP_SHIFT) {
        dst.x = -o;                                   // 画像ごとずらす。欠けない
    } else {
        float u0 = std::max(0.0f, -o), u1 = std::min(1.0f, 1 - o);
        if (clip == CLIP_CUT) {                       // 両目に共通する範囲だけ
            const float hc = fabsf(convergence) * 0.5f;
            u0 = std::max(u0, hc);
            u1 = std::min(u1, 1 - hc);
        }
        dst.x = u0;
        dst.w = u1 - u0;
        s.x = u0 + o;
        s.w = u1 - u0;
    }
    src = s;
    if (mode == STEREO_SBS) { src.x = ((float)img + s.x) * 0.5f; src.w = s.w * 0.5f; }        // 左半分 = 左目
    else if (mode == STEREO_TAB) { src.y = (float)img * 0.5f; src.h = 0.5f; }                  // 上半分 = 左目
}

void Screen::mesh(int e, std::vector<float>& out) const {
    RectF d, s;
    eyeRects(e, d, s);
    if (clip == CLIP_BLACK) d = RectF{};              // 枠全体を描く。映像のない所は黒くなる
    const float R = curved() ? radius() : 1;
    auto steps = [&](float length) { return std::max(1, (int)ceilf(length / R / (3 * DEG))); };   // 3 度ごとに分ける
    const int nx = curved() ? steps(w() * d.w) : 1, ny = curved() && sphere ? steps(h() * d.h) : 1;
    std::vector<float> g((size_t)(nx + 1) * (size_t)(ny + 1) * 5);
    for (int j = 0; j <= ny; j++)
        for (int i = 0; i <= nx; i++) {
            float* q = &g[(size_t)(j * (nx + 1) + i) * 5];
            q[3] = d.x + d.w * (float)i / (float)nx;
            q[4] = d.y + d.h * (float)j / (float)ny;
            point(q[3], q[4], q);
        }
    out.clear();
    out.reserve((size_t)nx * (size_t)ny * 30);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            const int a = j * (nx + 1) + i, c = a + nx + 1;
            for (int k : {a, c, a + 1, a + 1, c, c + 1})
                out.insert(out.end(), &g[(size_t)k * 5], &g[(size_t)k * 5] + 5);
        }
}

bool Screen::raycast(const Mat4& place, const float o[3], const float d[3], float& t, float& u, float& v) const {
    constexpr float FAR_T = 1e9f;
    if (!curved()) return raycastQuad(place, w(), h(), FAR_T, o, d, t, u, v);
    const Mat4 inv = invRigid(place);
    float p[3], q[3];
    xform(inv, o, 1, p);
    xform(inv, d, 0, q);
    // 円筒の軸 (球の中心) は、凹面なら見る人の側、凸面なら奥にある
    const bool concave = curveDeg > 0;
    const float R = radius(), z = p[2] - (concave ? R : -R);
    float a = q[0] * q[0] + q[2] * q[2], b = p[0] * q[0] + z * q[2], c = p[0] * p[0] + z * z - R * R;
    if (sphere) { a += q[1] * q[1]; b += p[1] * q[1]; c += p[1] * p[1]; }
    const float D = b * b - a * c;
    if (a < 1e-9f || D < 0) return false;
    // 凹面は内側から当たる遠い方、凸面は外側から当たる近い方の交点が、画面の表
    t = (-b + (concave ? sqrtf(D) : -sqrtf(D))) / a;
    if (t <= 0 || t > FAR_T) return false;
    const float hx = p[0] + q[0] * t, hy = p[1] + q[1] * t, hz = z + q[2] * t;
    u = atan2f(hx, concave ? -hz : hz) * R / w() + 0.5f;
    v = 0.5f - (sphere ? R * asinf(std::clamp(hy / R, -1.0f, 1.0f)) : hy) / h();
    return u >= 0 && u <= 1 && v >= 0 && v <= 1;
}

void Screen::toVideo(float u, float v, float& vu, float& vv) const {
    const float img = swapEyes ? 1 : 0;
    vu = mode == STEREO_SBS ? (u + img) * 0.5f : u;
    vv = mode == STEREO_TAB ? (v + img) * 0.5f : v;
}

// ---------------------------------------------------------------- 位置と操作
Mat4 Rig::toWorld() const { return mul(mul(translate(pos[0], pos[1], pos[2]), rotY(yaw)), scaling(scale)); }

Mat4 Rig::toTracking() const {
    return mul(scaling(1 / scale), invRigid(mul(translate(pos[0], pos[1], pos[2]), rotY(yaw))));
}

Mat4 Rig::headWorld(const Mat4& head) const { return withoutScale(mul(toWorld(), head)); }

void Rig::moveHeadTo(const Mat4& head, const float p[3]) {
    const Mat4 H = headWorld(head);
    for (int k = 0; k < 3; k++) pos[k] += p[k] - H.m[12 + k];
}

void Rig::setScale(float s, const Mat4& head) {
    const Mat4 H = headWorld(head);
    scale = std::clamp(s, SCALE_MIN, SCALE_MAX);
    moveHeadTo(head, &H.m[12]);
}

void Rig::turnAround(float x, float z, float a) {
    const float dx = pos[0] - x, dz = pos[2] - z;
    pos[0] = x + dx * cosf(a) + dz * sinf(a);
    pos[2] = z - dx * sinf(a) + dz * cosf(a);
    yaw = remainderf(yaw + a, 2 * PI_F);
}

Screen Screen::inTracking(const Rig& rig) const {
    Screen s = *this;
    s.home = withoutScale(mul(rig.toTracking(), world()));
    s.slideX = s.slideY = 0;
    s.height = height / rig.scale;
    return s;
}

// スティックを片方の軸に倒したつもりのとき、もう片方のわずかな傾きを無視する
static void dominantAxis(float& x, float& y) {
    if (fabsf(x) < fabsf(y) * 0.6f) x = 0;
    else if (fabsf(y) < fabsf(x) * 0.6f) y = 0;
}

// 顔の正面 (視野の中心) が画面のどこを指しているか
static bool lookPoint(const Screen& s, const Mat4& H, float& u, float& v) {
    const float o[3] = {H.m[12], H.m[13], H.m[14]}, d[3] = {-H.m[8], -H.m[9], -H.m[10]};
    float t;
    return s.raycast(s.world(), o, d, t, u, v);
}

// 顔の正面と、画面の中心を通る平面 (画面を延長した面) の交点。画面の座標系。背を向けていれば false
static bool lookPlane(const Screen& s, const Mat4& H, float& x, float& y) {
    const Mat4 inv = invRigid(s.world());
    const float o[3] = {H.m[12], H.m[13], H.m[14]}, d[3] = {-H.m[8], -H.m[9], -H.m[10]};
    float p[3], q[3];
    xform(inv, o, 1, p);
    xform(inv, d, 0, q);
    if (q[2] > -0.1f || p[2] <= 0) return false;
    x = p[0] - q[0] * p[2] / q[2];
    y = p[1] - q[1] * p[2] / q[2];
    return true;
}

static void scaleScreen(Screen& s, const Mat4& H, float factor) {
    const float f = std::clamp(s.height * factor, MIN_HEIGHT, MAX_HEIGHT) / s.height;
    const float eps = 1e-4f * s.height;
    const bool slid = fabsf(s.slideX) > eps || fabsf(s.slideY) > eps;
    float u, v, x, y;
    if (s.scaleCenter == SCALE_CENTER || (s.scaleCenter == SCALE_LOOK_IF_SLID && !slid)) {
        s.height *= f;
    } else if (lookPoint(s, H, u, v)) {              // 見ている点に映っている絵を動かさない
        float a[3], b[3];
        s.point(u, v, a);
        s.height *= f;
        s.point(u, v, b);
        s.slideX += a[0] - b[0];
        s.slideY += a[1] - b[1];
    } else if (lookPlane(s, H, x, y)) {              // 画面の外を見ているときは、延長した面の上で同じことをする
        s.height *= f;
        s.slideX += x * (1 - f);
        s.slideY += y * (1 - f);
    } else {
        s.height *= f;
    }
}

// 自分を、画面上の点の正面 (その場所の面に垂直な方向) へ動かす。面からの距離と、向きは変えない
static void moveInFrontOf(const Screen& s, Rig& rig, const Mat4& head, float u, float v) {
    const Mat4 H = rig.headWorld(head), P = mul(s.world(), s.at(u, v));
    float d = 0, p[3];
    for (int k = 0; k < 3; k++) d += (H.m[12 + k] - P.m[12 + k]) * P.m[8 + k];
    d = std::max(fabsf(d), MIN_DIST * rig.scale);
    for (int k = 0; k < 3; k++) p[k] = P.m[12 + k] + P.m[8 + k] * d;
    rig.moveHeadTo(head, p);
}

void controlScreen(Screen& s, Rig& rig, const Mat4& head, const InputState& in, const InputState& prev, float dt,
                   bool rightStickBusy) {
    const bool lTrig = in.lTrig > 0.5f, lGrip = in.lGrip > 0.5f, rGrip = in.rGrip > 0.5f;
    const bool a = in.a && !prev.a, b = in.b && !prev.b, x = in.x && !prev.x, y = in.y && !prev.y;
    const Mat4 H = rig.headWorld(head);
    float u, v;

    // ---- 左: 画面 ----
    float lx = in.lx, ly = in.ly;
    float to[3], dist = 0;                                          // 頭から画面の中心へ
    const Mat4 W0 = s.world();
    for (int k = 0; k < 3; k++) { to[k] = W0.m[12 + k] - H.m[12 + k]; dist += to[k] * to[k]; }
    dist = sqrtf(dist);
    const float size = std::max(s.height, 0.25f * rig.scale);
    if (rGrip) {                                                    // コンバージェンス
        s.convergence = std::clamp(s.convergence + lx * CONV_SPEED * dt, -CONV_MAX, CONV_MAX);
        if (x) s.convergence = 0;
        if (y) s.clip = (s.clip + 1) % 3;
    } else if (lGrip) {                                             // スライド
        const float step = std::max(size * PARALLEL_MOVE, dist * FAR_SLIDE) * dt;
        s.slideX += lx * step;
        s.slideY += ly * step;
        if (x && lookPoint(s, H, u, v)) {                           // 見ている点を、自分の真正面へ
            const float o[3] = {H.m[12], H.m[13], H.m[14]};
            float p[3], h[3];
            s.point(u, v, p);
            xform(invRigid(s.world()), o, 1, h);
            s.slideX += h[0] - p[0];
            s.slideY += h[1] - p[1];
        }
        float cx, cy;
        if (y && lookPlane(s, H, cx, cy)) {                         // 画面の中心を、視野の中心へ。ここを新しい基準にする
            s.home = mul(s.world(), translate(cx, cy, 0));
            s.slideX = s.slideY = 0;
        }
    } else {
        dominantAxis(lx, ly);
        if (lTrig) {                                                // 前後。見える向きを変えずに距離だけ変える
            if (ly != 0 && dist > 1e-4f) {
                const float to2 = dist + ly * std::max(size * DEPTH_MOVE, dist * FAR_DEPTH) * dt;
                const float k = std::clamp(to2, MIN_DIST * rig.scale, MAX_DIST) / dist;
                for (int i = 0; i < 3; i++) s.home.m[12 + i] = H.m[12 + i] + (s.home.m[12 + i] - H.m[12 + i]) * k;
                s.slideX *= k;
                s.slideY *= k;
            }
        } else if (lx != 0) {
            scaleScreen(s, H, expf(lx * SCALE_SPEED * dt));
        }
    }

    // ---- 右: 自分 ----
    if (rGrip) {
        if (a && lookPoint(s, H, u, v)) moveInFrontOf(s, rig, head, u, v);
        if (b) moveInFrontOf(s, rig, head, 0.5f, 0.5f);
    }
    if (rightStickBusy) return;
    float rx = in.rx, ry = in.ry;
    if (rGrip) {                                                    // 画面と平行に。頭の向きは関係ない
        const Mat4 W = s.world();
        for (int k = 0; k < 3; k++) rig.pos[k] += (W.m[k] * rx + W.m[4 + k] * ry) * size * PARALLEL_MOVE * dt;
    } else {
        dominantAxis(rx, ry);
        for (int k = 0; k < 3; k++) rig.pos[k] += -H.m[8 + k] * ry * size * DEPTH_MOVE * dt;      // 見ている方向へ
        if (rx != 0) rig.turnAround(H.m[12], H.m[14], -rx * TURN_DEG_PER_SEC * DEG * dt);
    }
}

void faceTo(Rig& rig, const Mat4& head, float tx, float tz) {
    const Mat4 H = rig.headWorld(head);
    const float fx = -H.m[8], fz = -H.m[10];
    // 上から見て左回りが + なので、向き (x, z) の角度は atan2(-x, -z)
    if (tx * tx + tz * tz > 1e-6f && fx * fx + fz * fz > 1e-6f)
        rig.turnAround(H.m[12], H.m[14], atan2f(-tx, -tz) - atan2f(-fx, -fz));
}

void recenter(const Screen& s, Rig& rig, const Mat4& head) {
    const Mat4 H = rig.headWorld(head), W = s.world();
    faceTo(rig, head, W.m[12] - H.m[12], W.m[14] - H.m[14]);
    rig.pos[1] += W.m[13] - H.m[13];
}

void resetPlacement(Screen& s, Rig& rig, const Mat4& head) {
    const float scale = rig.scale;
    rig = Rig{};
    rig.setScale(scale, head);
    s.height = Screen{}.height * scale;                 // 見た目の大きさと距離が、いつも同じになるように
    s.slideX = s.slideY = 0;
    const float yaw = atan2f(head.m[8], head.m[10]);
    s.home = mul(mul(translate(head.m[12], head.m[13], head.m[14]), rotY(yaw)), translate(0, 0, -3 * scale));
}

void placeFacing(Screen& s, const float center[3], float height, const float viewer[3]) {
    s.height *= height / s.h();
    s.slideX = s.slideY = 0;
    s.home = mul(translate(center[0], center[1], center[2]), rotY(atan2f(viewer[0] - center[0], viewer[2] - center[2])));
}
