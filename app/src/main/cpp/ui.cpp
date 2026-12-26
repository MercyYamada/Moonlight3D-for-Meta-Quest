// SPDX-License-Identifier: GPL-3.0-only
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

static constexpr uint32_t C_WHITE = 0xFFFFFFFF, C_GRAY = 0xFFA0A8B0, C_CYAN = 0xFF60D8FF,
                          C_YEL = 0xFFFFD84A, C_RED = 0xFFFF6A6A, C_GREEN = 0xFF86F086;

std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap; va_start(ap, f); vsnprintf(buf, sizeof buf, f, ap); va_end(ap);
    return buf;
}

// 長さ [m] を、桁に合った単位で
static std::string len(float m) {
    const float a = fabsf(m);
    if (a >= 999.5f) return fmt("%.2f km", m / 1000);
    if (a >= 0.0995f || a == 0) return fmt("%.2f m", m);
    if (a >= 0.00995f) return fmt("%.1f cm", m * 100);
    return fmt("%.2f mm", m * 1000);
}

static std::string sizeLabel(float s) {
    const float v = s >= 0.995f ? s : 1 / s;
    const std::string n = v >= 99.5f ? fmt("%.0f", v) : fmt("%.3g", v);
    return s >= 0.995f ? n + " 倍" : "1/" + n;
}

static const char* TAB_NAMES[TAB_COUNT] = {"接続", "情報", "3D", "画質", "測定", "表示", "背景", "視点", "部屋"};

static constexpr float PAGE_X = 216;      // 右側のページの左端

// 長い名前を切り詰める。半角を 1、全角を 2 と数える
static std::string clip(const std::string& s, int maxW) {
    int w = 0;
    for (size_t i = 0; i < s.size();) {
        const auto c = (unsigned char)s[i];
        const size_t n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        w += c < 0x80 ? 1 : 2;
        if (w > maxW) return s.substr(0, i) + "...";
        i += n;
    }
    return s;
}

static void pagePairing(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 128, clip(m.status, 50), C_WHITE, 28});
    d.texts.push_back({PAGE_X, 220, "PIN", C_YEL, 36});
    d.texts.push_back({PAGE_X, 380, m.pin, C_WHITE, 170});
    d.texts.push_back({PAGE_X, 470, "PC のブラウザで Sunshine の設定画面を開き、", C_WHITE, 30});
    d.texts.push_back({PAGE_X, 514, "「PIN」のページにこの番号を入力してください", C_WHITE, 30});
    d.texts.push_back({PAGE_X, 574, "https://localhost:47990", C_CYAN, 32});
    d.texts.push_back({PAGE_X, 634, "名前の欄があれば、好きな名前を入れてください", C_GRAY, 28});
    d.texts.push_back({PAGE_X, 674, "約5分で時間切れになります", C_GRAY, 28});
    d.buttons.push_back({BTN_CANCEL, PAGE_X, 730, 300, 84, "中止", false, 36});
}

