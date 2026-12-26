# 外部ライブラリ

| フォルダ | 版 | ライセンス |
|---|---|---|
| `moonlight-common-c/` | b4ee1cea3d19e13c0b37c26585e6b1ee174effcb (無改造) | GPL-3.0 |
| `moonlight-common-c/enet/` | 98dbb897ac4a7208038e0782cddedf89dcf0723a | MIT |
| `moonlight-common-c/nanors/` | a9b1636f9c98dbfdd0daeaf6982ccd24d1c30f29 | MIT |
| `openssl/` | 3.5.10、Android arm64-v8a 用の静的ライブラリ | Apache-2.0 |
| `cgltf.h` | 1.15 (85cd62382dfea638278962690cf515023f33ed00) | MIT |
| `stb_image.h` | 21866938dc8288aec83f31bb02e655a0d3847cd7 | MIT かパブリックドメイン |

`openssl/` は Git に入れていません。`tools/build_openssl.sh` を実行すると、次の形で置かれます:

    openssl/include/openssl/*.h
    openssl/lib/arm64-v8a/libssl.a
    openssl/lib/arm64-v8a/libcrypto.a

cgltf 1.15 には、壊れたファイルを見逃す既知の問題 (CVE-2026-32845、CVE-2026-75148) があります。ライブラリには手を加えず、
`background_load.cpp` の `saneSizes` で先に防いでいます。著作権表示の全文は `app/src/main/assets/licenses/` にあります。
