// SPDX-License-Identifier: GPL-3.0-only
#include "net/discovery.h"
#include "log.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

static std::string ipString(uint32_t ip) {
    in_addr a; a.s_addr = htonl(ip);
    char b[INET_ADDRSTRLEN] = "";
    inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
}

static void addUnique(std::vector<uint32_t>& v, uint32_t ip) {
    if (std::find(v.begin(), v.end(), ip) == v.end()) v.push_back(ip);
}

// JNI の NewStringUTF は不正な UTF-8 や 4 バイト文字を渡すと落ちることがある。
// 名前はネットワークから来るので、制御文字とあわせて '?' に置き換える
std::string cleanName(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        const auto c = (unsigned char)s[i];
        if (c >= 0x20 && c < 0x7F) { o += (char)c; i++; continue; }
        const size_t n = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 1;
        bool ok = n > 1 && i + n <= s.size();
        for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
        if (ok && n == 3) {
            const auto c1 = (unsigned char)s[i + 1];
            if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0)) ok = false;
        }
        if (ok && n <= 3) o.append(s, i, n); else o += '?';
        i += ok ? n : 1;
    }
    return o;
}

// ---------------------------------------------------------------- mDNS
// _nvstream._tcp.local の PTR を問い合わせ、応答元の IP を集める。
// 送信元ポートを 5353 以外にすると応答がこちらへ直接返るので、マルチキャスト受信の許可が要らない
void mdnsQuery(std::vector<uint32_t>& found, int timeoutMs, const StopFlag& stop) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    static const unsigned char Q[] = {
        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
        9, '_', 'n', 'v', 's', 't', 'r', 'e', 'a', 'm', 4, '_', 't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0,
        0, 12,          // PTR
        0x80, 1};       // IN + 直接の応答を希望
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(5353);
    inet_pton(AF_INET, "224.0.0.251", &dst.sin_addr);
    const long end = nowMs() + timeoutMs;
    for (int i = 0; i < 2; i++)
        if (sendto(fd, Q, sizeof Q, 0, (sockaddr*)&dst, sizeof dst) < 0) LOGW("mDNS 送信: %s", strerror(errno));
    while (waitFd(fd, POLLIN, end, stop)) {
        unsigned char b[1500];
        sockaddr_in src{};
        socklen_t sl = sizeof src;
        ssize_t n = recvfrom(fd, b, sizeof b, 0, (sockaddr*)&src, &sl);
        if (n < 0 && errno != EAGAIN && errno != EINTR) break;
        if (n < 12 || !(b[2] & 0x80) || !(b[6] | b[7])) continue;       // 応答で、回答が 1 件以上あるものだけ
        LOGP("mDNS 応答: %s", ipString(ntohl(src.sin_addr.s_addr)).c_str());
        if (found.size() < 32) addUnique(found, ntohl(src.sin_addr.s_addr));
    }
    close(fd);
}

// ---------------------------------------------------------------- サブネットの総当たり
std::vector<uint32_t> subnetTargets(bool& network) {
    std::vector<uint32_t> t;
    network = false;
    ifaddrs* ifs = nullptr;
    if (getifaddrs(&ifs) != 0) { LOGE("getifaddrs: %s", strerror(errno)); return t; }
    for (ifaddrs* a = ifs; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_netmask) continue;
        if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK)) continue;
        network = true;
        const uint32_t self = ntohl(((sockaddr_in*)a->ifa_addr)->sin_addr.s_addr);
        uint32_t mask = ntohl(((sockaddr_in*)a->ifa_netmask)->sin_addr.s_addr);
        if (mask < 0xFFFFFC00u) mask = 0xFFFFFF00u;                    // /22 より広ければ自分の /24 だけ
        const uint32_t net = self & mask, bcast = net | ~mask;
        LOGP("検索範囲: %s %s/%d", a->ifa_name, ipString(net).c_str(), __builtin_popcount(mask));
        for (uint32_t h = net + 1; h < bcast && t.size() < 2048; h++)
            if (h != self) addUnique(t, h);
    }
    freeifaddrs(ifs);
    return t;
}

