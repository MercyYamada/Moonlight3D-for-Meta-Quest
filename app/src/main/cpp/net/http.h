// SPDX-License-Identifier: GPL-3.0-only
// 小さな HTTP / HTTPS クライアント。IPv4 アドレス指定の GET だけ。
// 待っている間も stop を見ているので、別スレッドから stop を立てればすぐ (約0.1秒以内に) 戻る。
#pragma once
#include <atomic>
#include <poll.h>
#include <string>

class Identity;

using StopFlag = std::atomic<bool>;

struct HttpResponse {
    bool ok = false;          // 応答を最後まで受け取れたか (status が 200 とは限らない)
    int status = 0;
    std::string body;
    std::string error;        // ok = false のときの理由
    bool timedOut = false;
    bool certMismatch = false;   // HTTPS: サーバー証明書が保存した物と違った (何も送らずに切った)
};

long nowMs();

// fd が events の状態になるまで待つ。期限切れか stop なら false
bool waitFd(int fd, short events, long deadlineMs, const StopFlag& stop);

// ログには ? より後ろを出さない (鍵や PIN 由来の値が入るため)
HttpResponse httpGet(const std::string& ip, int port, const std::string& path, int timeoutMs, const StopFlag& stop);

// クライアント証明書付きの HTTPS。相手の証明書が serverCertDer と完全に同じでなければ通信しない
HttpResponse httpsGet(const std::string& ip, int port, const std::string& path, int timeoutMs, const StopFlag& stop,
                      const Identity& identity, const std::string& serverCertDer);

// 先頭の要素の属性 status_code。無ければ -1
int xmlStatus(const std::string& xml);
// <tag>値</tag> を取り出す。無ければ空
std::string xmlTag(const std::string& xml, const std::string& tag);