static void pageStream(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 128, clip(m.status, 50), C_WHITE, 28});
    if (m.conn == UiModel::CONN_STOPPING) return;
    const bool on = m.conn == UiModel::CONN_STREAMING;
    d.buttons.push_back({BTN_CANCEL, PAGE_X, 160, 300, 84, on ? "切断" : "中止", false, 36});
    d.buttons.push_back({BTN_WIFI_LOCK, PAGE_X + 330, 160, 450, 84, m.wifiLock ? "Wi-Fi 低遅延: 入" : "Wi-Fi 低遅延: 切",
                         m.wifiLock, 36});
    float y = 300;
    auto line = [&](const std::string& s, uint32_t c = C_WHITE) { d.texts.push_back({PAGE_X, y, s, c, 30}); y += 43; };
    line("設定", C_YEL);
    line(fmt("%d x %d   %d fps   %.0f Mbps", m.streamW, m.streamH, m.streamFps, m.streamKbps / 1000.0));
    if (!on) return;
    static const char* TRIG[] = {"右トリガー: ホイール", "右トリガー: 左クリック", "右トリガー: 右クリック", "右トリガー: なし"};
    d.buttons.push_back({BTN_TRIGGER_MODE, PAGE_X, 784, 430, 66, TRIG[m.triggerMode], m.triggerMode != 3, 32});
    d.buttons.push_back({BTN_STABILIZE, PAGE_X + 450, 784, 330, 66, m.stabilize ? "ポインター安定: 入" : "ポインター安定: 切",
                         m.stabilize, 32});
    y += 14;
    line("受信中の映像 (直近 1 秒)", C_YEL);
    line(fmt("%s   %.0f fps   デコード %.1f ms", m.hevc ? "HEVC" : "H.264", m.videoFps, m.decodeMs));
    line(m.rttMs >= 0 ? fmt("PC との往復 %d ms", m.rttMs) : "PC との往復 --");
    line(fmt("届く間隔 最大 %.0f ms   CPU の遅れ 最大 %.0f ms", m.maxGapMs, m.cpuDelayMs));
    line(fmt("届かず %d   まとめ届きで飛ばした %d", m.lost, m.skipped));
    line(m.audioOk ? fmt("音声 待ち %d ms   途切れ %d 回", m.audioMs, m.audioGaps) : "音声を再生できません (Logcat を確認)",
         m.audioOk ? C_WHITE : C_RED);
    y += 14;
    line(m.poor ? "乱れの記録   回線が不安定です" : "乱れの記録", m.poor ? C_RED : C_YEL);
    if (m.glitches == 0) { line("まだありません", C_GRAY); return; }
    line(m.glitchEvery > 0 ? fmt("%d 回   前回との間隔 %.0f 秒", m.glitches, m.glitchEvery) : fmt("%d 回", m.glitches));
    line(fmt("最後: 間隔 %.0f ms  往復 %d ms  CPU %.0f ms  届かず %d", m.worstGapMs, m.worstRttMs, m.worstCpuMs, m.worstLost));
}

static void pageConnect(const UiModel& m, DrawList& d) {
    if (!m.pin.empty()) { pagePairing(m, d); return; }
    if (m.conn != UiModel::CONN_NONE) { pageStream(m, d); return; }
    d.texts.push_back({PAGE_X, 128, clip(m.status, 50), C_WHITE, 28});
    d.buttons.push_back({BTN_SEARCH, PAGE_X, 160, 300, 84, m.searching ? "検索中..." : "検索", m.searching, 36});

    if (!m.servers.empty()) d.texts.push_back({PAGE_X, 310, "見つかったサーバー", C_YEL, 30});
    const int n = std::min((int)m.servers.size(), MAX_SERVER_ROWS);
    float y = 332;
    for (int i = 0; i < n; i++, y += 128) {
        const UiServer& s = m.servers[i];
        // 名前はボタンの上段、アドレスと状態は下段
        d.buttons.push_back({BTN_SERVER0 + i, PAGE_X, y, 780, 116, "", false, 34});
        d.texts.push_back({PAGE_X + 24, y + 50, clip(s.name, 30), C_WHITE, 36});
        d.texts.push_back({PAGE_X + 24, y + 95, s.ip, C_GRAY, 28});
        static const char* PAIR[] = {"未ペアリング", "ペア済み", "証明書が違います", "確認できません"};
        static const uint32_t PAIR_C[] = {C_YEL, C_GREEN, C_RED, C_GRAY};
        d.texts.push_back({PAGE_X + 530, y + 95, PAIR[s.pair], PAIR_C[s.pair], 28});
    }
    if ((int)m.servers.size() > n)
        d.texts.push_back({PAGE_X, y + 26, fmt("ほか %d 台", (int)m.servers.size() - n), C_GRAY, 26});
}

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

