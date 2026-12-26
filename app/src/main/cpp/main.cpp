// SPDX-License-Identifier: GPL-3.0-only
// Quest 用 Moonlight クライアント (OpenXR + OpenGL ES 3, NativeActivity)
// 段階8 まで: 接続、映像、音声、マウス操作、画面の操作、立体視、曲面、画質、距離測定、視野範囲、背景、自分の大きさ、
// パススルー、壁に貼る。

#include <android_native_app_glue.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include <sys/stat.h>

#include <openssl/crypto.h>

#include "background.h"
#include "fov_overlay.h"
#include "gauge.h"
#include "gfx.h"
#include "log.h"
#include "net/identity.h"
#include "net/session.h"
#include "panel.h"
#include "passthrough.h"
#include "pc_input.h"
#include "room.h"
#include "screen.h"
#include "settings.h"
#include "stream/stream.h"
#include "ui.h"
#include "video_layer.h"
#include "video_texture.h"
#include "wifi_lock.h"
#include "xr_core.h"

struct App {
    android_app* app = nullptr;
    JNIEnv* env = nullptr;
    bool resumed = false;

    XrCore xr;
    Gfx gfx;
    Panel panel;
    Settings settings;
    UiModel ui;
    DrawList draw;

    // この端末の鍵と証明書。別スレッドで用意し、できたら identity に入る
    std::future<std::shared_ptr<Identity>> identityJob;
    std::shared_ptr<Identity> identity;
    std::unique_ptr<Session> session;

    // 映像
    VideoLayer video;             // 合成レイヤー方式
    VideoTexture videoTex;        // 従来方式
    bool viewTexture = false;     // 従来方式を選んでいるか
    bool texturePath = false;     // デコーダーが今どちらへ出しているか (true = 従来方式)
    double pathRetryAt = 0;
    Gauge gauge;
    FovOverlay fov;
    float defaultHz = 0, requestedHz = 0;
    float wantScale = 1;          // 描画解像度の倍率。次のフレームの前に反映する
    Screen screen;                // 位置はワールド
    Rig rig;                      // 自分がワールドのどこにいるか
    Screen screenT;               // トラッキング空間で見た画面。毎フレーム計算する。描画とレイにはこちらを使う
    Mat4 head = translate(0, 0, 0);       // トラッキング空間での頭 (両目の中間)
    float floorY = -1.5f;         // 現実の床の高さ (トラッキング空間)
    float worldFloorY = -1.5f;    // 床の格子の高さ (ワールド)
    Background bg;
    bool bgPlaced = false;        // 背景に合わせて自分や画面を動かしたか

    Passthrough passthrough;
    Room room;
    // 壁に貼る。画面の位置は「平面から見た姿勢」で持ち、毎フレーム平面の位置から計算し直す
    struct Wall {
        bool on = false;
        std::string uuid;         // 貼っている平面。on でなくても空でなければ、前回の平面を探している
        Mat4 plane{}, rel{};      // 平面の姿勢 (トラッキング空間) と、そこから見た画面
        float height = 0;         // 復元するときの高さ (現実の長さ)
    } wall;
    bool restoreRoom = false;     // 最初のフレームで、前回のパススルーと壁を元に戻す
    bool picking = false, pickBlock = false;        // 貼る場所を選んでいる / 選び終えたボタンがまだ押されている
    const RoomPlane* pickPlane = nullptr;           // 指している平面 (このフレームだけ有効)
    Mat4 pickPose{};

    bool wasRunning = false;
    WifiLock wifi;
    double statsAt = 0;           // 直近の集計の時刻。0 = 接続していない
    bool inGlitch = false;
    double glitchAt = 0;
    int statsCount = 0;

    // 入力
    InputState in, prevIn;
    bool trigDown = false, clickReq = false;

    // パネルとレイ (LOCAL 空間)
    bool showPanel = true, panelVisible = false;
    Mat4 panelM{};
    bool rayValid = false, rayHit = false;
    float rayFrom[3]{}, rayTo[3]{};
    int hover = BTN_NONE;
    bool screenHit = false;       // 右手のレイが画面を指しているか (パネルが優先)
    float screenU = 0, screenV = 0, rayDir[3]{};
    PcInput pcInput;
    double lastFrameAt = 0;

    // fps の計測
    int frames = 0;
    double fpsFrom = 0;
};
static App g;

// プロセスが使い回されたかを見るための数。わざと初期化しない唯一の変数
static int sProcessLaunches = 0;

static double nowSec() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// ---------------------------------------------------------------- 映像の出力先
static bool wantTexturePath() { return g.viewTexture || !g.screen.layerable() || !g.xr.extSurface || (g.screen.curved() && !g.xr.extCylinder); }

static ANativeWindow* prepareVideo(int w, int h) {
    g.texturePath = wantTexturePath();
    return g.texturePath ? g.videoTex.prepare(g.env, w, h) : g.video.prepare(g.xr, g.env, w, h);
}

// 曲面や描画方式が変わったら、つないだままデコーダーの出力先を替える
static void updateVideoPath(double now) {
    const bool want = wantTexturePath();
    if (want == g.texturePath || !g.session || g.session->state() != Session::STREAMING || now < g.pathRetryAt) return;
    const StreamConfig& c = g.session->config();
    ANativeWindow* win = want ? g.videoTex.prepare(g.env, c.width, c.height) : g.video.prepare(g.xr, g.env, c.width, c.height);
    if (win && stream::setOutput(win)) {
        g.texturePath = want;
        LOGI("描画方式: %s", want ? "従来方式" : "合成レイヤー");
    } else {
        g.pathRetryAt = now + 1;
    }
}

// ---------------------------------------------------------------- 画質
static void loadQualityPick() {
    g.ui.pickW = g.settings.getInt("stream_w", 1920);
    g.ui.pickH = g.settings.getInt("stream_h", 1080);
    g.ui.pickFps = g.settings.getInt("stream_fps", 60);
    g.ui.pickMbps = g.settings.getInt("stream_kbps", 10000) / 1000;
}

static bool qualityChanged() {
    return g.ui.pickW != g.settings.getInt("stream_w", 1920) || g.ui.pickH != g.settings.getInt("stream_h", 1080) ||
           g.ui.pickFps != g.settings.getInt("stream_fps", 60) ||
           g.ui.pickMbps != g.settings.getInt("stream_kbps", 10000) / 1000;
}

static void applyQuality() {
    g.settings.setInt("stream_w", g.ui.pickW);
    g.settings.setInt("stream_h", g.ui.pickH);
    g.settings.setInt("stream_fps", g.ui.pickFps);
    g.settings.setInt("stream_kbps", g.ui.pickMbps * 1000);
    g.settings.save();
    if (g.session) g.session->reconnect();
}

