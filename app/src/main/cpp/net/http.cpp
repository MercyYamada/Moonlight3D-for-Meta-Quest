// SPDX-License-Identifier: GPL-3.0-only
#include "net/http.h"
#include "net/identity.h"
#include "log.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>

long nowMs() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

bool waitFd(int fd, short events, long deadline, const StopFlag& stop) {
    while (!stop) {
        long rem = deadline - nowMs();
        if (rem <= 0) { errno = ETIMEDOUT; return false; }
        pollfd p{fd, events, 0};
        int r = poll(&p, 1, (int)std::min(rem, 100L));
        if (r > 0) return true;
        if (r < 0 && errno != EINTR) return false;
    }
    errno = ECANCELED;
    return false;
}

namespace {
struct Socket {
    int fd = -1;
    ~Socket() { if (fd >= 0) close(fd); }
};

bool connectTo(int fd, const sockaddr_in& sa, long deadline, const StopFlag& stop) {
    if (connect(fd, (const sockaddr*)&sa, sizeof sa) == 0) return true;
    if (errno != EINPROGRESS && errno != EINTR) return false;
    if (!waitFd(fd, POLLOUT, deadline, stop)) return false;
    int err = 0; socklen_t len = sizeof err;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) return false;
    errno = err;
    return err == 0;
}

// ヘッダー部から Content-Length を読む。無ければ -1
long contentLength(const std::string& head) {
    size_t p = 0;
    while ((p = head.find("\r\n", p)) != std::string::npos) {
        p += 2;
        if (strncasecmp(head.c_str() + p, "Content-Length:", 15) == 0) return strtol(head.c_str() + p + 15, nullptr, 10);
    }
    return -1;
}
struct CertPin { const std::string* der; bool mismatch = false; };

// 認証局ではなく「ペアリングのときに受け取った証明書と同じか」だけで相手を判断する
int verifyPinned(X509_STORE_CTX* ctx, void* arg) {
    auto* pin = (CertPin*)arg;
    unsigned char* der = nullptr;
    X509* cert = X509_STORE_CTX_get0_cert(ctx);
    const int n = cert ? i2d_X509(cert, &der) : -1;
    const bool same = n > 0 && (size_t)n == pin->der->size() && memcmp(der, pin->der->data(), (size_t)n) == 0;
    OPENSSL_free(der);
    pin->mismatch = !same;
    X509_STORE_CTX_set_error(ctx, same ? X509_V_OK : X509_V_ERR_CERT_REJECTED);
    return same;
}

struct Tls {
    SSL_CTX* ctx = nullptr;
    SSL* ssl = nullptr;
    ~Tls() { SSL_free(ssl); SSL_CTX_free(ctx); }

    bool open(int fd, const Identity& id, CertPin& pin) {
        ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return false;
        SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
        SSL_CTX_set_options(ctx, SSL_OP_IGNORE_UNEXPECTED_EOF);
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
        SSL_CTX_set_cert_verify_callback(ctx, verifyPinned, &pin);
        if (SSL_CTX_use_certificate(ctx, id.cert()) != 1 || SSL_CTX_use_PrivateKey(ctx, id.key()) != 1) return false;
        ssl = SSL_new(ctx);
        return ssl && SSL_set_fd(ssl, fd) == 1;
    }

    // op を、終わるか失敗するまで待ちながら繰り返す。戻り値は op の戻り値 (<= 0 なら終了か失敗)
    template <class F> int drive(int fd, long deadline, const StopFlag& stop, F op, bool& eof) {
        eof = false;
        for (;;) {
            ERR_clear_error();
            errno = 0;
            const int r = op();
            if (r > 0) return r;
            const int e = SSL_get_error(ssl, r);
            if (e == SSL_ERROR_ZERO_RETURN) { eof = true; return 0; }
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                if (!waitFd(fd, e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT, deadline, stop)) return -1;
                continue;
            }
            if (e == SSL_ERROR_SYSCALL && errno == EINTR) continue;
            if (errno == 0) errno = ECONNABORTED;
            return -1;
        }
    }
};