// GPL が求める表示 (著作権、無保証、再配布の条件、ライセンスの場所)
static void pageAbout(DrawList& d) {
    d.buttons.push_back({BTN_ABOUT, PAGE_X, 92, 200, 72, "戻る", false, 32});
    float y = 214;
    auto line = [&](const char* s, uint32_t c, float size) {
        d.texts.push_back({PAGE_X, y, s, c, size});
        y += size * 1.5f;
    };
    line("Moonlight3D for Meta Quest  " APP_VERSION, C_WHITE, 34);
    line("Copyright (C) 2026 Mercy", C_WHITE, 26);
    y += 12;
    line("GNU General Public License v3 で公開しているフリーソフトです。", C_WHITE, 26);
    line("無保証です。同じ条件で、自由に改変や再配布ができます。", C_WHITE, 26);
    line("ソースコードとライセンスの全文は、配布ページにあります。", C_WHITE, 26);
    y += 12;
    line("使っている部品", C_YEL, 28);
    line("moonlight-common-c (GPL-3.0)   ENet / nanors (MIT)", C_WHITE, 25);
    line("OpenSSL (Apache-2.0)   OpenXR Loader (Apache-2.0)", C_WHITE, 25);
    line("cgltf / stb_image (MIT)", C_WHITE, 25);
    y += 12;
    line("名前は、Leia 社の Moonlight3D への敬意を込めたものです。", C_GRAY, 25);
    line("Moonlight、Leia、Meta とは関係のない、非公式のアプリです。", C_GRAY, 25);
    line("Meta Quest は Meta Platforms, Inc. の商標です。", C_GRAY, 25);
}

static void pageInfo(const UiModel& m, DrawList& d) {
    if (m.about) { pageAbout(d); return; }
    d.texts.push_back({PAGE_X, 116, "画面 " + len(m.screenW) + " x " + len(m.screenH), C_WHITE, 30});
    d.texts.push_back({PAGE_X, 158, "距離 中心 " + len(m.distCenter) + "   垂直 " + len(m.distPerp), C_WHITE, 30});
    d.buttons.push_back({BTN_RECENTER, PAGE_X, 180, 210, 72, "リセンター", false, 32});
    d.buttons.push_back({BTN_RESET_PLACE, PAGE_X + 220, 180, 310, 72, "画面を最初の位置へ", false, 28});
    d.buttons.push_back({BTN_ABOUT, PAGE_X + 540, 180, 240, 72, "このアプリ", false, 30});
    d.buttons.push_back({BTN_FOV, PAGE_X, 264, 320, 72, m.fovOn ? "視野範囲: 表示中" : "視野範囲: 切", m.fovOn, 30});
    d.texts.push_back({PAGE_X + 340, 310, clip(m.fovStatus, 32), C_GRAY, 25});

    float y = 384;
    auto line = [&](const std::string& s, uint32_t c, float size) {
        d.texts.push_back({PAGE_X, y, s, c, size});
        y += size * 1.42f;
    };
    line("左手 = 画面", C_YEL, 26);
    line("スティック左右: 縮小 / 拡大 (中心は「視点」タブで選ぶ)", C_WHITE, 23);
    line("トリガー + スティック上下: 遠く / 近く", C_WHITE, 23);
    line("グリップ + スティック: 上下左右にスライド", C_WHITE, 23);
    line("グリップ + X: 見ている点を真正面へ   + Y: 画面の中央を視野の中心へ", C_WHITE, 23);
    y += 5;
    line("右手 = 自分と PC", C_YEL, 26);
    line("スティック上下: 見ている方向へ前後   左右: 向きを回す", C_WHITE, 23);
    line("グリップ + スティック: 画面と平行に上下左右へ移動", C_WHITE, 23);
    line("グリップ + A: 見ている点の正面へ移動   + B: 画面の中央の正面へ", C_WHITE, 23);
    line("トリガー + スティック: ホイール (縦 / 横)", C_WHITE, 23);
    y += 5;
    line("右グリップ + 左手 = コンバージェンス", C_YEL, 26);
    line("左スティック左右: 調整   X: 0 に戻す   Y: はみ出し切替", C_WHITE, 23);
    y += 5;
    line(m.runtimeName + fmt("   %d x %d   %.0f Hz / %.0f fps", m.eyeW, m.eyeH, m.refreshHz, m.fps), C_GRAY, 24);
    line(m.idState == UiModel::ID_WORKING ? "証明書: 準備中..."
         : m.idState == UiModel::ID_FAILED ? "証明書: 作成に失敗 (Logcat を確認)" : "証明書: " + m.idFingerprint,
         m.idState == UiModel::ID_FAILED ? C_RED : C_GRAY, 24);
}