// 画面の更新速度。自動のときは、72fps を超える映像を受けている間だけ、それに合わせて上げる
static void updateRefreshRate() {
    const auto& rates = g.xr.refreshRates;
    if (g.defaultHz <= 0) g.defaultHz = g.requestedHz = g.xr.refreshRate();
    if (rates.empty() || g.defaultHz <= 0) return;
    float want = g.defaultHz;
    if (g.ui.displayHz) want = (float)g.ui.displayHz;
    else if (g.session && g.session->state() == Session::STREAMING && g.session->config().fps > 72)
        want = std::max(want, (float)g.session->config().fps);
    float pick = rates.back();                                       // 足りる中で一番低いもの
    for (float r : rates) if (r > want - 1) { pick = r; break; }
    if (fabsf(pick - g.requestedHz) < 0.5f) return;
    if (g.xr.requestRefreshRate(pick)) {
        g.requestedHz = pick;
    } else {                                                         // 断られた速度は、もう選ばない
        g.xr.refreshRates.erase(std::find(rates.begin(), rates.end(), pick));
        if (g.ui.displayHz == (int)lroundf(pick)) { g.ui.displayHz = 0; g.settings.setInt("display_hz", 0); }
    }
}

static void nextDisplayHz() {
    int next = 0;                                                    // 自動 → 低い順 → 自動
    for (float r : g.xr.refreshRates) if ((int)lroundf(r) > g.ui.displayHz) { next = (int)lroundf(r); break; }
    g.ui.displayHz = next;
    g.settings.setInt("display_hz", next);
}

static void toggleFov() {
    if (g.fov.on) { g.fov.on = false; return; }
    std::vector<std::string> paths;
    if (g.app->activity->externalDataPath) paths.push_back(std::string(g.app->activity->externalDataPath) + "/fov_results.txt");
    paths.push_back("/sdcard/Download/fov_results.txt");
    g.fov.on = g.fov.load(paths);                                    // 測り直した直後でも反映されるよう、毎回読む
}

// ---------------------------------------------------------------- 背景と自分の大きさ
static std::string sizeKey() {                                       // 大きさは背景ごとに覚える (背景なしでは覚えない)
    std::string k = "self_scale." + g.bg.name();
    for (char& c : k) if (c == '=' || c == '\n') c = '_';
    return k;
}

static void setSelfScale(float s) {
    const float before = g.rig.scale;
    g.rig.setScale(s, g.head);
    if (g.wall.on) {                                                 // 壁の上での大きさと位置は変えない
        const float k = g.rig.scale / before;
        g.screen.height *= k;
        g.screen.slideX *= k;
        g.screen.slideY *= k;
    }
    if (g.bg.ready()) g.settings.setFloat(sizeKey(), g.rig.scale);
}

// 自分と画面を、背景の目印に合わせる。目の高さは、自分の大きさによらず現実の高さを使う
static void alignToBackground() {
    if (!g.bg.ready()) { resetPlacement(g.screen, g.rig, g.head); return; }
    const BgData& d = g.bg.data();
    const float eyeHeight = g.head.m[13] - g.floorY;
    const Mat4 before = g.rig.headWorld(g.head);
    float p[3] = {before.m[12], eyeHeight, before.m[14]};            // 目印がなければ、高さ 0 の床に立つ
    if (d.hasSpawn) {
        std::copy(d.spawn, d.spawn + 3, p);
        if (!d.spawnIsEye) p[1] += eyeHeight;
    }
    g.rig.moveHeadTo(g.head, p);
    if (g.wall.on) {
        if (d.hasScreen) faceTo(g.rig, g.head, d.screenCenter[0] - p[0], d.screenCenter[2] - p[2]);
    } else if (d.hasScreen) {
        faceTo(g.rig, g.head, d.screenCenter[0] - p[0], d.screenCenter[2] - p[2]);
        placeFacing(g.screen, d.screenCenter, d.screenHeight, p);
    } else {                                                         // 画面は、自分から見た位置を保つ
        const Mat4 after = g.rig.headWorld(g.head);
        g.screen.home = mul(after, mul(invRigid(before), g.screen.home));
    }
    g.bgPlaced = true;
}

static void refreshBackgrounds() {
    std::vector<std::string> dirs;
    if (g.app->activity->externalDataPath) {
        dirs.push_back(std::string(g.app->activity->externalDataPath) + "/Backgrounds");
        mkdir(dirs.back().c_str(), 0770);                            // すでにあれば何も起きない
    }
    dirs.push_back("/sdcard/MoonlightBackgrounds");
    g.bg.refresh(dirs);
    g.ui.bgNames.clear();
    for (const auto& e : g.bg.entries()) g.ui.bgNames.push_back(e.name);
    g.ui.bgPage = 0;
}

static void loadBackground(size_t i) {
    if (i >= g.bg.entries().size()) return;
    // 大きすぎるファイルでアプリごと落ちても、次の起動で同じ物を開かないよう、読めるまでは記録を消しておく
    g.settings.set("last_background", "");
    g.settings.save();
    g.bg.load(g.bg.entries()[i]);
}

// 背景がなくなったときに、自分と画面を最初の状態に戻す。背景の中にいたままだと、床の格子から遠く離れている
static void leaveBackground() {
    if (!g.bgPlaced) return;
    g.bgPlaced = false;
    setSelfScale(1);
    if (g.wall.on) g.rig = Rig{};
    else resetPlacement(g.screen, g.rig, g.head);
}

static void unloadBackground() {
    g.bg.unload();
    g.settings.set("last_background", "");
    leaveBackground();
}

static void updateBackground() {
    const bool done = g.bg.update();
    if (g.bg.name().empty()) leaveBackground();                      // 読み込みに失敗したとき
    if (!done) return;
    g.settings.set("last_background", g.bg.name());                  // 読めたものだけを、次の起動でも開く
    g.settings.save();
    const float s = g.settings.getFloat(sizeKey(), 1);
    setSelfScale(s > 0 ? s : 1);
    alignToBackground();
}

// ---------------------------------------------------------------- パススルーと壁
static void setPassthrough(bool on) {
    if (!g.passthrough.set(on)) LOGE("パススルーを切り替えられません");
    g.settings.setInt("passthrough", g.passthrough.on());
}

static Mat4 wallToWorld() { return withoutScale(mul(g.rig.toWorld(), mul(g.wall.plane, g.wall.rel))); }

static void saveWall() {
    if (!g.wall.on) return;                                          // まだ元に戻していないときは、前の記録を残す
    std::string v = fmt("%.4f", g.screen.height / g.rig.scale);
    Mat4 m = g.wall.rel;                                             // スライドした分も含める
    m = mul(m, translate(g.screen.slideX / g.rig.scale, g.screen.slideY / g.rig.scale, 0));
    for (float x : m.m) v += fmt(" %.6f", x);
    g.settings.set("wall_uuid", g.wall.uuid);
    g.settings.set("wall_place", v);
}