HttpResponse request(const std::string& ip, int port, const std::string& path, int timeoutMs, const StopFlag& stop,
                     const Identity* identity, const std::string* serverCertDer) {
    const std::string shown = std::string(identity ? "https " : "http ") +
                              (LOG_PRIVATE ? ip + ":" + std::to_string(port) : "") + path.substr(0, path.find('?'));
    HttpResponse r;
    auto fail = [&](const char* what) {
        const int e = errno;
        r.timedOut = e == ETIMEDOUT;
        r.error = std::string(what) + ": " + strerror(e);
        if (!stop) LOGW("%s: %s", shown.c_str(), r.error.c_str());
        return r;
    };

    const long deadline = nowMs() + timeoutMs;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &sa.sin_addr) != 1) { errno = EINVAL; return fail("アドレス"); }

    Socket s;
    s.fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (s.fd < 0) return fail("socket");
    if (!connectTo(s.fd, sa, deadline, stop)) return fail("接続");

    Tls tls;
    CertPin pin{serverCertDer};
    bool eof = false;
    if (identity) {
        if (!tls.open(s.fd, *identity, pin)) { errno = EIO; return fail("TLS の準備"); }
        if (tls.drive(s.fd, deadline, stop, [&] { return SSL_connect(tls.ssl); }, eof) <= 0) {
            r.certMismatch = pin.mismatch;
            return fail(pin.mismatch ? "サーバー証明書が保存した物と違います" : "TLS 接続");
        }
    }

    const std::string req = "GET " + path + " HTTP/1.0\r\nHost: " + ip + ":" + std::to_string(port) +
                            "\r\nConnection: close\r\n\r\n";
    if (identity) {
        if (tls.drive(s.fd, deadline, stop, [&] { return SSL_write(tls.ssl, req.data(), (int)req.size()); }, eof) <= 0)
            return fail("送信");
    } else {
        for (size_t sent = 0; sent < req.size();) {
            ssize_t n = send(s.fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
            if (n > 0) { sent += (size_t)n; continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno != EAGAIN) return fail("送信");
            if (!waitFd(s.fd, POLLOUT, deadline, stop)) return fail("送信");
        }
    }

    std::string data;
    size_t bodyAt = std::string::npos;
    long bodyLen = -1;
    char buf[4096];
    for (;;) {
        ssize_t n;
        if (identity) {
            n = tls.drive(s.fd, deadline, stop, [&] { return SSL_read(tls.ssl, buf, sizeof buf); }, eof);
            if (n <= 0 && !eof) return fail("受信");
        } else {
            if (!waitFd(s.fd, POLLIN, deadline, stop)) return fail("受信");
            n = recv(s.fd, buf, sizeof buf, 0);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n < 0) return fail("受信");
        }
        if (n == 0) break;
        data.append(buf, (size_t)n);
        if (data.size() > (1u << 20)) { errno = EMSGSIZE; return fail("受信"); }
        if (bodyAt == std::string::npos) {
            size_t h = data.find("\r\n\r\n");
            if (h != std::string::npos) { bodyAt = h + 4; bodyLen = contentLength(data.substr(0, h)); }
        }
        if (bodyAt != std::string::npos && bodyLen >= 0 && data.size() - bodyAt >= (size_t)bodyLen) break;
    }
    if (bodyAt == std::string::npos || data.compare(0, 5, "HTTP/") != 0 ||
        (bodyLen >= 0 && data.size() - bodyAt < (size_t)bodyLen)) {
        errno = EPROTO;
        return fail("応答");
    }
    size_t sp = data.find(' ');
    r.status = sp < bodyAt ? atoi(data.c_str() + sp + 1) : 0;
    r.body = data.substr(bodyAt, bodyLen >= 0 ? (size_t)bodyLen : std::string::npos);
    r.ok = true;
    LOGI("%s -> %d (%zu bytes)", shown.c_str(), r.status, r.body.size());
    return r;
}
}  // namespace

HttpResponse httpGet(const std::string& ip, int port, const std::string& path, int timeoutMs, const StopFlag& stop) {
    return request(ip, port, path, timeoutMs, stop, nullptr, nullptr);
}

HttpResponse httpsGet(const std::string& ip, int port, const std::string& path, int timeoutMs, const StopFlag& stop,
                      const Identity& identity, const std::string& serverCertDer) {
    return request(ip, port, path, timeoutMs, stop, &identity, &serverCertDer);
}

int xmlStatus(const std::string& xml) {
    static const std::string KEY = "status_code=\"";
    const size_t p = xml.find(KEY);
    return p == std::string::npos ? -1 : atoi(xml.c_str() + p + KEY.size());
}

std::string xmlTag(const std::string& xml, const std::string& tag) {
    const std::string open = "<" + tag + ">", close = "</" + tag + ">";
    size_t a = xml.find(open);
    if (a == std::string::npos) return "";
    a += open.size();
    size_t b = xml.find(close, a);
    if (b == std::string::npos) return "";
    std::string v = xml.substr(a, b - a);
    static const char* ENT[][2] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
    for (auto& e : ENT)
        for (size_t p = 0; (p = v.find(e[0], p)) != std::string::npos; p += 1) v.replace(p, strlen(e[0]), e[1]);
    return v;
}