static void pageQuality(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 112, "解像度", C_YEL, 28});
    for (int i = 0; i < RES_COUNT; i++) {
        const int* r = RESOLUTIONS[i];
        d.buttons.push_back({BTN_RES0 + i, PAGE_X + (float)(i % 4) * 197, 126 + (float)(i / 4) * 68, 189, 60,
                             fmt("%dx%d", r[0], r[1]), m.pickW == r[0] && m.pickH == r[1], 26});
    }
    d.texts.push_back({PAGE_X, 300, "fps", C_YEL, 28});
    for (int i = 0; i < FPS_COUNT; i++)
        d.buttons.push_back({BTN_FPS0 + i, PAGE_X + (float)i * 131.4f, 314, 123, 60, fmt("%d", FPS_LIST[i]),
                             m.pickFps == FPS_LIST[i], 30});
    d.texts.push_back({PAGE_X, 418, "ビットレート (Mbps)", C_YEL, 28});
    for (int i = 0; i < RATE_COUNT; i++)
        d.buttons.push_back({BTN_RATE0 + i, PAGE_X + (float)i * 112.6f, 432, 104, 60, fmt("%d", RATE_LIST[i]),
                             m.pickMbps == RATE_LIST[i], 30});
    const bool live = m.conn == UiModel::CONN_STREAMING;
    d.buttons.push_back({BTN_APPLY, PAGE_X, 516, 780, 76,
                         !m.pickChanged ? "変更はありません" : live ? "適用してつなぎ直す" : "適用 (次の接続から)",
                         m.pickChanged, 34});

    d.texts.push_back({PAGE_X, 648, "描画解像度 (パネルや背景の細かさ。すぐ反映)", C_YEL, 28});
    d.buttons.push_back({BTN_SCALE_DOWN, PAGE_X, 664, 150, 66, "-0.1", false, 32});
    d.texts.push_back({PAGE_X + 180, 708, fmt("x%.1f   %d x %d", m.renderScale, m.eyeW, m.eyeH), C_WHITE, 32});
    d.buttons.push_back({BTN_SCALE_UP, PAGE_X + 630, 664, 150, 66, "+0.1", false, 32});
    d.buttons.push_back({BTN_HZ, PAGE_X, 760, 780, 70,
                         m.displayHz ? fmt("Quest の画面の更新: %d Hz (今は %.0f Hz)", m.displayHz, m.refreshHz)
                                     : fmt("Quest の画面の更新: 自動 (今は %.0f Hz)", m.refreshHz), m.displayHz != 0, 30});
}

