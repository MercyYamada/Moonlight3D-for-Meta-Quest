// SPDX-License-Identifier: GPL-3.0-only
#include "net/launch.h"
#include "log.h"
#include "net/pairing.h"        // toHex

#include <openssl/rand.h>
#include <cstdlib>
#include "Limelight.h"

static std::string statusMessage(const std::string& xml) {
    static const std::string KEY = "status_message=\"";
    size_t a = xml.find(KEY);
    if (a == std::string::npos) return "";
    a += KEY.size();
    const size_t b = xml.find('"', a);
    return b == std::string::npos ? "" : cleanName(xml.substr(a, b - a));
}

LaunchResult launchStream(const ServerInfo& found, const Identity& id, const std::string& certDer,
                          const StreamConfig& cfg, LaunchInfo& out, std::string& message, const StopFlag& stop) {
    // HTTPS のポートは設定で変わるので、毎回聞き直す
    ServerInfo server;
    if (!probeServer(found.ip, server, stop)) return LaunchResult::UNREACHABLE;

    auto get = [&](const std::string& path, int timeoutMs) {
        return httpsGet(server.ip, server.httpsPort, path, timeoutMs, stop, id, certDer);
    };
    const std::string uid = "?uniqueid=" CLIENT_UNIQUE_ID;

    HttpResponse r = get("/serverinfo" + uid, 10000);
    if (r.certMismatch) return LaunchResult::CERT_CHANGED;
    if (!r.ok) return LaunchResult::UNREACHABLE;
    if (xmlTag(r.body, "PairStatus") != "1") return LaunchResult::NOT_PAIRED;
    out.appVersion = xmlTag(r.body, "appversion");
    out.gfeVersion = xmlTag(r.body, "GfeVersion");
    out.codecModes = atoi(xmlTag(r.body, "ServerCodecModeSupport").c_str());
    const bool resume = atoi(xmlTag(r.body, "currentgame").c_str()) != 0;
    if (out.codecModes == 0) { message = "No video encoder"; return LaunchResult::REJECTED; }

    std::string appId;
    if (!resume) {
        r = get("/applist" + uid, 10000);
        if (!r.ok) return LaunchResult::UNREACHABLE;
        appId = xmlTag(r.body, "ID");                         // 先頭のアプリ (通常は Desktop)
        if (appId.empty() || appId.find_first_not_of("0123456789") != std::string::npos) {
            message = "No app in list";
            return LaunchResult::REJECTED;
        }
    }

    unsigned char k[4];
    if (RAND_bytes(out.key.data(), 16) != 1 || RAND_bytes(k, 4) != 1) return LaunchResult::REJECTED;
    k[0] &= 0x7F;
    const int keyId = k[0] << 24 | k[1] << 16 | k[2] << 8 | k[3];
    out.iv.fill(0);
    for (int i = 0; i < 4; i++) out.iv[i] = k[i];             // keyId のビッグエンディアン

    const char* extra = LiGetLaunchUrlQueryParameters();
    std::string q = std::string(resume ? "/resume" : "/launch") + uid;
    if (!resume) q += "&appid=" + appId + "&additionalStates=1&sops=0&remoteControllersBitmap=0&gcmap=0";
    q += "&mode=" + std::to_string(cfg.width) + "x" + std::to_string(cfg.height) + "x" + std::to_string(cfg.fps) +
         "&rikey=" + toHex(std::string((const char*)out.key.data(), 16)) + "&rikeyid=" + std::to_string(keyId) +
         "&localAudioPlayMode=0&surroundAudioInfo=" +
         std::to_string(SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(AUDIO_CONFIGURATION_STEREO)) + (extra ? extra : "");
    LOGI("launch: %s %dx%d@%d %dkbps codec=0x%x", resume ? "resume" : "launch", cfg.width, cfg.height, cfg.fps,
         cfg.kbps, out.codecModes);
    r = get(q, 60000);                                        // PC 側で画面の切り替えが入ると時間がかかる
    if (!r.ok) return LaunchResult::UNREACHABLE;
    if (xmlTag(r.body, "gamesession") != "1" && xmlTag(r.body, "resume") != "1") {
        message = statusMessage(r.body);
        LOGE("launch: 断られました: %d %s", xmlStatus(r.body), message.c_str());
        return LaunchResult::REJECTED;
    }
    out.rtspUrl = xmlTag(r.body, "sessionUrl0");
    return LaunchResult::OK;
}
