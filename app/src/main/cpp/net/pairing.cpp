// SPDX-License-Identifier: GPL-3.0-only
#include "net/pairing.h"
#include "log.h"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <memory>

std::string toHex(const std::string& b) {
    static const char D[] = "0123456789abcdef";
    std::string o;
    o.reserve(b.size() * 2);
    for (unsigned char c : b) { o += D[c >> 4]; o += D[c & 15]; }
    return o;
}

std::string fromHex(const std::string& h) {
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
                               : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    if (h.size() % 2) return "";
    std::string o;
    o.reserve(h.size() / 2);
    for (size_t i = 0; i < h.size(); i += 2) {
        const int a = v(h[i]), b = v(h[i + 1]);
        if (a < 0 || b < 0) return "";
        o += (char)(a << 4 | b);
    }
    return o;
}

namespace {
using X509Ptr = std::unique_ptr<X509, decltype(&X509_free)>;

std::string randomBytes(size_t n) {
    std::string s(n, '\0');
    return RAND_bytes((unsigned char*)&s[0], (int)n) == 1 ? s : "";
}

std::string sha256(const std::string& s) {
    std::string o(SHA256_DIGEST_LENGTH, '\0');
    SHA256((const unsigned char*)s.data(), s.size(), (unsigned char*)&o[0]);
    return o;
}

// AES-128-ECB、パディングなし。長さは 16 の倍数であること。失敗したら空
std::string aesEcb(const std::string& key, const std::string& in, bool encrypt) {
    if (key.size() != 16 || in.empty() || in.size() % 16) return "";
    std::string out(in.size() + 16, '\0');
    int n = 0, m = 0;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    const bool ok = c &&
        EVP_CipherInit_ex(c, EVP_aes_128_ecb(), nullptr, (const unsigned char*)key.data(), nullptr, encrypt) == 1 &&
        EVP_CIPHER_CTX_set_padding(c, 0) == 1 &&
        EVP_CipherUpdate(c, (unsigned char*)&out[0], &n, (const unsigned char*)in.data(), (int)in.size()) == 1 &&
        EVP_CipherFinal_ex(c, (unsigned char*)&out[0] + n, &m) == 1;
    EVP_CIPHER_CTX_free(c);
    out.resize(ok ? (size_t)(n + m) : 0);
    return out;
}

bool same(const std::string& a, const std::string& b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

std::string certSignature(X509* cert) {
    const ASN1_BIT_STRING* sig = nullptr;
    X509_get0_signature(&sig, nullptr, cert);
    return sig ? std::string((const char*)ASN1_STRING_get0_data(sig), (size_t)ASN1_STRING_length(sig)) : "";
}

bool verifySignature(X509* cert, const std::string& data, const std::string& sig) {
    EVP_MD_CTX* c = EVP_MD_CTX_new();
    const bool ok = c && EVP_DigestVerifyInit(c, nullptr, EVP_sha256(), nullptr, X509_get0_pubkey(cert)) == 1 &&
        EVP_DigestVerify(c, (const unsigned char*)sig.data(), sig.size(),
                         (const unsigned char*)data.data(), data.size()) == 1;
    EVP_MD_CTX_free(c);
    return ok;
}
}  // namespace

std::string makePin() {
    unsigned int v = 0;
    do {
        if (RAND_bytes((unsigned char*)&v, sizeof v) != 1) return "";
    } while (v >= 4294960000u);                 // 10000 で割った余りに偏りが出ないように
    v %= 10000;
    std::string s = std::to_string(v);
    return std::string(4 - s.size(), '0') + s;
}

PairResult pairServer(const ServerInfo& server, const Identity& identity, const std::string& pin,
                      std::string& certDer, const StopFlag& stop) {
    // 途中の値から PIN や鍵を推測できるので、応答の中身はログに出さない
    auto failed = [&](const char* step) {
        if (stop) return PairResult::CANCELLED;
        LOGE("ペアリング失敗: %s", step);
        return PairResult::FAILED;
    };
    const std::string salt = randomBytes(16), challenge = randomBytes(16), secret = randomBytes(16);
    if (pin.size() != 4 || salt.empty() || challenge.empty() || secret.empty()) return failed("乱数");
    const std::string key = sha256(salt + pin).substr(0, 16);

    // 1. サーバー証明書をもらう。PC に PIN が入力されるまで応答は返ってこない
    std::string uid = CLIENT_UNIQUE_ID;
    HttpResponse r;
    for (int attempt = 0;; attempt++) {
        r = httpGet(server.ip, HTTP_PORT, "/pair?uniqueid=" + uid + "&devicename=MetaQuest&updatestate=1&phrase=getservercert&salt=" +
                    toHex(salt) + "&clientcert=" + toHex(identity.certPem()), 310000, stop);
        // 新しい Sunshine は、中断した前回の PIN 待ちが残っていると 409 を返す。別の ID ならすぐにやり直せる。
        // (最初から毎回別の ID にすると、古い Sunshine では中断した方へ PIN が渡ってしまう)
        if (!r.ok || xmlStatus(r.body) != 409 || attempt > 0) break;
        uid = std::string(CLIENT_UNIQUE_ID) + toHex(randomBytes(4));
    }
    if (!r.ok) return !stop && r.timedOut && r.error.find("受信") == 0 ? PairResult::TIMEOUT : failed("getservercert");
    if (xmlStatus(r.body) == 408) return PairResult::TIMEOUT;
    if (xmlTag(r.body, "paired") != "1") return failed("getservercert が断られました");
    const std::string pem = fromHex(xmlTag(r.body, "plaincert"));
    BIO* bio = BIO_new_mem_buf(pem.data(), (int)pem.size());
    X509Ptr cert(bio ? PEM_read_bio_X509(bio, nullptr, nullptr, nullptr) : nullptr, X509_free);
    BIO_free(bio);
    if (!cert) return failed("サーバー証明書を読めません");

    auto step = [&](const std::string& arg) {
        return httpGet(server.ip, HTTP_PORT, "/pair?uniqueid=" + uid + "&devicename=MetaQuest&updatestate=1&" + arg, 10000, stop);
    };

    // 2. こちらの乱数を送り、サーバーのハッシュ (32 バイト) と乱数 (16 バイト) を受け取る
    r = step("clientchallenge=" + toHex(aesEcb(key, challenge, true)));
    if (!r.ok || xmlTag(r.body, "paired") != "1") return failed("clientchallenge");
    const std::string resp = aesEcb(key, fromHex(xmlTag(r.body, "challengeresponse")), false);
    if (resp.size() < 48) return failed("challengeresponse の長さ");
    const std::string serverHash = resp.substr(0, 32), serverChallenge = resp.substr(32, 16);

    // 3. こちらのハッシュを送り、サーバーの秘密の値と署名を受け取る
    const auto cs = identity.certSignature();
    r = step("serverchallengeresp=" +
             toHex(aesEcb(key, sha256(serverChallenge + std::string(cs.begin(), cs.end()) + secret), true)));
    if (!r.ok || xmlTag(r.body, "paired") != "1") return failed("serverchallengeresp");
    const std::string ps = fromHex(xmlTag(r.body, "pairingsecret"));
    if (ps.size() <= 16) return failed("pairingsecret の長さ");
    const std::string serverSecret = ps.substr(0, 16);

    // 4. 相手の確認。証明書の持ち主か (署名) と、同じ PIN を知っているか (ハッシュ)
    if (!verifySignature(cert.get(), serverSecret, ps.substr(16))) {
        LOGE("ペアリング中止: サーバーの署名が証明書と合いません");
        return PairResult::BAD_SERVER;
    }
    if (!same(serverHash, sha256(challenge + certSignature(cert.get()) + serverSecret))) {
        LOGW("ペアリング中止: PIN が違います");
        return PairResult::WRONG_PIN;
    }

    // 5. こちらの秘密の値と署名を送る
    const auto sig = identity.sign(secret.data(), secret.size());
    if (sig.empty()) return failed("署名");
    r = step("clientpairingsecret=" + toHex(secret + std::string(sig.begin(), sig.end())));
    if (!r.ok || xmlTag(r.body, "paired") != "1") return failed("clientpairingsecret");

    // 6. 受け取った証明書で HTTPS をつなぎ、登録されたことを確かめる
    unsigned char* der = nullptr;
    const int n = i2d_X509(cert.get(), &der);
    if (n <= 0) return failed("証明書の変換");
    std::string d((const char*)der, (size_t)n);
    OPENSSL_free(der);
    r = httpsGet(server.ip, server.httpsPort, "/pair?uniqueid=" + uid + "&devicename=MetaQuest&updatestate=1&phrase=pairchallenge",
                 10000, stop, identity, d);
    if (r.certMismatch) return PairResult::BAD_SERVER;
    if (!r.ok || xmlTag(r.body, "paired") != "1") return failed("pairchallenge");
    certDer = d;
    LOGI("ペアリング成功");
    return PairResult::OK;
}

PairState checkPaired(const ServerInfo& server, const Identity& identity, const std::string& certDer,
                      const StopFlag& stop) {
    if (certDer.empty()) return PairState::UNPAIRED;
    HttpResponse r = httpsGet(server.ip, server.httpsPort, "/serverinfo?uniqueid=" CLIENT_UNIQUE_ID, 3000, stop,
                              identity, certDer);
    if (r.certMismatch) return PairState::CERT_CHANGED;
    if (!r.ok) return PairState::UNKNOWN;
    return xmlTag(r.body, "PairStatus") == "1" ? PairState::PAIRED : PairState::UNPAIRED;   // PC 側で登録を消すと 401
}