// plane に、トラッキング空間の姿勢 pose で貼る。height は現実の長さ
static void attachToWall(const RoomPlane& plane, const Mat4& pose, float height) {
    g.wall.on = true;
    g.wall.uuid = plane.uuid;
    g.wall.plane = plane.pose;
    g.wall.rel = mul(invRigid(plane.pose), pose);
    g.screen.height = height * g.rig.scale;
    g.screen.slideX = g.screen.slideY = 0;
    g.screen.home = wallToWorld();
    saveWall();
    g.settings.save();
}

static void detachWall() {                                           // 画面は今の場所に残る
    g.wall = {};
    g.settings.set("wall_uuid", "");
}

// 壁の幅と高さに収まる最大の倍率
static float fitRatio(const RoomPlane& p, const Mat4& pose) {
    float w, h;
    sizeOnPlane(p, pose, w, h);
    return std::min(w * g.rig.scale / g.screen.w(), h * g.rig.scale / g.screen.h());
}

static void fitToWall() {
    const RoomPlane* p = g.wall.on ? g.room.find(g.wall.uuid) : nullptr;
    if (!p) return;
    Mat4 pose = mul(g.wall.plane, g.wall.rel);
    const float k = fitRatio(*p, pose);
    const Mat4 c = mul(g.wall.plane, mul(invRigid(p->pose), p->center()));
    for (int i = 12; i < 15; i++) pose.m[i] = c.m[i];
    RoomPlane now = *p;
    now.pose = g.wall.plane;
    attachToWall(now, pose, g.screen.height * k / g.rig.scale);
}

static void loadWall() {                                             // 前回の場所。平面が見つかったら貼る
    g.wall.uuid = g.settings.get("wall_uuid");
    if (g.wall.uuid.empty()) return;
    const std::string v = g.settings.get("wall_place");
    const char* p = v.c_str();
    float f[17];
    for (float& x : f) {
        char* end = nullptr;
        x = strtof(p, &end);
        if (end == p || !std::isfinite(x)) { g.wall.uuid.clear(); return; }
        p = end;
    }
    if (!(f[0] > 0)) { g.wall.uuid.clear(); return; }
    g.wall.height = f[0];
    std::copy(f + 1, f + 17, g.wall.rel.m);
    if (Room::permitted(g.env, g.app->activity->clazz)) g.room.query();      // 起動時に許可を求める画面は出さない
}

static void startPicking() {
    g.picking = true;
    if (!g.passthrough.on()) setPassthrough(true);                   // 壁が見えないと選べない
    if (g.room.planes().empty()) g.room.request(g.env, g.app->activity->clazz);
}

// 毎フレーム、画面の操作の前に呼ぶ
static void updateWall(XrTime time, double now) {
    if (g.restoreRoom) {
        g.restoreRoom = false;
        if (g.settings.getInt("passthrough", 0)) setPassthrough(true);
        loadWall();
    }
    g.room.update(g.env, g.app->activity->clazz, now);
    if (g.picking) g.room.locate(g.xr.local, time);
    else if (!g.wall.uuid.empty()) g.room.locate(g.xr.local, time, g.wall.uuid);
    if (g.wall.uuid.empty()) return;
    const RoomPlane* p = g.room.find(g.wall.uuid);
    if (p && p->located) {
        if (!g.wall.on) {
            LOGI("前回の壁に貼ります");
            const Mat4 rel = g.wall.rel;
            attachToWall(*p, mul(p->pose, rel), g.wall.height);
        }
        g.wall.plane = p->pose;                                      // 見失っている間は、最後の位置のまま
    }
    if (g.wall.on) g.screen.home = wallToWorld();
}

static void controlOnWall(float dt, bool wheel) {
    InputState in = g.in;
    if (in.lTrig > 0.5f) in.ly = 0;                                  // 壁から離れる向きには動かさない
    const Mat4 home = g.screen.home;
    const Rig rig = g.rig;
    controlScreen(g.screen, g.rig, g.head, in, g.prevIn, dt, wheel);
    if (!std::equal(home.m, home.m + 16, g.screen.home.m))           // 左グリップ + Y で基準が動いた
        g.wall.rel = mul(invRigid(g.wall.plane), withoutScale(mul(rig.toTracking(), g.screen.home)));
    g.screen.home = wallToWorld();                                   // 自分が動いても、画面は現実の壁に残る
}

// 貼る場所を選んでいるとき、右手のレイの後で呼ぶ
static void updatePicking() {
    g.pickPlane = nullptr;
    if (g.pickBlock && !g.in.b && !g.trigDown) g.pickBlock = false;
    if (!g.picking) return;
    if (g.in.b && !g.prevIn.b) { g.picking = false; g.pickBlock = true; return; }
    if (!g.rayValid || g.rayHit) return;
    float t;
    g.pickPlane = g.room.raycast(g.rayFrom, g.rayDir, t);
    if (!g.pickPlane) return;
    float at[3];
    for (int k = 0; k < 3; k++) { at[k] = g.rayFrom[k] + g.rayDir[k] * t; g.rayTo[k] = at[k]; }
    g.pickPose = poseOnPlane(*g.pickPlane, at, g.head);
    if (!g.clickReq) return;
    const float k = std::min(1.0f, fitRatio(*g.pickPlane, g.pickPose));      // 壁より大きいときだけ縮める
    attachToWall(*g.pickPlane, g.pickPose, g.screen.height * k / g.rig.scale);
    g.picking = false;
    g.pickBlock = true;
    g.pickPlane = nullptr;
}

