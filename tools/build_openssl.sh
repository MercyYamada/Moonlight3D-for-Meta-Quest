#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
# OpenSSL を Android (arm64-v8a) 用の静的ライブラリとして作り、app の third_party/openssl に置く。
# Linux か WSL で、このリポジトリの一番上のフォルダから実行する (Linux 版の NDK が必要):
#   tools/build_openssl.sh <NDK のフォルダ> [OpenSSL の版]
set -euo pipefail

NDK="${1:?usage: tools/build_openssl.sh <Linux NDK path> [version]}"
VER="${2:-3.5.10}"
API=24
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/app/src/main/cpp/third_party/openssl"
WORK="$ROOT/openssl-build-work"
BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
[ -d "$BIN" ] || { echo "NDK (Linux) not found: $NDK"; exit 1; }

mkdir -p "$WORK"
cd "$WORK"
[ -d "openssl-$VER" ] || git -c advice.detachedHead=false clone --depth 1 --branch "openssl-$VER" \
    https://github.com/openssl/openssl.git "openssl-$VER"
cd "openssl-$VER"
export ANDROID_NDK_ROOT="$NDK" PATH="$BIN:$PATH"
make distclean >/dev/null 2>&1 || true
./Configure android-arm64 -D__ANDROID_API__=$API no-shared no-tests no-docs \
    --prefix="$WORK/install-$VER" --openssldir="$WORK/install-$VER/ssl"
make -j"$(nproc)"
make install_sw

rm -rf "$DEST"
mkdir -p "$DEST/include" "$DEST/lib/arm64-v8a"
cp -r "$WORK/install-$VER/include/openssl" "$DEST/include/"
cp "$WORK/install-$VER/lib/libssl.a" "$WORK/install-$VER/lib/libcrypto.a" "$DEST/lib/arm64-v8a/"
echo "OK: OpenSSL $VER -> $DEST"
