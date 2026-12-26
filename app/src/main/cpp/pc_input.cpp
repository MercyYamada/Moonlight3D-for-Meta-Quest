// SPDX-License-Identifier: GPL-3.0-only
#include "pc_input.h"

#include <algorithm>
#include <cmath>
#include "Limelight.h"
#include "mathx.h"

static constexpr float  SCROLL_PER_SEC = 10;      // スティックを倒しきったときのクリック数
static constexpr float  UNLOCK_DEG = 1.5f;        // これより大きく動かしたら固定を解く
static constexpr float  AIMING_DEG_PER_SEC = 20;  // これより速く振っている最中の A / B では固定しない
static constexpr double HOLD_AFTER_RELEASE = 0.5; // Windows のダブルクリックの受付時間 (既定 0.5 秒) に合わせる
static constexpr double PRESS_LOOKBACK = 0.07;    // ボタンが反応するより前に、もう指の力でブレ始めている

static float angleDeg(const float a[3], const float b[3]) {
    // 小さい角度でも正確な求め方 (差の長さから)
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return 2 * asinf(std::min(1.0f, sqrtf(x * x + y * y + z * z) / 2)) / DEG;
}

// back 秒前の位置に固定する
void PointerStabilizer::lock(const In& in, double back) {
    const Sample* s = &history_.back();
    for (const auto& h : history_) if (h.t <= in.now - back) s = &h;
    locked_ = true;
    lu_ = s->u;
    lv_ = s->v;
    std::copy(s->dir, s->dir + 3, ldir_);
}

bool PointerStabilizer::update(const In& in, float& u, float& v) {
    const bool pressed = in.button && !wasButton_, pulled = in.trigger && !wasTrigger_;
    wasButton_ = in.button;
    wasTrigger_ = in.trigger;

    if (!in.hit) {
        wasHit_ = false;
        history_.clear();
        if (locked_ && in.trigger) { u = lu_; v = lv_; return true; }     // トリガーを戻すまでは動かさない
        locked_ = false;
        offU_ = offV_ = 0;
        return false;
    }

    // ---- 震えをならす ----
    const float dt = std::clamp((float)(in.now - prevT_), 0.001f, 0.1f);
    if (!wasHit_ || !in.enabled) {
        fu_ = in.u;
        fv_ = in.v;
        speed_ = wasHit_ ? speed_ : 0;
    }
    if (wasHit_) {
        const float raw = angleDeg(in.dir, prevDir_) / dt;
        speed_ += (raw - speed_) * (1 - expf(-dt / 0.03f));
        const float cutoff = 1.5f + 0.5f * speed_;                         // Hz。速く動かすほど追従を優先
        const float k = in.enabled ? 1 - expf(-2 * PI_F * cutoff * dt) : 1;
        fu_ += (in.u - fu_) * k;
        fv_ += (in.v - fv_) * k;
    }
    wasHit_ = true;
    prevT_ = in.now;
    std::copy(in.dir, in.dir + 3, prevDir_);
    const float decay = expf(-dt / 0.05f);
    offU_ *= decay;
    offV_ *= decay;

    Sample s{in.now, fu_ + offU_, fv_ + offV_, speed_, {in.dir[0], in.dir[1], in.dir[2]}};
    history_.push_back(s);
    while (history_.front().t < in.now - 0.2) history_.pop_front();

    // ---- 押す瞬間の固定 ----
    if (!locked_) {
        float speedBefore = speed_;
        for (const auto& h : history_) if (h.t <= in.now - PRESS_LOOKBACK) speedBefore = h.speed;
        const bool aiming = speedBefore > AIMING_DEG_PER_SEC;
        if (pulled) lock(in, aiming ? 0 : 0.03);
        else if (pressed && in.enabled && !aiming) lock(in, PRESS_LOOKBACK);
    }
    if (in.trigger || in.button) heldAt_ = in.now;
    if (locked_ && !in.trigger) {
        const bool moved = angleDeg(in.dir, ldir_) > UNLOCK_DEG;
        const bool expired = !in.button && (!in.enabled || in.now - heldAt_ > HOLD_AFTER_RELEASE);
        if (moved || expired) {
            locked_ = false;
            offU_ = lu_ - fu_;
            offV_ = lv_ - fv_;
        }
    }
    u = locked_ ? lu_ : fu_ + offU_;
    v = locked_ ? lv_ : fv_ + offV_;
    return true;
}

void PcInput::button(bool& sent, bool want, int id) {
    if (want == sent) return;
    LiSendMouseButtonEvent(want ? BUTTON_ACTION_PRESS : BUTTON_ACTION_RELEASE, id);
    sent = want;
}

void PcInput::update(const InputState& in, const Frame& f) {
    if (!f.connected) { *this = PcInput{}; return; }
    if (!connected_) { *this = PcInput{}; connected_ = true; }

    // 右グリップ中の A / B は別の操作に使う。止める条件に入ったときも、下で必ず「離す」が送られる
    const bool clickOk = !f.blocked && in.rGrip < 0.5f;

    // トリガー: 画面を指して引き始めたときだけ働く (パネルを押した続きでは働かない)
    const bool held = in.rTrig > (trigHeld_ ? 0.08f : 0.15f);
    if (held && !trigHeld_) trigArmed_ = clickOk && f.pointing && f.triggerMode != TRIG_NONE;
    if (!held || !clickOk) trigArmed_ = false;
    trigHeld_ = held;
    trigClick_ = trigArmed_ && in.rTrig > (trigClick_ ? 0.4f : 0.6f);

    PointerStabilizer::In si;
    si.now = f.now;
    si.hit = f.pointing && !f.blocked;
    si.u = f.u;
    si.v = f.v;
    std::copy(f.dir, f.dir + 3, si.dir);
    si.button = (in.a || in.b) && clickOk;
    si.trigger = trigArmed_;
    si.enabled = f.stabilize;
    pointing_ = stab_.update(si, u_, v_);

    // 位置を先に、ボタンを後に送る
    if (pointing_ && f.videoW > 0 && f.videoH > 0) {
        float vu = u_, vv = v_;
        if (f.screen) f.screen->toVideo(u_, v_, vu, vv);
        const int x = std::clamp((int)(vu * (float)f.videoW), 0, f.videoW - 1);
        const int y = std::clamp((int)(vv * (float)f.videoH), 0, f.videoH - 1);
        if (x != lastX_ || y != lastY_) {
            LiSendMousePositionEvent((short)x, (short)y, (short)f.videoW, (short)f.videoH);
            lastX_ = x;
            lastY_ = y;
        }
    }
    button(left_,  (in.a && clickOk) || (trigClick_ && f.triggerMode == TRIG_LEFT), BUTTON_LEFT);
    button(right_, (in.b && clickOk) || (trigClick_ && f.triggerMode == TRIG_RIGHT), BUTTON_RIGHT);

    // ホイール: 上下で縦、左右で横。斜めに倒したときは、大きく倒した方だけ
    if (trigArmed_ && f.triggerMode == TRIG_WHEEL) {
        const bool vertical = fabsf(in.ry) >= fabsf(in.rx);
        scrollY_ += (vertical ? in.ry : 0) * SCROLL_PER_SEC * f.dt;
        scrollX_ += (vertical ? 0 : in.rx) * SCROLL_PER_SEC * f.dt;
        const int ny = (int)scrollY_, nx = (int)scrollX_;
        if (ny) { LiSendScrollEvent((signed char)ny); scrollY_ -= (float)ny; }
        if (nx) { LiSendHScrollEvent((signed char)nx); scrollX_ -= (float)nx; }
    } else {
        scrollX_ = scrollY_ = 0;
    }
}