static void pageMeasure(const UiModel& m, DrawList& d) {
    d.buttons.push_back({BTN_MEASURE, PAGE_X, 100, 384, 88, m.measuring ? "測定: 中" : "測定: 切", m.measuring, 36});
    d.buttons.push_back({BTN_GAUGE_RESET, PAGE_X + 396, 100, 384, 88, "十字を正面 2m へ", false, 32});
    if (!m.measuring) {
        d.texts.push_back({PAGE_X, 250, "「測定」を入れると十字が出ます", C_GRAY, 30});
        return;
    }
    float y = 260;
    auto line = [&](const std::string& s, uint32_t c, float size) {
        d.texts.push_back({PAGE_X, y, s, c, size});
        y += size * 1.5f;
    };
    const float diff = m.gaugePerp - m.distPerp;
    line("十字までの距離", C_YEL, 32);
    line("直線 " + len(m.gaugeDist) + "   垂直 " + len(m.gaugePerp), C_WHITE, 34);
    line("画面まで  垂直 " + len(m.distPerp), C_WHITE, 34);
    y += 16;
    line("画面との奥行き差", C_YEL, 32);
    line((diff > 0 ? "+" : "") + len(diff) + (diff < 0 ? "  手前 (ネガ)" : "  奥 (ポジ)"), C_WHITE, 38);
    line(fmt("視差率  %+.1f %%  (画面の幅に対して)", m.screenW > 0 ? diff / m.screenW * 100 : 0), C_WHITE, 34);
    y += 16;
    line("左スティック: 十字を上下左右に", C_GRAY, 28);
    line("右スティック上下: 遠く / 近く", C_GRAY, 28);
    line("グリップを握ると、同じ手のスティックがゆっくりに", C_GRAY, 28);
    line("測定中は、画面の操作と PC のマウス操作は止まります", C_GRAY, 28);
}

static void pageStereo(const UiModel& m, DrawList& d) {
    static const char* MODES[] = {"2D", "SBS", "TAB"};
    for (int i = 0; i < 3; i++)
        d.buttons.push_back({BTN_MODE0 + i, PAGE_X + (float)i * 264, 100, 252, 92, MODES[i], m.stereoMode == i, 38});
    d.texts.push_back({PAGE_X, 232, "SBS: 左半分が左目   TAB: 上半分が左目", C_GRAY, 26});
    d.buttons.push_back({BTN_SWAP, PAGE_X, 260, 384, 84, m.swapEyes ? "左右の目: 入れ替え" : "左右の目: 通常", m.swapEyes, 34});
    d.buttons.push_back({BTN_FULL, PAGE_X + 396, 260, 384, 84, m.fullStereo ? "Full (幅か高さを半分)" : "Half (そのまま)",
                         m.fullStereo, 32});

    d.texts.push_back({PAGE_X, 410, "コンバージェンス", C_YEL, 32});
    d.texts.push_back({PAGE_X + 300, 410, fmt("%+.1f %%  %s", m.convergence * 100,
                       m.convergence > 0.0005f ? "奥へ" : m.convergence < -0.0005f ? "手前へ" : ""), C_WHITE, 34});
    d.buttons.push_back({BTN_CONV_DOWN, PAGE_X, 436, 252, 84, "手前へ -0.5", false, 32});
    d.buttons.push_back({BTN_CONV_ZERO, PAGE_X + 264, 436, 252, 84, "0 に戻す", false, 32});
    d.buttons.push_back({BTN_CONV_UP, PAGE_X + 528, 436, 252, 84, "奥へ +0.5", false, 32});

    d.texts.push_back({PAGE_X, 580, "はみ出した部分", C_YEL, 32});
    static const char* CLIPS[] = {"カット", "黒枠", "シフト"};
    static const char* CLIP_TEXT[] = {"両目に共通する範囲だけ見せます (画面が少し狭くなります)",
                                      "枠は動かさず、はみ出した所を黒くします", "画像ごとずらします。欠けも黒枠も出ません"};
    for (int i = 0; i < 3; i++)
        d.buttons.push_back({BTN_CLIP0 + i, PAGE_X + (float)i * 264, 606, 252, 84, CLIPS[i], m.convClip == i, 34});
    d.texts.push_back({PAGE_X, 726, CLIP_TEXT[m.convClip], C_GRAY, 26});
    d.texts.push_back({PAGE_X, 786, "右グリップ + 左スティック左右: コンバージェンス", C_WHITE, 26});
    d.texts.push_back({PAGE_X, 824, "右グリップ + X: 0 に戻す   右グリップ + Y: はみ出しの切り替え", C_WHITE, 26});
}

