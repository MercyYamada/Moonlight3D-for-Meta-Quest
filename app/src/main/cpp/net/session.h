// SPDX-License-Identifier: GPL-3.0-only
// 検索 → ペアリング → 接続 の流れ (Unity 版の MoonlightSession に相当)。
// 公開している関数は描画スレッドからだけ呼ぶ。通信は別スレッドで行い、結果は update() で受け取る。
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "net/discovery.h"
#include "net/identity.h"
#include "net/launch.h"
#include "settings.h"

struct ANativeWindow;

class Session {
public:
    enum State { IDLE, SEARCHING, PAIRING, CONNECTING, STREAMING, STOPPING };
    using PrepareVideo = std::function<ANativeWindow*(int w, int h)>;   // 映像の出力先を用意する。描画スレッドで呼ばれる

    Session(std::shared_ptr<Identity> identity, Settings& settings, PrepareVideo prepare)
        : identity_(std::move(identity)), settings_(settings), prepare_(std::move(prepare)) {}
    ~Session();                              // 通信の途中でも打ち切って終わる
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    void startUp();                          // 起動時に 1 回。前回の PC かペア済みの 1 台があれば自動でつなぐ
    void update();                           // 毎フレーム呼ぶ
    void search();
    void select(size_t index);               // 一覧から選ぶ。未ペアリングならペアリング、ペア済みなら接続
    void cancel();                           // ペアリングや接続の中止、接続中なら切断

    void reconnect();                        // 画質などの設定を変えた後、つながっていればつなぎ直す

    void suspend();                          // ヘッドセットを外したとき。つながっていれば切る
    void resume();                           // かぶり直したとき。suspend で切った接続を戻す

    State state() const { return state_; }
    const std::string& status() const { return status_; }
    const std::string& pin() const { return pin_; }                  // ペアリング中だけ入っている
    const std::vector<ServerInfo>& servers() const { return servers_; }
    const ServerInfo& current() const { return current_; }           // 接続中の相手
    const StreamConfig& config() const { return config_; }

private:
    void searchWith(bool autoConnect);
    void pair(size_t index);
    void connect(const ServerInfo& server, int attempts);
    void disconnect(const std::string& doneText, int waitMs = 0);
    std::string savedCert(const ServerInfo& s) const;
    void run(std::function<void()> work);    // 別スレッドで実行
    void post(std::function<void()> fn);     // 描画スレッドで実行してもらう

    std::shared_ptr<Identity> identity_;
    Settings& settings_;
    PrepareVideo prepare_;
    State state_ = IDLE;
    std::string status_, pin_;
    std::vector<ServerInfo> servers_;
    ServerInfo current_;
    StreamConfig config_;
    bool auto_ = false;                      // 起動直後の自動接続がまだ有効か
    bool wantResume_ = false;                // suspend で切ったので、戻ったらつなぎ直す
    bool suspended_ = false;

    StopFlag stop_{false};
    std::thread worker_;
    std::atomic<bool> working_{false};
    std::mutex mutex_;
    std::vector<std::function<void()>> queue_;
};
