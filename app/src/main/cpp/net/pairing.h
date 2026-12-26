// SPDX-License-Identifier: GPL-3.0-only
// Sunshine とのペアリングと、ペアリング済みかの確認。
// 双方が PIN を知っていることと、証明書の持ち主であることを、両側で確かめる。
#pragma once
#include <string>
#include "net/discovery.h"
#include "net/identity.h"

enum class PairResult { OK, WRONG_PIN, BAD_SERVER, TIMEOUT, CANCELLED, FAILED };

std::string makePin();                    // 4 桁

// PC に PIN が入力されるまで (最長 5 分) 戻らない。OK のとき certDer にサーバー証明書 (DER) が入る
PairResult pairServer(const ServerInfo& server, const Identity& identity, const std::string& pin,
                      std::string& certDer, const StopFlag& stop);

// 保存してある証明書を使って、いまもペアリング済みかを確かめる
PairState checkPaired(const ServerInfo& server, const Identity& identity, const std::string& certDer,
                      const StopFlag& stop);

std::string toHex(const std::string& bytes);
std::string fromHex(const std::string& hex);      // 不正な文字があれば空