static void pageDisplay(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 116, "曲面", C_YEL, 30});
    const int deg = (int)lroundf(m.curveDeg);
    d.texts.push_back({PAGE_X + 100, 116, deg > 0 ? fmt("凹面 %d 度", deg) : deg < 0 ? fmt("凸面 %d 度", -deg) : "平面", C_WHITE, 32});
    d.buttons.push_back({BTN_CURVE_DOWN, PAGE_X, 134, 252, 76, "凸へ 5 度", false, 32});
    d.buttons.push_back({BTN_CURVE_FLAT, PAGE_X + 264, 134, 252, 76, "平面", deg == 0, 32});
    d.buttons.push_back({BTN_CURVE_UP, PAGE_X + 528, 134, 252, 76, "凹へ 5 度", false, 32});
    d.buttons.push_back({BTN_CURVE_CYLINDER, PAGE_X, 222, 384, 76, "円筒 (横だけ曲げる)", !m.sphere, 32});
    d.buttons.push_back({BTN_CURVE_SPHERE, PAGE_X + 396, 222, 384, 76, "球面 (縦横とも)", m.sphere, 32});

    d.texts.push_back({PAGE_X, 360, "アスペクト比 (高さはそのまま、幅を変える)", C_YEL, 30});
    static const char* ASPECT_NAMES[] = {"元のまま", "16:9", "4:3", "9:16", "3:4", "1:1", "1.43:1"};
    for (int i = 0; i < 7; i++)
        d.buttons.push_back({BTN_ASPECT0 + i, PAGE_X + (float)(i % 4) * 197, 378 + (float)(i / 4) * 84, 189, 76,
                             ASPECT_NAMES[i], m.aspect == i, 32});

    d.texts.push_back({PAGE_X, 610, "描画方式", C_YEL, 30});
    d.buttons.push_back({BTN_VIEW_LAYER, PAGE_X, 628, 384, 76, "合成レイヤー", !m.viewTexture, 32});
    d.buttons.push_back({BTN_VIEW_TEXTURE, PAGE_X + 396, 628, 384, 76, "従来方式", m.viewTexture, 32});
    d.texts.push_back({PAGE_X, 746, "合成レイヤーの方が文字がくっきりします", C_GRAY, 27});
    if (m.texturePath && !m.viewTexture)
        d.texts.push_back({PAGE_X, 786, "凸面と球面は合成レイヤーで出せないため、従来方式で表示中", C_YEL, 27});
}

static void pageBackground(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 116, m.bgCurrent.empty() ? "背景なし" : clip(m.bgCurrent, 44), C_WHITE, 30});
    d.texts.push_back({PAGE_X, 156, clip(m.bgStatus, 56), C_GRAY, 25});
    d.buttons.push_back({BTN_BG_NONE, PAGE_X, 176, 252, 72, "背景なし", m.bgCurrent.empty(), 32});
    d.buttons.push_back({BTN_BG_ALIGN, PAGE_X + 264, 176, 252, 72, "位置合わせ", false, 32});
    d.buttons.push_back({BTN_BG_REFRESH, PAGE_X + 528, 176, 252, 72, "一覧を更新", false, 32});
    if (m.bgNames.empty()) {
        d.texts.push_back({PAGE_X, 320, ".glb ファイルを次のどちらかに置いてください", C_WHITE, 28});
        d.texts.push_back({PAGE_X, 370, "/sdcard/MoonlightBackgrounds/", C_CYAN, 28});
        d.texts.push_back({PAGE_X, 412, "/sdcard/Android/data/", C_CYAN, 28});
        d.texts.push_back({PAGE_X + 30, 450, "dev.mercy.moonlight3dformetaquest/files/Backgrounds/", C_CYAN, 26});
        d.texts.push_back({PAGE_X, 506, "上のフォルダは、PC からの許可 (adb) が必要です", C_GRAY, 26});
        return;
    }
    const int pages = ((int)m.bgNames.size() + BG_ROWS - 1) / BG_ROWS;
    for (int i = 0; i < BG_ROWS; i++) {
        const size_t k = (size_t)(m.bgPage * BG_ROWS + i);
        if (k >= m.bgNames.size()) break;
        d.buttons.push_back({BTN_BG0 + i, PAGE_X, 268 + (float)i * 84, 780, 76, clip(m.bgNames[k], 40),
                             m.bgNames[k] == m.bgCurrent, 32});
    }
    if (pages > 1) {
        d.buttons.push_back({BTN_BG_PREV, PAGE_X, 784, 252, 68, "前", false, 32});
        d.texts.push_back({PAGE_X + 350, 830, fmt("%d / %d", m.bgPage + 1, pages), C_WHITE, 32});
        d.buttons.push_back({BTN_BG_NEXT, PAGE_X + 528, 784, 252, 68, "次", false, 32});
    }
}

