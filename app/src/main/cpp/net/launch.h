// SPDX-License-Identifier: GPL-3.0-only
// ストリーム開始の前準備。/serverinfo → /applist → /launch (か /resume) を HTTPS で行い、
// moonlight-common-c に渡す情報をそろえる。
#pragma once
#include <array>
#include <string>
#include "net/discovery.h"
#include "net/identity.h"

struct StreamConfig {
    int width = 1920, height = 1080, fps = 60, kbps = 10000;
};

struct LaunchInfo {
    std::string appVersion, gfeVersion, rtspUrl;
    int codecModes = 0;
    std::array<unsigned char, 16> key{}, iv{};      // 入力ストリームの暗号鍵。ログに出さない
};

enum class LaunchResult { OK, NOT_PAIRED, CERT_CHANGED, UNREACHABLE, REJECTED };

// message には、断られたときの PC 側の説明 (英語) が入ることがある
LaunchResult launchStream(const ServerInfo& server, const Identity& identity, const std::string& certDer,
                          const StreamConfig& cfg, LaunchInfo& out, std::string& message, const StopFlag& stop);