void scanHosts(const std::vector<uint32_t>& targets, int port, int timeoutMs,
               std::vector<uint32_t>& found, const StopFlag& stop) {
    constexpr size_t BATCH = 128;                                      // 同時に開くソケット数を抑える
    for (size_t base = 0; base < targets.size() && !stop; base += BATCH) {
        std::vector<pollfd> fds;
        std::vector<uint32_t> ips;
        for (size_t i = base; i < std::min(base + BATCH, targets.size()); i++) {
            int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            if (s < 0) continue;
            sockaddr_in sa{};
            sa.sin_family = AF_INET;
            sa.sin_port = htons((uint16_t)port);
            sa.sin_addr.s_addr = htonl(targets[i]);
            if (connect(s, (sockaddr*)&sa, sizeof sa) == 0) {
                addUnique(found, targets[i]);
                close(s);
            } else if (errno == EINPROGRESS || errno == EINTR) {
                fds.push_back({s, POLLOUT, 0});
                ips.push_back(targets[i]);
            } else {
                close(s);
            }
        }
        const long end = nowMs() + timeoutMs;
        size_t pending = fds.size();
        while (pending > 0 && !stop) {
            const long rem = end - nowMs();
            if (rem <= 0) break;
            int r = poll(fds.data(), fds.size(), (int)std::min(rem, 100L));
            if (r < 0 && errno != EINTR) break;
            if (r <= 0) continue;
            for (size_t i = 0; i < fds.size(); i++) {
                if (fds[i].fd < 0 || !fds[i].revents) continue;
                int err = 0; socklen_t el = sizeof err;
                getsockopt(fds[i].fd, SOL_SOCKET, SO_ERROR, &err, &el);
                if (err == 0 && (fds[i].revents & POLLOUT)) addUnique(found, ips[i]);
                close(fds[i].fd);
                fds[i].fd = -1;                                        // poll は負の fd を無視する
                pending--;
            }
        }
        for (auto& f : fds) if (f.fd >= 0) close(f.fd);
    }
}

// ---------------------------------------------------------------- 確認
bool probeServer(const std::string& ip, ServerInfo& out, const StopFlag& stop) {
    HttpResponse r = httpGet(ip, HTTP_PORT, "/serverinfo?uniqueid=" CLIENT_UNIQUE_ID, 3000, stop);
    if (!r.ok || r.status != 200 || xmlTag(r.body, "appversion").empty()) return false;
    out = ServerInfo{};
    out.ip = ip;
    out.name = cleanName(xmlTag(r.body, "hostname"));
    if (out.name.empty()) out.name = ip;
    out.id = cleanName(xmlTag(r.body, "uniqueid"));
    const int p = atoi(xmlTag(r.body, "HttpsPort").c_str());
    if (p > 0 && p < 65536) out.httpsPort = p;
    LOGP("サーバー発見: %s (%s) https=%d", ip.c_str(), out.name.c_str(), out.httpsPort);
    return true;
}

DiscoverResult discoverServers(const StopFlag& stop) {
    DiscoverResult res;
    const std::vector<uint32_t> targets = subnetTargets(res.network);
    if (!res.network) return res;
    std::vector<uint32_t> cand;
    mdnsQuery(cand, 750, stop);
    scanHosts(targets, HTTP_PORT, 750, cand, stop);
    LOGI("候補 %zu 台", cand.size());
    for (uint32_t ip : cand) {
        if (stop) break;
        ServerInfo s;
        if (!probeServer(ipString(ip), s, stop)) continue;
        // 有線と無線の両方でつながっている PC は 2 回見つかる。最初の 1 つだけ残す
        bool dup = !s.id.empty() && std::any_of(res.servers.begin(), res.servers.end(),
                                                [&](const ServerInfo& o) { return o.id == s.id; });
        if (!dup) res.servers.push_back(s);
    }
    std::sort(res.servers.begin(), res.servers.end(),
              [](const ServerInfo& a, const ServerInfo& b) { return a.name != b.name ? a.name < b.name : a.ip < b.ip; });
    return res;
}