static void pageScale(const UiModel& m, DrawList& d) {
    d.texts.push_back({PAGE_X, 116, "自分の大きさ", C_YEL, 30});
    d.texts.push_back({PAGE_X + 220, 116, sizeLabel(m.selfScale) + "   目の間隔 約 " + len(0.063f * m.selfScale), C_WHITE, 30});
    for (int i = 0; i < SIZE_COUNT; i++)
        d.buttons.push_back({BTN_SIZE0 + i, PAGE_X + (float)(i % 4) * 197, 136 + (float)(i / 4) * 76, 189, 68,
                             sizeLabel(SIZE_PRESETS[i]), fabsf(m.selfScale / SIZE_PRESETS[i] - 1) < 0.01f, 32});
    d.buttons.push_back({BTN_SIZE_DOWN, PAGE_X, 448, 384, 72, "少し小さく", false, 32});
    d.buttons.push_back({BTN_SIZE_UP, PAGE_X + 396, 448, 384, 72, "少し大きく", false, 32});
    d.texts.push_back({PAGE_X, 560, "目の位置はそのままで、立体感と頭の動きの幅が変わります", C_GRAY, 26});
    d.texts.push_back({PAGE_X, 596, "小さいほど景色が大きく、大きいほど模型のように見えます", C_GRAY, 26});

    d.texts.push_back({PAGE_X, 668, "画面を拡大 / 縮小するときの中心", C_YEL, 30});
    static const char* CENTERS[] = {"見ている点", "自動", "画面の中央"};
    static const char* CENTER_TEXT[] = {"いつも、顔の正面にある点を中心にします",
                                        "スライドしているときだけ見ている点、ふだんは画面の中央", "いつも、画面の中央を中心にします"};
    for (int i = 0; i < 3; i++)
        d.buttons.push_back({BTN_SCALE_CENTER0 + i, PAGE_X + (float)i * 264, 688, 252, 76, CENTERS[i], m.scaleCenter == i, 32});
    d.texts.push_back({PAGE_X, 802, CENTER_TEXT[m.scaleCenter], C_GRAY, 26});
}

