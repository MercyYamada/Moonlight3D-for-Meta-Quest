// SPDX-License-Identifier: GPL-3.0-only
// 同じネットワーク内の Sunshine / GameStream サーバーを探す。どれも時間がかかるので別スレッドから呼ぶ。
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "net/http.h"

static constexpr int HTTP_PORT = 47989;
static constexpr int DEFAULT_HTTPS_PORT = 47984;
#define CLIENT_UNIQUE_ID "Quest3MoonlightPlugin0001"

enum class PairState {
    UNPAIRED,
    PAIRED,
    CERT_CHANGED,      // 保存した証明書と違う (Sunshine の入れ直しか、なりすまし)
    UNKNOWN,           // 前にペアリングしたが、今は確認できなかった
};

struct ServerInfo {
    std::string ip, name;
    std::string id;                       // サーバー側の uniqueid。IP が変わっても同じ PC と分かる
    int httpsPort = DEFAULT_HTTPS_PORT;
    PairState pair = PairState::UNPAIRED;

    const std::string& key() const { return id.empty() ? ip : id; }
};

// 1 台を確認する。GameStream のサーバーなら true
bool probeServer(const std::string& ip, ServerInfo& out, const StopFlag& stop);

struct DiscoverResult {
    bool network = false;                 // 使えるネットワークがあったか
    std::vector<ServerInfo> servers;
};
DiscoverResult discoverServers(const StopFlag& stop);

// 以下は discoverServers の部品。アドレスはホストのバイト順
void mdnsQuery(std::vector<uint32_t>& found, int timeoutMs, const StopFlag& stop);
std::vector<uint32_t> subnetTargets(bool& network);
void scanHosts(const std::vector<uint32_t>& targets, int port, int timeoutMs,
               std::vector<uint32_t>& found, const StopFlag& stop);
std::string cleanName(const std::string& s);   // 画面に出せない文字を除く
