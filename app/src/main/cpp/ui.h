// SPDX-License-Identifier: GPL-3.0-only
// パネルの中身。表示する値 (UiModel) を受け取り、描く物の一覧 (DrawList) を作るだけで、
// Android / GL / OpenXR には依存しない。座標はパネルのテクスチャのピクセル (左上原点)。
#pragma once
#include <cstdint>
#include <string>
#include <vector>

static constexpr int PANEL_TEX_W = 1024, PANEL_TEX_H = 960;

struct UiText   { float x, y; std::string s; uint32_t color; float size; };   // y は文字のベースライン
struct UiButton { int id; float x, y, w, h; std::string label; bool on; float size; };
struct DrawList {
    std::vector<UiText> texts;
    std::vector<UiButton> buttons;
};

// 上から順に並ぶタブ
enum Tab { TAB_CONNECT, TAB_INFO, TAB_STEREO, TAB_QUALITY, TAB_MEASURE, TAB_DISPLAY, TAB_BACKGROUND, TAB_SCALE, TAB_ROOM, TAB_COUNT };

enum ButtonId {
    BTN_NONE = -1,
    BTN_TAB0 = 0,                 // BTN_TAB0 + Tab
    BTN_SEARCH = 100,
    BTN_CANCEL = 101,             // ペアリングや接続の中止、切断
    BTN_WIFI_LOCK = 102,
    BTN_TRIGGER_MODE = 103,
    BTN_STABILIZE = 104,
    BTN_MODE0 = 120,              // BTN_MODE0 + StereoMode
    BTN_SWAP = 123, BTN_FULL = 124,
    BTN_CONV_DOWN = 125, BTN_CONV_UP = 126, BTN_CONV_ZERO = 127,
    BTN_CLIP0 = 130,              // BTN_CLIP0 + ConvClip
    BTN_CURVE_DOWN = 135, BTN_CURVE_UP = 136, BTN_CURVE_FLAT = 137,
    BTN_RECENTER = 140, BTN_RESET_PLACE = 141,
    BTN_SERVER0 = 110,            // BTN_SERVER0 + 一覧の番号
    BTN_ABOUT = 142, BTN_FOV = 143,
    BTN_CURVE_CYLINDER = 144, BTN_CURVE_SPHERE = 145,
    BTN_VIEW_LAYER = 146, BTN_VIEW_TEXTURE = 147,
    BTN_MEASURE = 150, BTN_GAUGE_RESET = 151,
    BTN_ASPECT0 = 160,            // BTN_ASPECT0 + ASPECTS の番号
    BTN_RES0 = 170,               // BTN_RES0 + RESOLUTIONS の番号
    BTN_FPS0 = 180, BTN_RATE0 = 190,
    BTN_APPLY = 200, BTN_SCALE_DOWN = 201, BTN_SCALE_UP = 202, BTN_HZ = 203,
    BTN_BG0 = 210,                // BTN_BG0 + ページの中の番号
    BTN_BG_PREV = 220, BTN_BG_NEXT = 221, BTN_BG_NONE = 222, BTN_BG_ALIGN = 223, BTN_BG_REFRESH = 224,
    BTN_SIZE0 = 230,              // BTN_SIZE0 + SIZE_PRESETS の番号
    BTN_SIZE_DOWN = 250, BTN_SIZE_UP = 251,
    BTN_SCALE_CENTER0 = 252,      // BTN_SCALE_CENTER0 + ScaleCenter
    BTN_PASSTHROUGH = 260, BTN_LIGHT_DOWN = 261, BTN_LIGHT_UP = 262,
    BTN_WALL_PICK = 263, BTN_WALL_OFF = 264, BTN_WALL_FIT = 265, BTN_ROOM_READ = 266, BTN_ROOM_SETUP = 267,
};

// 1 フレーム分のコントローラー入力。使えない間 (メニュー表示中など) は全部 0 / false になる
struct InputState {
    bool active = false;
    float lx = 0, ly = 0, rx = 0, ry = 0;      // スティック (遊び 0.15 を引いた後)
    float lTrig = 0, rTrig = 0, lGrip = 0, rGrip = 0;
    bool a = false, b = false, x = false, y = false;
};

