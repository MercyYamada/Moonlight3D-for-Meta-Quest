// SPDX-License-Identifier: GPL-3.0-only
// コントローラーの操作を PC のマウス操作に変えて送る。
#pragma once
#include <deque>
#include "screen.h"
#include "ui.h"          // InputState

// 指している位置の安定化。手の震えをならし、ボタンを押す瞬間のブレでカーソルが動くのを防ぐ。
//  - ふだん: ゆっくり動かすほど強くならす (速く動かすときは遅れない)
//  - A / B:  押す直前の位置に固定する。1.5 度を超えて動かしたら追いかけ始める (ドラッグ)。
//            離した後も 0.5 秒は固定したままなので、ダブルクリックが同じ点になる。
//            照準を振りながら押したときは固定しない
//  - トリガー: 引き始めから戻しきるまで、ずっと固定する
class PointerStabilizer {
public:
    struct In {
        double now = 0;
        bool hit = false;             // 画面を指しているか
        float u = 0, v = 0;           // 指している所
        float dir[3] = {0, 0, -1};    // レイの向き (長さ 1)
        bool button = false;          // A か B を押している
        bool trigger = false;         // トリガーを引き始めている
        bool enabled = true;          // false なら、トリガーでの固定だけ行う
    };
    bool update(const In& in, float& u, float& v);     // 有効な位置があれば true

private:
    struct Sample { double t; float u, v, speed; float dir[3]; };
    void lock(const In& in, double back);

    std::deque<Sample> history_;                       // 直近 0.2 秒
    bool wasHit_ = false, wasButton_ = false, wasTrigger_ = false;
    float fu_ = 0, fv_ = 0, speed_ = 0, prevDir_[3]{};
    double prevT_ = 0;
    bool locked_ = false;
    float lu_ = 0, lv_ = 0, ldir_[3]{};
    double heldAt_ = 0;                                // 最後にボタンを押していた時刻
    float offU_ = 0, offV_ = 0;                        // 固定を解いたときの飛びを滑らかに消すためのずれ
};

// 右トリガーの役目。ホイールは、引いている間カーソルを止めて、右スティックでスクロールする
enum TriggerMode { TRIG_WHEEL, TRIG_LEFT, TRIG_RIGHT, TRIG_NONE, TRIG_MODE_COUNT };

class PcInput {
public:
    struct Frame {
        bool connected = false;       // 接続中か。false の間は何も送らない
        bool blocked = false;         // パネルを指している、測定中など。押しているボタンは離す
        bool pointing = false;        // 画面を指しているか
        float u = 0, v = 0;           // 指している所 (画面の左上が 0, 右下が 1)
        const Screen* screen = nullptr;   // 立体視のとき、画面上の位置を映像の座標に直すため
        float dir[3] = {0, 0, -1};    // レイの向き
        int videoW = 0, videoH = 0;
        double now = 0;
        float dt = 0;
        int triggerMode = TRIG_WHEEL;
        bool stabilize = true;
    };
    void update(const InputState& in, const Frame& f);

    // 安定化した後の位置 (印の表示用)
    bool pointing() const { return pointing_; }
    float u() const { return u_; }
    float v() const { return v_; }

private:
    void button(bool& sent, bool want, int id);

    PointerStabilizer stab_;
    bool connected_ = false, left_ = false, right_ = false;
    bool trigHeld_ = false, trigArmed_ = false, trigClick_ = false;
    bool pointing_ = false;
    float u_ = 0, v_ = 0;
    int lastX_ = -1, lastY_ = -1;
    float scrollX_ = 0, scrollY_ = 0;
};
