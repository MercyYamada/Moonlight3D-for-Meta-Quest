// SPDX-License-Identifier: GPL-3.0-only
// この端末の RSA 2048 秘密鍵と自己署名証明書。
// 初回起動時に端末内で作り、アプリの内部領域に保存する。秘密鍵はログにも画面にも出さない。
#pragma once
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <memory>
#include <string>
#include <vector>

class Identity {
public:
    // path のファイルを読む。無いか壊れていれば作り直して保存する。失敗したら nullptr。
    // 鍵の生成に時間がかかることがあるので、描画スレッドからは呼ばない
    static std::shared_ptr<Identity> loadOrCreate(const std::string& path);

    X509* cert() const { return cert_.get(); }
    EVP_PKEY* key() const { return key_.get(); }
    const std::string& certPem() const { return certPem_; }        // ペアリングでは、この文字列そのものを hex にして送る
    std::vector<unsigned char> certSignature() const;               // 証明書の署名部
    std::vector<unsigned char> sign(const void* data, size_t len) const;   // RSA-SHA256。失敗したら空
    std::string fingerprint() const;                                // 証明書の SHA-256 (大文字 hex 64 文字)
    bool created() const { return created_; }                       // 今回新しく作ったか

private:
    struct KeyFree  { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };
    struct X509Free { void operator()(X509* p) const { X509_free(p); } };

    bool read(const std::string& path);
    bool create();
    bool write(const std::string& path) const;
    bool finish();       // 鍵と証明書の対応を確かめ、PEM を作る

    std::unique_ptr<EVP_PKEY, KeyFree> key_;
    std::unique_ptr<X509, X509Free> cert_;
    std::string certPem_;
    bool created_ = false;
};