// ---------------------------------------------------------------- 操作
static void onButton(int id) {
    if (id >= BTN_TAB0 && id < BTN_TAB0 + TAB_COUNT) {
        g.ui.tab = id - BTN_TAB0;
        g.ui.about = false;
        g.settings.setInt("ui_tab", g.ui.tab);
    } else if (id == BTN_WIFI_LOCK) {
        g.ui.wifiLock = !g.ui.wifiLock;
        g.settings.setInt("wifi_low_latency", g.ui.wifiLock);
    } else if (id == BTN_TRIGGER_MODE) {
        g.ui.triggerMode = (g.ui.triggerMode + 1) % TRIG_MODE_COUNT;
        g.settings.setInt("trigger_action", g.ui.triggerMode);
    } else if (id == BTN_STABILIZE) {
        g.ui.stabilize = !g.ui.stabilize;
        g.settings.setInt("pointer_stabilize", g.ui.stabilize);
    } else if (id >= BTN_MODE0 && id < BTN_MODE0 + 3) {
        g.screen.mode = id - BTN_MODE0;
    } else if (id >= BTN_CLIP0 && id < BTN_CLIP0 + 3) {
        g.screen.clip = id - BTN_CLIP0;
    } else if (id == BTN_SWAP) {
        g.screen.swapEyes = !g.screen.swapEyes;
    } else if (id == BTN_FULL) {
        g.screen.full = !g.screen.full;
    } else if (id == BTN_CONV_DOWN || id == BTN_CONV_UP) {
        g.screen.convergence = std::clamp(g.screen.convergence + (id == BTN_CONV_UP ? 0.005f : -0.005f), -0.25f, 0.25f);
    } else if (id == BTN_CONV_ZERO) {
        g.screen.convergence = 0;
    } else if (id == BTN_CURVE_DOWN || id == BTN_CURVE_UP) {
        g.screen.curveDeg = std::clamp(g.screen.curveDeg + (id == BTN_CURVE_UP ? 5.0f : -5.0f), -180.0f, 180.0f);
    } else if (id == BTN_CURVE_CYLINDER || id == BTN_CURVE_SPHERE) {
        g.screen.sphere = id == BTN_CURVE_SPHERE;
    } else if (id >= BTN_ASPECT0 && id < BTN_ASPECT0 + ASPECT_COUNT) {
        g.screen.aspect = id - BTN_ASPECT0;
    } else if (id == BTN_VIEW_LAYER || id == BTN_VIEW_TEXTURE) {
        g.viewTexture = id == BTN_VIEW_TEXTURE;
    } else if (id == BTN_MEASURE) {
        g.gauge.active = !g.gauge.active;
    } else if (id == BTN_GAUGE_RESET) {
        g.gauge.place(g.rig.headWorld(g.head), g.rig.scale);
    } else if (id == BTN_FOV) {
        toggleFov();
    } else if (id == BTN_ABOUT) {
        g.ui.about = !g.ui.about;
        g.settings.save();
        if (g.session) g.session->reconnect();
    } else if (id >= BTN_RES0 && id < BTN_RES0 + RES_COUNT) {
        g.ui.pickW = RESOLUTIONS[id - BTN_RES0][0];
        g.ui.pickH = RESOLUTIONS[id - BTN_RES0][1];
    } else if (id >= BTN_FPS0 && id < BTN_FPS0 + FPS_COUNT) {
        g.ui.pickFps = FPS_LIST[id - BTN_FPS0];
    } else if (id >= BTN_RATE0 && id < BTN_RATE0 + RATE_COUNT) {
        g.ui.pickMbps = RATE_LIST[id - BTN_RATE0];
    } else if (id == BTN_APPLY) {
        if (qualityChanged()) applyQuality();
    } else if (id == BTN_SCALE_DOWN || id == BTN_SCALE_UP) {
        g.wantScale = std::clamp(roundf(g.ui.renderScale * 10 + (id == BTN_SCALE_UP ? 1 : -1)) / 10, 0.5f, 3.0f);
    } else if (id == BTN_HZ) {
        nextDisplayHz();
    } else if (id == BTN_CURVE_FLAT) {
        g.screen.curveDeg = 0;
    } else if (id == BTN_RECENTER) {
        recenter(g.screen, g.rig, g.head);
    } else if (id == BTN_RESET_PLACE) {
        detachWall();
        if (g.bg.ready() && g.bg.data().hasSpawn) alignToBackground();
        else resetPlacement(g.screen, g.rig, g.head);
    } else if (id >= BTN_BG0 && id < BTN_BG0 + BG_ROWS) {
        loadBackground((size_t)(g.ui.bgPage * BG_ROWS + id - BTN_BG0));
    } else if (id == BTN_BG_PREV || id == BTN_BG_NEXT) {
        const int pages = std::max(1, ((int)g.ui.bgNames.size() + BG_ROWS - 1) / BG_ROWS);
        g.ui.bgPage = (g.ui.bgPage + (id == BTN_BG_NEXT ? 1 : pages - 1)) % pages;
    } else if (id == BTN_BG_NONE) {
        unloadBackground();
    } else if (id == BTN_BG_ALIGN) {
        if (g.bg.ready()) { detachWall(); alignToBackground(); }
    } else if (id == BTN_PASSTHROUGH) {
        setPassthrough(!g.passthrough.on());
    } else if (id == BTN_LIGHT_DOWN || id == BTN_LIGHT_UP) {
        g.ui.roomLight = std::clamp(g.ui.roomLight + (id == BTN_LIGHT_UP ? 10 : -10), 10, 100);
        g.passthrough.setLight((float)g.ui.roomLight / 100);
        g.settings.setInt("room_light", g.ui.roomLight);
    } else if (id == BTN_WALL_PICK) {
        if (g.picking) g.picking = false; else startPicking();
    } else if (id == BTN_WALL_FIT) {
        fitToWall();
    } else if (id == BTN_WALL_OFF) {
        detachWall();
    } else if (id == BTN_ROOM_READ) {
        g.room.request(g.env, g.app->activity->clazz);
    } else if (id == BTN_ROOM_SETUP) {
        g.room.openSetup();
    } else if (id == BTN_BG_REFRESH) {
        refreshBackgrounds();
    } else if (id >= BTN_SIZE0 && id < BTN_SIZE0 + SIZE_COUNT) {
        setSelfScale(SIZE_PRESETS[id - BTN_SIZE0]);
    } else if (id == BTN_SIZE_DOWN || id == BTN_SIZE_UP) {
        setSelfScale(g.rig.scale * (id == BTN_SIZE_UP ? 1.1f : 1 / 1.1f));
    } else if (id >= BTN_SCALE_CENTER0 && id < BTN_SCALE_CENTER0 + SCALE_CENTER_COUNT) {
        g.screen.scaleCenter = id - BTN_SCALE_CENTER0;
        g.settings.setInt("scale_center", g.screen.scaleCenter);
    } else if (!g.session) {
        // 鍵の準備がまだ
    } else if (id == BTN_SEARCH) {
        g.session->search();
    } else if (id == BTN_CANCEL) {
        g.session->cancel();
    } else if (id >= BTN_SERVER0 && id < BTN_SERVER0 + MAX_SERVER_ROWS) {
        g.session->select((size_t)(id - BTN_SERVER0));
    }
}