// 画質の選択肢
static constexpr int RES_COUNT = 8, FPS_COUNT = 6, RATE_COUNT = 7;
static constexpr int RESOLUTIONS[RES_COUNT][2] = {{1280, 720}, {1280, 960}, {1600, 900}, {1920, 1080},
                                                  {1920, 1440}, {1920, 2160}, {2560, 1440}, {3840, 2160}};
static constexpr int FPS_LIST[FPS_COUNT] = {30, 60, 72, 90, 96, 120};
static constexpr int RATE_LIST[RATE_COUNT] = {5, 10, 15, 20, 30, 40, 50};     // Mbps

// 自分の大きさの選択肢
static constexpr int SIZE_COUNT = 16;
static constexpr float SIZE_PRESETS[SIZE_COUNT] = {0.001f, 0.002f, 0.005f, 0.01f, 0.02f, 0.05f, 0.1f, 0.2f,
                                                   0.5f, 1, 2, 5, 10, 20, 50, 100};

static constexpr int BG_ROWS = 6;                      // 背景の一覧の 1 ページの行数
static constexpr int MAX_SERVER_ROWS = 4;
struct UiServer { std::string name, ip; int pair; };   // pair: 0=未 1=済 2=証明書が違う 3=不明

struct UiModel {
    int tab = TAB_CONNECT;

    int launchCount = 0;          // 設定ファイルに保存した通算の起動回数
    int processLaunches = 0;      // 同じプロセスの中で何回目の起動か
    std::string runtimeName;
    int eyeW = 0, eyeH = 0;
    float refreshHz = 0, fps = 0;
    bool extSurface = false, extCylinder = false, extImageLayout = false;
    InputState input;

    // 接続
    std::string status;
    bool searching = false;
    std::string pin;              // 空でなければペアリング中
    std::vector<UiServer> servers;
    enum Conn { CONN_NONE, CONN_CONNECTING, CONN_STREAMING, CONN_STOPPING } conn = CONN_NONE;
    int streamW = 0, streamH = 0, streamFps = 0, streamKbps = 0;
    bool hevc = false, poor = false;
    float videoFps = 0, decodeMs = 0;
    int rttMs = -1;
    float maxGapMs = 0, cpuDelayMs = 0;    // 直近 1 秒の最大
    int lost = 0, skipped = 0;             // 直近 1 秒
    int glitches = 0;                      // 接続してからの乱れの回数
    float glitchEvery = 0;                 // 乱れの間隔 [秒]。0 = まだ分からない
    float worstGapMs = 0, worstCpuMs = 0;  // 最後の乱れのときの値
    int worstRttMs = 0, worstLost = 0;
    bool wifiLock = true;
    // 画面
    int stereoMode = 0, convClip = 2;
    bool swapEyes = false, fullStereo = false;
    float convergence = 0, curveDeg = 0;
    float screenW = 0, screenH = 0, distCenter = 0, distPerp = 0;

    int aspect = 0;
    bool sphere = false, viewTexture = false, texturePath = false;   // texturePath: 実際に従来方式で出しているか
    bool fovOn = false;
    std::string fovStatus;

    // 測定
    bool measuring = false;
    float gaugeDist = 0, gaugePerp = 0;

    // 画質 (pick = これから適用する値。どれも選択肢の番号ではなく値そのもの)
    int pickW = 1920, pickH = 1080, pickFps = 60, pickMbps = 10;
    bool pickChanged = false;
    bool about = false;           // 「情報」タブで、アプリの情報を出しているか
    float renderScale = 1;
    int displayHz = 0;            // 0 = 自動

    // 背景
    std::vector<std::string> bgNames;
    std::string bgCurrent, bgStatus;
    int bgPage = 0;

    // 部屋
    bool passthrough = false, passthroughOk = false;
    int roomLight = 100;          // [%]
    bool wallPicking = false, wallOn = false, roomOk = false, roomSetupOk = false;
    std::string roomStatus;

    // 自分の大きさ
    float selfScale = 1;
    int scaleCenter = 0;          // ScaleCenter

    int triggerMode = 0;          // TriggerMode
    bool stabilize = true;
    bool audioOk = false;
    int audioMs = 0, audioGaps = 0;

    // 通信の準備
    std::string opensslVersion;
    enum IdState { ID_WORKING, ID_OK, ID_FAILED } idState = ID_WORKING;
    std::string idFingerprint;
};

void buildUi(const UiModel& m, DrawList& out);
int  hitTest(const DrawList& d, float px, float py);   // 当たったボタンの id。無ければ BTN_NONE
std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