static void pageRoom(const UiModel& m, DrawList& d) {
    if (!m.passthroughOk) {
        d.texts.push_back({PAGE_X, 130, "この機種ではパススルーを使えません", C_GRAY, 30});
    } else {
        d.buttons.push_back({BTN_PASSTHROUGH, PAGE_X, 92, 780, 84, m.passthrough ? "パススルー: 入 (部屋が見える)" : "パススルー: 切", m.passthrough, 36});
        d.buttons.push_back({BTN_LIGHT_DOWN, PAGE_X, 190, 200, 72, "暗く", false, 32});
        d.texts.push_back({PAGE_X + 235, 237, fmt("部屋の明るさ %d %%", m.roomLight), C_WHITE, 32});
        d.buttons.push_back({BTN_LIGHT_UP, PAGE_X + 580, 190, 200, 72, "明るく", false, 32});
    }

    d.texts.push_back({PAGE_X, 326, "画面を壁に貼る", C_YEL, 32});
    if (!m.roomOk) { d.texts.push_back({PAGE_X, 372, "この機種では使えません", C_GRAY, 28}); return; }
    d.texts.push_back({PAGE_X, 366, clip(m.roomStatus, 54), C_GRAY, 26});
    d.buttons.push_back({BTN_WALL_PICK, PAGE_X, 386, 384, 84, m.wallPicking ? "選ぶのをやめる" : m.wallOn ? "貼る場所を変える" : "貼る場所を選ぶ", m.wallPicking, 34});
    d.buttons.push_back({BTN_WALL_FIT, PAGE_X + 396, 386, 252, 84, "壁いっぱいに", false, 32});
    d.buttons.push_back({BTN_WALL_OFF, PAGE_X + 660, 386, 120, 84, "はがす", false, 28});
    d.buttons.push_back({BTN_ROOM_READ, PAGE_X, 482, 384, 72, "部屋を読み直す", false, 30});
    if (m.roomSetupOk) d.buttons.push_back({BTN_ROOM_SETUP, PAGE_X + 396, 482, 384, 72, "部屋を登録する (スキャン)", false, 28});

    float y = 612;
    auto line = [&](const char* s, uint32_t c) { d.texts.push_back({PAGE_X, y, s, c, 26}); y += 38; };
    if (m.wallPicking) {
        line("右手のレイで壁や天井を指し、右トリガーで貼る", C_WHITE);
        line("B でやめる", C_WHITE);
    } else if (m.wallOn) {
        line("壁に貼っています。次の起動でも同じ場所に出ます", C_WHITE);
        line("左手のスライドと拡縮は、壁の上で使えます", C_GRAY);
        line("前後の移動は「はがす」を押してから", C_GRAY);
    } else {
        line("壁の位置は、Quest の「スペース設定」で登録した部屋を使います", C_GRAY);
        line("壁が出ないときは「部屋を登録する」で部屋をスキャン", C_GRAY);
    }
    line("背景 (.glb) を出していると、物のない所に部屋が見えます", C_GRAY);
}

void buildUi(const UiModel& m, DrawList& d) {
    d.texts.clear();
    d.buttons.clear();
    for (int i = 0; i < TAB_COUNT; i++)
        d.buttons.push_back({BTN_TAB0 + i, 16, 16 + i * 93.0f, 168, 83, TAB_NAMES[i], m.tab == i, 36});
    d.texts.push_back({PAGE_X, 66, TAB_NAMES[m.tab], C_CYAN, 44});

    switch (m.tab) {
        case TAB_CONNECT:    pageConnect(m, d); break;
        case TAB_INFO:       pageInfo(m, d); break;
        case TAB_STEREO:     pageStereo(m, d); break;
        case TAB_QUALITY:    pageQuality(m, d); break;
        case TAB_MEASURE:    pageMeasure(m, d); break;
        case TAB_DISPLAY:    pageDisplay(m, d); break;
        case TAB_BACKGROUND: pageBackground(m, d); break;
        case TAB_SCALE:      pageScale(m, d); break;
        case TAB_ROOM:       pageRoom(m, d); break;
        default: break;
    }
    static const char* TRIG_HINT[] = {"右トリガー+右スティック: ホイール", "右トリガー: 止めて左クリック", "右トリガー: 止めて右クリック", ""};
    d.texts.push_back({16, PANEL_TEX_H - 68.0f, m.measuring ? "距離測定中 (「測定」タブで終わる)"
                       : m.wallPicking ? "右トリガー: ここに貼る    B: やめる"
                       : std::string("A: 左クリック  B: 右クリック  ") + TRIG_HINT[m.triggerMode], m.measuring || m.wallPicking ? C_YEL : C_GRAY, 26});
    d.texts.push_back({16, PANEL_TEX_H - 30.0f, "パネルは右トリガーで押す    X: パネルの表示 / 非表示", C_GRAY, 26});
}

int hitTest(const DrawList& d, float px, float py) {
    for (const auto& b : d.buttons)
        if (px >= b.x && px <= b.x + b.w && py >= b.y && py <= b.y + b.h) return b.id;
    return BTN_NONE;
}