static void updateStreamInfo(double now) {
    if (!g.session || g.session->state() != Session::STREAMING) { g.statsAt = 0; return; }
    UiModel& u = g.ui;
    if (g.statsAt == 0) {                    // つながった直後
        stream::stats();
        g.statsAt = now;
        g.statsCount = 0;
        g.inGlitch = false;
        g.glitchAt = 0;
        u.glitches = 0;
        u.glitchEvery = 0;
        u.videoFps = u.maxGapMs = u.cpuDelayMs = 0;
        u.lost = u.skipped = 0;
        u.audioOk = true;
        u.audioMs = u.audioGaps = 0;
        return;
    }
    if (now - g.statsAt < 1.0) return;
    const stream::Stats s = stream::stats();
    const FrameWindow& w = s.window;
    u.videoFps = (float)(w.shown / (now - g.statsAt));
    g.statsAt = now;
    u.hevc = s.hevc;
    u.decodeMs = s.decodeMs;
    u.rttMs = s.rttMs;
    u.poor = s.poor;
    u.audioOk = s.audioOk;
    u.audioMs = s.audioMs;
    u.audioGaps = s.audioGaps;
    u.maxGapMs = w.maxGapMs;
    u.cpuDelayMs = s.cpuDelayMs;
    u.lost = w.lost;
    u.skipped = w.skipped;

    // 静止画では間隔が空くのが普通なので、間隔だけでは乱れと見なさない。つながった直後の 3 秒は数えない
    g.statsCount++;
    const bool bad = g.statsCount > 3 && (s.rttMs >= 15 || w.lost > 0 || w.skipped >= 3 || s.cpuDelayMs >= 30);
    if (bad && !g.inGlitch) {
        if (g.glitchAt > 0) u.glitchEvery = (float)(now - g.glitchAt);
        g.glitchAt = now;
        u.glitches++;
        u.worstGapMs = u.worstCpuMs = 0;
        u.worstRttMs = u.worstLost = 0;
    }
    if (bad) {
        u.worstGapMs = std::max(u.worstGapMs, w.maxGapMs);
        u.worstCpuMs = std::max(u.worstCpuMs, s.cpuDelayMs);
        u.worstRttMs = std::max(u.worstRttMs, s.rttMs);
        u.worstLost += w.lost;
    }
    g.inGlitch = bad;
    if (bad || g.statsCount % 10 == 0)
        LOGI("統計%s: 受信 %d 表示 %d 飛ばし %d 届かず %d 間隔最大 %.0fms 往復 %dms CPU遅れ %.0fms デコード %.1fms 音声 %dms/途切れ%d wifi=%d",
             bad ? " [乱れ]" : "", w.received, w.shown, w.skipped, w.lost, w.maxGapMs, s.rttMs, s.cpuDelayMs,
             s.decodeMs, s.audioMs, s.audioGaps, g.wifi.held());
}

static void syncSessionToUi() {
    if (!g.session) return;
    switch (g.session->state()) {
        case Session::CONNECTING: g.ui.conn = UiModel::CONN_CONNECTING; break;
        case Session::STREAMING:  g.ui.conn = UiModel::CONN_STREAMING; break;
        case Session::STOPPING:   g.ui.conn = UiModel::CONN_STOPPING; break;
        default:                  g.ui.conn = UiModel::CONN_NONE; break;
    }
    const StreamConfig& c = g.session->config();
    g.ui.streamW = c.width; g.ui.streamH = c.height; g.ui.streamFps = c.fps; g.ui.streamKbps = c.kbps;
    g.ui.status = g.session->status();
    g.ui.searching = g.session->state() == Session::SEARCHING;
    g.ui.pin = g.session->pin();
    g.ui.servers.clear();
    for (const auto& s : g.session->servers()) g.ui.servers.push_back({s.name, s.ip, (int)s.pair});
}

static void syncScreenToUi() {
    const Screen& s = g.screen;
    UiModel& u = g.ui;
    u.stereoMode = s.mode;
    u.convClip = s.clip;
    u.swapEyes = s.swapEyes;
    u.fullStereo = s.full;
    u.convergence = s.convergence;
    u.curveDeg = s.curveDeg;
    u.screenW = s.w();
    u.screenH = s.h();
    float d = 0, perp = 0;
    for (int k = 0; k < 3; k++) {
        const float v = g.head.m[12 + k] - g.screenT.home.m[12 + k];
        d += v * v;
        perp += v * g.screenT.home.m[8 + k];
    }
    u.distCenter = sqrtf(d) * g.rig.scale;                           // 表示はワールドの長さ
    u.distPerp = fabsf(perp) * g.rig.scale;
    u.aspect = s.aspect;
    u.sphere = s.sphere;
    u.viewTexture = g.viewTexture;
    u.texturePath = wantTexturePath();
    u.fovOn = g.fov.on;
    u.fovStatus = g.fov.status();
    u.pickChanged = qualityChanged();
    u.measuring = g.gauge.active;
    if (g.gauge.active) {
        const Mat4 H = g.rig.headWorld(g.head);
        u.gaugeDist = g.gauge.distance(H);
        u.gaugePerp = g.gauge.perpDistance(H, s.world());
    }
    u.bgCurrent = g.bg.name();
    u.bgStatus = g.bg.status();
    u.selfScale = g.rig.scale;
    u.passthrough = g.passthrough.on();
    u.passthroughOk = g.passthrough.supported();
    u.wallPicking = g.picking;
    u.wallOn = g.wall.on;
    u.roomOk = g.room.supported();
    u.roomSetupOk = g.room.canCapture();
    u.roomStatus = g.room.status();
    u.scaleCenter = s.scaleCenter;
}

// 画面や自分の位置が変わったら呼ぶ
static void updateScreenLocal() { g.screenT = g.screen.inTracking(g.rig); }

static void handleInput() {
    g.prevIn = g.in;
    g.xr.syncInput(g.in);
    g.ui.input = g.in;

    if (g.in.x && !g.prevIn.x && g.in.rGrip < 0.5f && g.in.lGrip < 0.5f) g.showPanel = !g.showPanel;

    // 右トリガー: 押した瞬間だけクリックにする (境目で連打にならないよう、離す側のしきい値を下げる)
    bool down = g.in.rTrig > (g.trigDown ? 0.5f : 0.7f);
    g.clickReq = down && !g.trigDown;
    g.trigDown = down;
}

