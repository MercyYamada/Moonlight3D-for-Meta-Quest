// SPDX-License-Identifier: GPL-3.0-only
#include "net/session.h"
#include "log.h"
#include "net/pairing.h"
#include "stream/stream.h"

#include <algorithm>
#include <chrono>

// 設定ファイルのキー。id はネットワークから来た文字列なので、使える文字だけにする
static std::string certKey(const ServerInfo& s) {
    std::string k = "server_cert.";
    for (char c : s.key())
        k += (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' ? c : '_';
    return k;
}

static void sleepUnless(const StopFlag& stop, int ms) {
    for (; ms > 0 && !stop; ms -= 50) std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

Session::~Session() {
    stop_ = true;
    while (working_) {                           // 接続処理は、中止の合図を出し続けて早く終わらせる
        stream::interrupt();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (worker_.joinable()) worker_.join();
    stream::stop();
}

void Session::run(std::function<void()> work) {
    if (worker_.joinable()) worker_.join();      // 前の処理が終わってからだけ呼ぶ
    stop_ = false;
    working_ = true;
    worker_ = std::thread([this, work = std::move(work)] { work(); working_ = false; });
}

void Session::post(std::function<void()> fn) {
    std::lock_guard<std::mutex> l(mutex_);
    queue_.push_back(std::move(fn));
}

std::string Session::savedCert(const ServerInfo& s) const { return fromHex(settings_.get(certKey(s))); }

void Session::update() {
    std::vector<std::function<void()>> q;
    {
        std::lock_guard<std::mutex> l(mutex_);
        q.swap(queue_);
    }
    for (auto& f : q) f();

    if (state_ == CONNECTING && stop_) stream::interrupt();
    std::string why;
    if (state_ == STREAMING && stream::ended(why)) disconnect(why);
    if (state_ == IDLE && wantResume_ && !suspended_) {
        wantResume_ = false;
        connect(current_, 8);                    // スリープ明けは Wi-Fi が戻るまで少しかかる
    }
}

// ---------------------------------------------------------------- 検索
void Session::startUp() {
    auto_ = true;
    const std::string ip = settings_.get("last_ip"), id = settings_.get("last_id");
    if (ip.empty()) { searchWith(true); return; }
    state_ = SEARCHING;
    status_ = "前回の PC を確認中...";
    run([this, ident = identity_, ip, id, saved = settings_] {
        ServerInfo s;
        const bool ok = probeServer(ip, s, stop_) && s.key() == id;
        if (ok) s.pair = checkPaired(s, *ident, fromHex(saved.get(certKey(s))), stop_);
        post([this, ok, s] {
            state_ = IDLE;
            if (!auto_) { status_ = "中止しました"; return; }
            if (ok && s.pair == PairState::PAIRED) {
                servers_ = {s};
                connect(s, 3);
            } else {
                searchWith(true);
            }
        });
    });
}

void Session::search() {
    if (state_ != IDLE) return;
    auto_ = false;
    searchWith(false);
}

void Session::searchWith(bool autoConnect) {
    state_ = SEARCHING;
    status_ = "サーバーを検索中...";
    run([this, id = identity_, saved = settings_, autoConnect] {     // saved は設定の写し
        DiscoverResult r = discoverServers(stop_);
        for (auto& s : r.servers) s.pair = checkPaired(s, *id, fromHex(saved.get(certKey(s))), stop_);
        post([this, r = std::move(r), autoConnect] {
            state_ = IDLE;
            servers_ = r.servers;
            if (!r.network) status_ = "ネットワークにつながっていません";
            else if (servers_.empty()) status_ = "見つかりません。[検索] で再試行";
            else status_ = std::to_string(servers_.size()) + " 台見つかりました";
            if (!autoConnect || !auto_) return;
            // 前回の PC (IP が変わっていてもよい) か、ペア済みが 1 台だけならそれにつなぐ
            const std::string last = settings_.get("last_id");
            const ServerInfo* pick = nullptr;
            int paired = 0;
            for (const auto& s : servers_) {
                if (s.pair != PairState::PAIRED) continue;
                paired++;
                if (!pick || s.key() == last) pick = &s;
            }
            if (pick && (paired == 1 || pick->key() == last)) { const ServerInfo s = *pick; connect(s, 3); }
        });
    });
}

void Session::select(size_t index) {
    if (state_ != IDLE || index >= servers_.size()) return;
    auto_ = false;
    switch (servers_[index].pair) {
        case PairState::PAIRED:  { const ServerInfo s = servers_[index]; connect(s, 3); break; }
        case PairState::UNKNOWN: status_ = "確認できませんでした。[検索] で再試行"; break;
        default: pair(index); break;
    }
}

// ---------------------------------------------------------------- ペアリング
void Session::pair(size_t index) {
    const std::string pin = makePin();
    if (pin.empty()) { status_ = "PIN を作れませんでした"; return; }
    pin_ = pin;
    state_ = PAIRING;
    status_ = servers_[index].name + " とペアリング中";
    run([this, id = identity_, server = servers_[index], pin] {
        std::string cert;
        const PairResult res = pairServer(server, *id, pin, cert, stop_);
        post([this, server, res, cert] {
            state_ = IDLE;
            pin_.clear();
            switch (res) {
                case PairResult::OK:
                    settings_.set(certKey(server), toHex(cert));
                    status_ = settings_.save() ? "ペアリングしました" : "ペアリングしましたが、保存に失敗しました";
                    for (auto& s : servers_) if (s.key() == server.key()) s.pair = PairState::PAIRED;
                    if (!suspended_) connect(server, 3);
                    break;
                case PairResult::WRONG_PIN:  status_ = "PIN が違います。もう一度選んでください"; break;
                case PairResult::BAD_SERVER: status_ = "相手を確認できないため中止しました"; break;
                case PairResult::TIMEOUT:    status_ = "時間切れです。もう一度選んでください"; break;
                case PairResult::CANCELLED:  status_ = "ペアリングを中止しました"; break;
                case PairResult::FAILED:     status_ = "ペアリングに失敗しました。もう一度選んでください"; break;
            }
        });
    });
}

// ---------------------------------------------------------------- 接続と切断
void Session::connect(const ServerInfo& server, int attempts) {
    config_.width  = std::clamp(settings_.getInt("stream_w", 1920), 320, 4096) & ~1;
    config_.height = std::clamp(settings_.getInt("stream_h", 1080), 240, 4096) & ~1;
    config_.fps    = std::clamp(settings_.getInt("stream_fps", 60), 10, 120);
    config_.kbps   = std::clamp(settings_.getInt("stream_kbps", 10000), 500, 150000);
    current_ = server;
    ANativeWindow* window = prepare_(config_.width, config_.height);
    if (!window) { status_ = "映像の表示先を作れません (Logcat を確認)"; return; }

    state_ = CONNECTING;
    status_ = server.name + " に接続中...";
    run([this, id = identity_, cert = savedCert(server), server, cfg = config_, window, attempts] {
        LaunchResult lr = LaunchResult::UNREACHABLE;
        std::string msg;
        bool ok = false;
        for (int i = 0; i < attempts && !stop_; i++) {
            if (i > 0) {
                post([this, name = server.name, i, attempts] {
                    if (state_ == CONNECTING && !stop_)
                        status_ = name + " に接続中... (" + std::to_string(i + 1) + "/" + std::to_string(attempts) + ")";
                });
                sleepUnless(stop_, 1500);
                if (stop_) break;
            }
            LaunchInfo info;
            msg.clear();
            lr = launchStream(server, *id, cert, cfg, info, msg, stop_);
            if (lr == LaunchResult::NOT_PAIRED || lr == LaunchResult::CERT_CHANGED) break;   // 何度やっても同じ
            if (lr != LaunchResult::OK || stop_) continue;
            ok = stream::start(server.ip, info, cfg, window, msg);
            if (ok) break;
        }
        if (ok && stop_) { stream::stop(); ok = false; }          // つながった直後に中止された
        post([this, ok, lr, msg, server, cancelled = stop_.load()] {
            state_ = IDLE;
            if (ok) {
                state_ = STREAMING;
                status_ = server.name + " につながっています";
                settings_.set("last_ip", server.ip);
                settings_.set("last_id", server.key());
                settings_.save();
                if (suspended_) { wantResume_ = true; disconnect("一時停止中"); }
                return;
            }
            auto mark = [&](PairState p) { for (auto& s : servers_) if (s.key() == server.key()) s.pair = p; };
            if (cancelled) status_ = "接続を中止しました";
            else if (lr == LaunchResult::NOT_PAIRED) { mark(PairState::UNPAIRED); status_ = "PC 側で登録が消えています。もう一度ペアリングしてください"; }
            else if (lr == LaunchResult::CERT_CHANGED) { mark(PairState::CERT_CHANGED); status_ = "PC の証明書が変わっています"; }
            else if (lr == LaunchResult::UNREACHABLE) status_ = "PC から応答がありません";
            else if (lr == LaunchResult::REJECTED) status_ = "PC に断られました: " + msg;
            else status_ = msg;
        });
    });
}

void Session::disconnect(const std::string& doneText, int waitMs) {
    state_ = STOPPING;
    status_ = "切断中...";
    run([this, doneText, waitMs] {
        stream::stop();
        sleepUnless(stop_, waitMs);
        post([this, doneText] { state_ = IDLE; status_ = doneText; });
    });
}

void Session::cancel() {
    auto_ = false;
    wantResume_ = false;
    if (state_ == STREAMING) { disconnect("切断しました"); return; }
    if (state_ != PAIRING && state_ != CONNECTING && state_ != SEARCHING) return;
    stop_ = true;                                // 結果は update() で届く
    status_ = "中止しています...";
}

void Session::reconnect() {
    if (state_ != STREAMING) return;             // つながっていなければ、次の接続から新しい設定になる
    wantResume_ = true;
    disconnect("つなぎ直しています...", 500);     // PC 側が片付け終わるのを少し待つ
}

void Session::suspend() {
    if (suspended_) return;
    suspended_ = true;
    if (state_ == STREAMING) { wantResume_ = true; disconnect("一時停止中"); }
    else if (state_ == CONNECTING && !stop_) { wantResume_ = true; stop_ = true; }
}

void Session::resume() { suspended_ = false; }    // つなぎ直しは update() で行う
