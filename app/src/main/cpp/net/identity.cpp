// SPDX-License-Identifier: GPL-3.0-only
#include "net/identity.h"
#include "log.h"

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static void logSslError(const char* what) {
    char buf[256] = "";
    ERR_error_string_n(ERR_get_error(), buf, sizeof buf);
    ERR_clear_error();
    LOGE("identity: %s: %s", what, buf);
}

std::shared_ptr<Identity> Identity::loadOrCreate(const std::string& path) {
    auto id = std::make_shared<Identity>();
    if (id->read(path)) return id;

    id = std::make_shared<Identity>();
    if (!id->create() || !id->write(path)) return nullptr;
    // 書いた物を読み直して、次の起動でも同じ物が使えることを確かめる
    auto check = std::make_shared<Identity>();
    if (!check->read(path) || check->fingerprint() != id->fingerprint()) {
        LOGE("identity: 保存した鍵を読み直せません");
        return nullptr;
    }
    LOGI("identity: 鍵と証明書を新しく作りました");
    return id;
}

bool Identity::read(const std::string& path) {
    FILE* f = fopen(path.c_str(), "re");
    if (!f) {
        if (errno != ENOENT) LOGE("identity: 開けません: %s", strerror(errno));
        return false;
    }
    key_.reset(PEM_read_PrivateKey(f, nullptr, nullptr, nullptr));
    cert_.reset(key_ ? PEM_read_X509(f, nullptr, nullptr, nullptr) : nullptr);
    fclose(f);
    if (!key_ || !cert_) { logSslError("保存した鍵を読めないので作り直します"); return false; }
    return finish();
}

bool Identity::create() {
    key_.reset(EVP_RSA_gen(2048));
    if (!key_) { logSslError("鍵の生成"); return false; }

    cert_.reset(X509_new());
    X509* c = cert_.get();
    unsigned char serial[8];
    if (!c || RAND_bytes(serial, sizeof serial) != 1) { logSslError("証明書の準備"); return false; }
    serial[0] = (unsigned char)((serial[0] & 0x7F) | 0x40);          // 正の数で、長さを一定にする
    BIGNUM* bn = BN_bin2bn(serial, sizeof serial, nullptr);
    bool ok = bn && BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(c));
    BN_free(bn);

    X509_NAME* name = X509_get_subject_name(c);
    ok = ok && X509_set_version(c, X509_VERSION_3) == 1
            // 時計が少しずれた相手でも「まだ有効でない」と言われないよう、1日前から有効にする
            && X509_time_adj_ex(X509_getm_notBefore(c), -1, 0, nullptr)
            && X509_time_adj_ex(X509_getm_notAfter(c), 365 * 20, 0, nullptr)
            // 名前は本家 Moonlight と同じ
            && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                          (const unsigned char*)"NVIDIA GameStream Client", -1, -1, 0) == 1
            && X509_set_issuer_name(c, name) == 1
            && X509_set_pubkey(c, key_.get()) == 1
            && X509_sign(c, key_.get(), EVP_sha256()) > 0;
    if (!ok) { logSslError("証明書の作成"); return false; }
    created_ = true;
    return finish();
}

bool Identity::finish() {
    if (X509_check_private_key(cert_.get(), key_.get()) != 1) { logSslError("鍵と証明書が一致しません"); return false; }
    BIO* bio = BIO_new(BIO_s_mem());
    if (!bio) return false;
    bool ok = PEM_write_bio_X509(bio, cert_.get()) == 1;
    char* p = nullptr;
    long n = BIO_get_mem_data(bio, &p);
    if (ok && n > 0) certPem_.assign(p, (size_t)n);
    BIO_free(bio);
    return !certPem_.empty();
}

// 鍵と証明書を 1 つのファイルにまとめ、別名で書いてから置き換える (片方だけ新しくなることがない)
bool Identity::write(const std::string& path) const {
    const std::string tmp = path + ".tmp";
    unlink(tmp.c_str());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    FILE* f = fd >= 0 ? fdopen(fd, "w") : nullptr;
    if (!f) {
        LOGE("identity: 書けません: %s", strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    bool ok = PEM_write_PrivateKey(f, key_.get(), nullptr, nullptr, 0, nullptr, nullptr) == 1 &&
              PEM_write_X509(f, cert_.get()) == 1;
    ok = fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), path.c_str()) == 0) return true;
    LOGE("identity: 保存に失敗: %s", strerror(errno));
    unlink(tmp.c_str());
    return false;
}

std::vector<unsigned char> Identity::certSignature() const {
    const ASN1_BIT_STRING* sig = nullptr;
    X509_get0_signature(&sig, nullptr, cert_.get());
    if (!sig) return {};
    const unsigned char* p = ASN1_STRING_get0_data(sig);
    return std::vector<unsigned char>(p, p + ASN1_STRING_length(sig));
}

std::vector<unsigned char> Identity::sign(const void* data, size_t len) const {
    std::vector<unsigned char> out((size_t)EVP_PKEY_get_size(key_.get()));
    size_t n = out.size();
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestSignInit(ctx, nullptr, EVP_sha256(), nullptr, key_.get()) == 1 &&
              EVP_DigestSign(ctx, out.data(), &n, (const unsigned char*)data, len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) { logSslError("署名"); return {}; }
    out.resize(n);
    return out;
}

std::string Identity::fingerprint() const {
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (X509_digest(cert_.get(), EVP_sha256(), md, &n) != 1) return "";
    std::string s;
    char b[3];
    for (unsigned int i = 0; i < n; i++) { snprintf(b, sizeof b, "%02X", md[i]); s += b; }
    return s;
}