// パネルの位置と、右手のレイが指しているボタンを求める
static void updatePointer(XrTime time) {
    XrPosef lAim{}, rAim{};
    g.panelVisible = g.xr.locate(g.xr.leftAim, time, lAim) && g.showPanel;
    if (g.panelVisible)
        g.panelM = mul(fromPose(lAim), mul(translate(0, 0.13f, -0.04f), rotX(-20 * DEG)));

    g.rayHit = false;
    g.screenHit = false;
    g.hover = BTN_NONE;
    g.rayValid = g.xr.locate(g.xr.rightAim, time, rAim);
    if (!g.rayValid) return;

    const Mat4 A = fromPose(rAim);
    const float d[3] = {-A.m[8], -A.m[9], -A.m[10]};     // aim の -Z が指している向き
    float len = 1.0f, px = 0, py = 0;
    for (int k = 0; k < 3; k++) { g.rayFrom[k] = A.m[12 + k]; g.rayDir[k] = d[k]; }
    if (g.panelVisible) {
        float t;
        if (Panel::raycast(g.panelM, g.rayFrom, d, t, px, py)) {
            g.rayHit = true;
            len = t;
            g.hover = hitTest(g.draw, px, py);
        }
    }
    float t;
    if (!g.rayHit && g.screenT.raycast(g.screenT.home, g.rayFrom, d, t, g.screenU, g.screenV)) {
        g.screenHit = true;
        len = std::min(len, t);                          // レイは手元の 1m だけ描き、映像の邪魔をしない
    }
    for (int k = 0; k < 3; k++) g.rayTo[k] = g.rayFrom[k] + d[k] * len;
}

