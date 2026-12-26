// SPDX-License-Identifier: GPL-3.0-only
// 映像を出す画面の、位置・大きさ・曲面・立体視と、コントローラーでの操作。
// 合成レイヤー、シーンに開ける穴、従来方式の描画、レイの当たり判定は、すべてここの計算を使う。
//
// 座標: 画面は中心が原点、+X が右、+Y が上、+Z が見る人の側 (OpenXR と同じ右手系)。
//       画面上の位置 u, v は左上が 0,0、右下が 1,1。
// 「ワールド」は画面や床を置く空間、「トラッキング空間」は現実の部屋 (OpenXR の LOCAL)。
#pragma once
#include <vector>
#include "mathx.h"
#include "ui.h"          // InputState

enum StereoMode { STEREO_2D, STEREO_SBS, STEREO_TAB };
enum ConvClip { CLIP_CUT, CLIP_BLACK, CLIP_SHIFT };      // コンバージェンスのはみ出し: カット / 黒枠 / シフト

struct RectF { float x = 0, y = 0, w = 1, h = 1; };      // 左上原点

// 拡縮の中心: 見ている点 / スライドしているときだけ見ている点 (ふだんは画面の中心) / 画面の中心
enum ScaleCenter { SCALE_LOOK, SCALE_LOOK_IF_SLID, SCALE_CENTER, SCALE_CENTER_COUNT };

struct Rig;

static constexpr int ASPECT_COUNT = 7;                   // 0 = 映像のまま。名前は ui.cpp の ASPECT_NAMES
static constexpr float ASPECTS[ASPECT_COUNT] = {0, 16.0f / 9, 4.0f / 3, 9.0f / 16, 3.0f / 4, 1, 1.43f};

class Screen {
public:
    // ---- 状態 ----
    Mat4 home = translate(0, 0, -3);       // スライドしていないときの位置 (ワールド)
    float slideX = 0, slideY = 0;          // そこから画面に沿って動かした量 [m]
    float height = 1.7f;                   // 補正前の高さ [m]
    float videoAspect = 16.0f / 9;         // 映像の 幅 / 高さ
    int aspect = 0;                        // ASPECTS の番号
    int mode = STEREO_2D;
    bool swapEyes = false, full = false;
    float convergence = 0;                 // 片目画像の幅に対する割合。+ が奥
    int clip = CLIP_SHIFT;
    float curveDeg = 0;                    // 0 = 平面、+ = 凹面、- = 凸面 (±180)
    int scaleCenter = SCALE_LOOK;
    bool sphere = false;                   // false = 横だけ曲げる (円筒)、true = 縦横とも曲げる (球面)

    // トラッキング空間で見た画面。home がその空間での位置、大きさは自分の大きさで割ったものになる。
    // 描画、レイ、合成レイヤーにはこちらを使う
    Screen inTracking(const Rig& rig) const;

    // ---- 形 ----
    Mat4 world() const { return mul(home, translate(slideX, slideY, 0)); }
    float w() const;                       // 表示上の幅と高さ [m]。曲面では弧の長さ
    float h() const;
    bool curved() const { return fabsf(curveDeg) > 0.5f; }
    float radius() const;                  // 曲率半径 (正の値)。球面は長い方の辺が基準
    bool layerable() const { return !curved() || (curveDeg > 0 && !sphere); }   // 合成レイヤーで表せる形か
    void point(float u, float v, float p[3]) const;   // 画面上の点 (画面の座標系)
    Mat4 at(float u, float v) const;       // 同じ点を、その場所の面の向きも付けて返す

    // 目 e (0=左) に見せる範囲。dst = 画面上のどこに (シフト時は 0〜1 からはみ出す)、src = 映像全体のどこを
    void eyeRects(int e, RectF& dst, RectF& src) const;
    // 目 e に見せる面の格子。xyzuv (5 個ずつ) の三角形の並び。uv は画面上の位置 (0〜1、左上原点)
    void mesh(int e, std::vector<float>& xyzuv) const;

    // レイが画面のどこに当たるか。place = レイと同じ空間での画面の行列
    bool raycast(const Mat4& place, const float o[3], const float d[3], float& t, float& u, float& v) const;
    // 画面上の位置を、左目に見せている側の映像の座標 (0〜1) に直す
    void toVideo(float u, float v, float& vu, float& vv) const;
};

// 自分 (トラッキング空間の原点) がワールドのどこに、どの大きさでいるか
struct Rig {
    float pos[3] = {0, 0, 0};
    float yaw = 0;                          // 上から見て左回りが +
    float scale = 1;                        // 自分の大きさ。2 なら目の間隔も頭の動きも 2 倍 (世界が半分に見える)
    Mat4 toWorld() const;                   // 拡縮を含む
    Mat4 toTracking() const;                // その逆
    Mat4 headWorld(const Mat4& head) const; // 頭のワールドでの姿勢 (向きと位置だけ。拡縮を含まない)
    void moveHeadTo(const Mat4& head, const float p[3]);   // 頭がワールドの p に来るように動く
    void setScale(float s, const Mat4& head);              // 大きさを変える。頭の位置は変えない
    void turnAround(float x, float z, float angle);     // ワールドの縦軸 (x, z) のまわりに回る
};

static constexpr float SCALE_MIN = 1e-4f, SCALE_MAX = 1e4f;       // 自分の大きさの範囲

// 画面の操作 (左コントローラー) と自分の移動 (右コントローラー)。head はトラッキング空間での頭の姿勢。
// rightStickBusy: 右スティックをホイールに使っている間は true (移動しない)
void controlScreen(Screen& s, Rig& rig, const Mat4& head, const InputState& in, const InputState& prev, float dt,
                   bool rightStickBusy);

// 頭がワールドの水平方向 (x, z) を向くように、頭の真下を軸に回る
void faceTo(Rig& rig, const Mat4& head, float x, float z);
// 画面を center に置き、見える高さを height にして、viewer の方へ (水平に) 向ける
void placeFacing(Screen& s, const float center[3], float height, const float viewer[3]);
// 今の頭の向きのまま、画面が正面・同じ高さに来るように自分の位置を直す
void recenter(const Screen& s, Rig& rig, const Mat4& head);
// 画面と自分を最初の配置に戻す (画面は今の頭の正面、見かけで 3m)。自分の大きさは変えない
void resetPlacement(Screen& s, Rig& rig, const Mat4& head);