// ---------------------------------------------------------------- 描画
static void renderEye(int e, const XrView& view, bool videoOn) {
    if (!g.xr.beginEye(e)) return;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(g.xr.reversedZ ? GL_GEQUAL : GL_LEQUAL);
    glClearDepthf(g.xr.reversedZ ? 0.0f : 1.0f);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    if (g.passthrough.on()) glClearColor(0, 0, 0, 0);                // 何も描かない所から部屋が見える
    else if (g.bg.busy()) glClearColor(0, 0, 0, 1);                       // 背景の読み込み中は真っ黒にする
    else glClearColor(0.004f, 0.006f, 0.012f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const Mat4 P = projFov(view.fov, 0.05f, g.xr.reversedZ);
    const Mat4 PV = mul(P, invRigid(fromPose(view.pose)));
    const Mat4 screenM = mul(PV, g.screenT.home);
    const Mat4 worldPV = mul(PV, g.rig.toTracking());
    g.bg.drawOpaque(worldPV);
    std::vector<float> strip;
    if (videoOn) {
        g.screenT.mesh(e, strip);
        if (g.texturePath) {
            RectF dst, src;
            g.screenT.eyeRects(e, dst, src);
            g.gfx.drawVideo(strip, screenM, g.videoTex.texture(), g.videoTex.matrix(), dst, src);
        } else {
            g.gfx.drawHole(strip, screenM);
        }
    } else {
        // 映像が出る場所の枠
        const int N = g.screenT.curved() ? 32 : 1;
        for (int side = 0; side < 2; side++)
            for (int i = 0; i <= N; i++) {
                float p[3];
                g.screenT.point((float)(side ? N - i : i) / (float)N, (float)side, p);
                strip.insert(strip.end(), p, p + 3);
            }
        g.gfx.drawColored(strip, GL_LINE_LOOP, screenM, 0.10f, 0.14f, 0.20f);
    }
    if (g.bg.name().empty() && !g.passthrough.on()) g.gfx.drawFloorGrid(mul(worldPV, translate(0, g.worldFloorY, 0)));
    if (g.bg.ready()) {
        const float o[3] = {view.pose.position.x, view.pose.position.y, view.pose.position.z};
        float eye[3];
        xform(g.rig.toWorld(), o, 1, eye);
        g.bg.drawTransparent(worldPV, eye);
    }

    if (g.panelVisible && g.panel.ready())
        g.gfx.drawTexturedQuad(g.panel.texture(), PANEL_W, PANEL_H, mul(PV, g.panelM));

    if (g.pcInput.pointing() && videoOn && !g.gauge.active) {
        // 指している所の印。画面と平行な小さな四角で、見かけの大きさ (約 0.5 度) は距離によらない
        // (画面より少し手前に浮かせる。浮かせる量は画面の距離に比例させる)
        const Mat4 S = mul(g.screenT.home, g.screenT.at(g.pcInput.u(), g.pcInput.v()));
        const Mat4 M = mul(S, translate(0, 0, 0.001f * std::max(1.0f, g.ui.distCenter / g.rig.scale)));
        const float dx = M.m[12] - view.pose.position.x, dy = M.m[13] - view.pose.position.y,
                    dz = M.m[14] - view.pose.position.z;
        const float r = sqrtf(dx * dx + dy * dy + dz * dz) * tanf(0.25f * DEG);
        g.gfx.drawColored({-r, 0, 0, 0, -r, 0, r, 0, 0, 0, r, 0}, GL_TRIANGLE_FAN, mul(PV, M), 1.0f, 0.08f, 0.08f);
    }

    if (g.rayValid) {
        std::vector<float> v(g.rayFrom, g.rayFrom + 3);
        v.insert(v.end(), g.rayTo, g.rayTo + 3);
        if (g.rayHit) g.gfx.drawColored(v, GL_LINES, PV, 0.4f, 0.85f, 1.0f);
        else          g.gfx.drawColored(v, GL_LINES, PV, 0.12f, 0.25f, 0.3f);
    }

    // 常に最前面に出すもの
    glDisable(GL_DEPTH_TEST);
    if (g.picking) {
        for (const RoomPlane& p : g.room.planes()) {
            if (!p.located || !Room::usable(p)) continue;
            const float w = p.rect.extent.width / 2, h = p.rect.extent.height / 2;
            const bool hit = &p == g.pickPlane;
            g.gfx.drawColored({-w, -h, 0, w, -h, 0, w, h, 0, -w, h, 0}, GL_LINE_LOOP, mul(PV, p.center()),
                              hit ? 1.0f : 0.1f, hit ? 0.7f : 0.3f, hit ? 0.1f : 0.4f);
        }
        if (g.pickPlane) {                                           // 貼ったときの大きさ
            const float k = std::min(1.0f, fitRatio(*g.pickPlane, g.pickPose));
            const float w = g.screenT.w() * k / 2, h = g.screenT.h() * k / 2;
            g.gfx.drawColored({-w, -h, 0, w, -h, 0, w, h, 0, -w, h, 0}, GL_LINE_LOOP, mul(PV, g.pickPose), 0.2f, 1.0f, 0.4f);
            g.gfx.drawColored({-w, 0, 0, w, 0, 0, 0, -h, 0, 0, h, 0}, GL_LINES, mul(PV, g.pickPose), 0.2f, 1.0f, 0.4f);
        }
    }
    if (g.fov.on) {
        // 目の座標系で描くので、頭に固定される
        std::vector<float> outline, cross;
        g.fov.build(e, outline, cross);
        static const float LEFT[3] = {1.0f, 0.32f, 0.01f}, RIGHT[3] = {0.03f, 0.6f, 1.0f};
        const float* c = e == 0 ? LEFT : RIGHT;
        g.gfx.drawColored(outline, GL_TRIANGLE_STRIP, P, c[0], c[1], c[2]);
        g.gfx.drawColored(cross, GL_TRIANGLES, P, c[0], c[1], c[2]);
    }
    if (g.gauge.active) {
        std::vector<float> tri;
        g.gauge.triangles(g.rig.headWorld(g.head), tri);
        g.gfx.drawColored(tri, GL_TRIANGLES, worldPV, 0.1f, 1.0f, 0.2f);
    }
    g.xr.endEye(e);
}

static void renderFrame(double now) {
    if (g.wantScale != g.ui.renderScale) {
        if (g.xr.setRenderScale(g.wantScale)) {
            g.ui.renderScale = g.wantScale;
            g.settings.setFloat("render_scale", g.wantScale);
        }
        g.wantScale = g.ui.renderScale;
        g.ui.eyeW = g.xr.eyes[0].w;
        g.ui.eyeH = g.xr.eyes[0].h;
    }

    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (!xrCheck(g.xr.instance, xrWaitFrame(g.xr.session, &wi, &fs), "xrWaitFrame")) return;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (!xrCheck(g.xr.instance, xrBeginFrame(g.xr.session, &bi), "xrBeginFrame")) return;

    handleInput();
    const float dt = (float)std::min(now - g.lastFrameAt, 0.1);
    g.lastFrameAt = now;
    PcInput::Frame pc;
    pc.connected = g.session && g.session->state() == Session::STREAMING;
    pc.blocked = true;                     // 描画しないフレームでは「離す」だけ送る
    pc.dt = dt;
    pc.now = now;
    pc.triggerMode = g.ui.triggerMode;
    pc.stabilize = g.ui.stabilize;
    bool pcSent = false;
    auto sendPcInput = [&] {               // 1 フレームに 1 回。直前に [切断] が押された場合は送らない
        pc.connected = pc.connected && g.session->state() == Session::STREAMING;
        g.pcInput.update(g.in, pc);
        pcSent = true;
    };

    XrCompositionLayerProjectionView pv[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    std::vector<const XrCompositionLayerBaseHeader*> layers;       // 奥から順に並べる

    if (fs.shouldRender) {
        XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = fs.predictedDisplayTime;
        li.space = g.xr.local;
        XrViewState vs{XR_TYPE_VIEW_STATE};
        XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t vc = 0;
        constexpr XrViewStateFlags need = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        if (xrCheck(g.xr.instance, xrLocateViews(g.xr.session, &li, &vs, 2, &vc, views), "xrLocateViews") &&
            (vs.viewStateFlags & need) == need) {
            g.frames++;
            if (now - g.fpsFrom >= 1.0) {
                g.ui.fps = (float)(g.frames / (now - g.fpsFrom));
                g.ui.refreshHz = g.xr.refreshRate();
                updateRefreshRate();
                g.frames = 0;
                g.fpsFrom = now;
            }

            updateStreamInfo(now);
            syncSessionToUi();
            syncScreenToUi();
            buildUi(g.ui, g.draw);
            if (g.session) g.screen.videoAspect = (float)g.ui.streamW / (float)g.ui.streamH;
            g.head = fromPose(views[0].pose);
            g.head.m[12] = (views[0].pose.position.x + views[1].pose.position.x) / 2;
            g.head.m[13] = (views[0].pose.position.y + views[1].pose.position.y) / 2;
            g.head.m[14] = (views[0].pose.position.z + views[1].pose.position.z) / 2;
            XrPosef floor{};
            if (g.xr.locate(g.xr.stage, fs.predictedDisplayTime, floor)) g.floorY = floor.position.y;
            updateBackground();
            updateWall(fs.predictedDisplayTime, now);
            if (g.gauge.active) {
                g.gauge.update(g.rig.headWorld(g.head), g.in, dt, g.rig.scale);
            } else {
                const bool wheel = g.ui.triggerMode == TRIG_WHEEL && g.in.rTrig > 0.15f;
                if (g.wall.on) controlOnWall(dt, wheel);
                else controlScreen(g.screen, g.rig, g.head, g.in, g.prevIn, dt, wheel);
            }
            updateScreenLocal();
            updatePointer(fs.predictedDisplayTime);
            updatePicking();
            updateScreenLocal();
            pc.blocked = g.rayHit || g.gauge.active || g.picking || g.pickBlock;
            pc.pointing = g.screenHit;
            pc.u = g.screenU;
            pc.v = g.screenV;
            pc.screen = &g.screenT;
            pc.videoW = g.ui.streamW;
            pc.videoH = g.ui.streamH;
            std::copy(g.rayDir, g.rayDir + 3, pc.dir);
            if (g.clickReq && g.hover != BTN_NONE) {
                onButton(g.hover);
                syncSessionToUi();
                if (g.wall.on) g.screen.home = wallToWorld();
                updateScreenLocal();
                syncScreenToUi();
                buildUi(g.ui, g.draw);
            }
            sendPcInput();
            if (g.panelVisible) g.panel.update(g.draw, g.hover, now);

            // 床は現実の床の高さに置く。移動した後は、ワールドに置いたまま動かさない
            if (g.rig.pos[0] == 0 && g.rig.pos[1] == 0 && g.rig.pos[2] == 0 &&
                g.rig.scale == 1) g.worldFloorY = g.floorY;

            if (g.passthrough.on()) layers.push_back(g.passthrough.layer());      // 一番奥

            // 映像が 1 枚も来ていない Surface は出さない
            updateVideoPath(now);
            const bool videoOn = g.session && g.session->state() == Session::STREAMING && stream::videoReady();
            if (videoOn && g.texturePath) g.videoTex.update();
            // 形が変わった直後など、出力先の切り替えがまだのときは、レイヤーを組み立てない
            if (videoOn && !g.texturePath && g.screen.layerable()) {
                const XrCompositionLayerBaseHeader* v[2];
                g.video.build(g.xr, g.screenT, g.screenT.home, v);
                layers.insert(layers.end(), v, v + 2);
            }

            for (int e = 0; e < 2; e++) {
                renderEye(e, views[e], videoOn);
                pv[e].pose = views[e].pose;
                pv[e].fov = views[e].fov;
                pv[e].subImage.swapchain = g.xr.eyes[e].handle;
                pv[e].subImage.imageRect.offset = {0, 0};
                pv[e].subImage.imageRect.extent = {g.xr.eyes[e].w, g.xr.eyes[e].h};
            }
            scene.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;   // 穴から奥の映像を見せる
            scene.space = g.xr.local;
            scene.viewCount = 2;
            scene.views = pv;
            layers.push_back((const XrCompositionLayerBaseHeader*)&scene);
        }
    }

    if (!pcSent) sendPcInput();

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = (uint32_t)layers.size();
    ei.layers = layers.data();
    xrCheck(g.xr.instance, xrEndFrame(g.xr.session, &ei), "xrEndFrame");
}

// ---------------------------------------------------------------- 通信の準備
static void startNetSetup() {
    g.ui.opensslVersion = OpenSSL_version(OPENSSL_VERSION);
    const std::string path = std::string(g.app->activity->internalDataPath) + "/client_identity.pem";
    g.identityJob = std::async(std::launch::async, [path] { return Identity::loadOrCreate(path); });
    g.ui.status = "準備中...";
}

static void pollNetSetup() {
    if (!g.identityJob.valid() || g.identityJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    g.identity = g.identityJob.get();
    if (!g.identity) {
        g.ui.idState = UiModel::ID_FAILED;
        g.ui.status = "鍵を作れないため通信できません (Logcat を確認)";
        return;
    }
    g.session = std::make_unique<Session>(g.identity, g.settings, prepareVideo);
    g.session->startUp();
    g.ui.idState = UiModel::ID_OK;
    const std::string f = g.identity->fingerprint();
    g.ui.idFingerprint = f.substr(0, 4) + " " + f.substr(4, 4) + " " + f.substr(8, 4) + " " + f.substr(12, 4);
    LOGI("証明書の指紋の先頭: %s", g.ui.idFingerprint.c_str());
}

// ---------------------------------------------------------------- 起動と終了
static bool startUp() {
    g.settings.load(std::string(g.app->activity->internalDataPath) + "/settings.txt");
    g.ui.launchCount = g.settings.getInt("launch_count", 0) + 1;
    g.settings.setInt("launch_count", g.ui.launchCount);
    g.settings.save();
    g.ui.processLaunches = ++sProcessLaunches;
    g.ui.tab = std::clamp(g.settings.getInt("ui_tab", TAB_CONNECT), 0, TAB_COUNT - 1);
    g.ui.wifiLock = g.settings.getInt("wifi_low_latency", 1) != 0;
    g.ui.triggerMode = std::clamp(g.settings.getInt("trigger_action", TRIG_WHEEL), 0, TRIG_MODE_COUNT - 1);
    g.ui.stabilize = g.settings.getInt("pointer_stabilize", 1) != 0;
    g.ui.displayHz = g.settings.getInt("display_hz", 0);
    g.wantScale = std::clamp(g.settings.getFloat("render_scale", 1), 0.5f, 3.0f);
    loadQualityPick();
    LOGI("起動 %d 回目 (このプロセスで %d 回目)", g.ui.launchCount, sProcessLaunches);

    if (!g.xr.init(g.app->activity->vm, g.app->activity->clazz)) { LOGE("OpenXR の初期化に失敗"); return false; }
    if (!g.gfx.init()) { LOGE("GL の初期化に失敗"); return false; }
    if (!g.panel.init(g.env)) { LOGE("パネルの初期化に失敗"); return false; }

    g.ui.runtimeName = g.xr.runtimeName;
    g.ui.eyeW = g.xr.eyes[0].w;
    g.ui.eyeH = g.xr.eyes[0].h;
    g.ui.extSurface = g.xr.extSurface;
    g.ui.extCylinder = g.xr.extCylinder;
    g.ui.extImageLayout = g.xr.extImageLayout;
    g.fpsFrom = nowSec();
    g.passthrough.init(g.xr);
    g.room.init(g.xr);
    g.xr.onEvent = [](const XrEventDataBuffer& ev) { g.passthrough.onEvent(ev); g.room.onEvent(ev); };
    g.ui.roomLight = std::clamp(g.settings.getInt("room_light", 100), 10, 100);
    g.passthrough.setLight((float)g.ui.roomLight / 100);
    g.restoreRoom = true;
    g.screen.scaleCenter = std::clamp(g.settings.getInt("scale_center", SCALE_LOOK), 0, SCALE_CENTER_COUNT - 1);
    refreshBackgrounds();
    const std::string last = g.settings.get("last_background");
    for (size_t i = 0; i < g.bg.entries().size(); i++)
        if (g.bg.entries()[i].name == last) { loadBackground(i); break; }
    startNetSetup();
    return true;
}

static void onAppCmd(android_app*, int32_t cmd) {
    if (cmd == APP_CMD_RESUME) g.resumed = true;
    else if (cmd == APP_CMD_PAUSE) g.resumed = false;
}

void android_main(android_app* app) {
    // アプリを閉じてもプロセスが残っていると、2回目の起動では前回の g がそのまま残っている。必ず最初に作り直す
    g = App{};
    g.app = app;
    app->onAppCmd = onAppCmd;
    app->activity->vm->AttachCurrentThread(&g.env, nullptr);

    const bool ok = startUp();
    if (!ok) ANativeActivity_finish(app->activity);

    while (!app->destroyRequested) {
        // 描画中は待たない。止まっている間は少しずつ待って CPU を使わないようにする
        int timeout = g.xr.running() ? 0 : (g.resumed ? 10 : 200);
        for (;;) {
            android_poll_source* source = nullptr;
            int events = 0;
            if (ALooper_pollOnce(timeout, nullptr, &events, (void**)&source) < 0) break;
            if (source) source->process(app, source);
            if (app->destroyRequested) break;
            timeout = 0;
        }
        if (!ok || app->destroyRequested) continue;

        g.xr.pollEvents();
        pollNetSetup();
        if (g.xr.takeStopped()) { saveWall(); g.settings.save(); }
        if (g.xr.takeExitRequest()) { ANativeActivity_finish(app->activity); continue; }
        if (g.session) {
            // 頭から外してスリープに入ると running が false になる
            if (g.wasRunning && !g.xr.running()) g.session->suspend();
            if (!g.wasRunning && g.xr.running()) g.session->resume();
            g.session->update();
            const Session::State st = g.session->state();
            g.wifi.set(g.env, app->activity->clazz,
                       g.ui.wifiLock && (st == Session::CONNECTING || st == Session::STREAMING));
        }
        g.wasRunning = g.xr.running();
        if (g.xr.running()) renderFrame(nowSec());
    }

    g.session.reset();                                            // 通信中なら打ち切る
    g.wifi.set(g.env, app->activity->clazz, false);
    if (g.identityJob.valid()) g.identityJob.wait();
    saveWall();
    if (g.bg.busy()) g.settings.set("last_background", g.bg.name());
    g.settings.save();
    g.videoTex.destroy();
    g.video.destroy();                                            // session を片付けた後 (デコーダーが使い終わってから)
    g.panel.destroy();
    g.room.destroy();
    g.passthrough.destroy();
    g.bg.destroy();
    g.gfx.destroy();
    g.xr.destroy();
    app->activity->vm->DetachCurrentThread();
}
