cmake_minimum_required(VERSION 3.22.1)
project(moonlight3d LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------- 外部ライブラリ
# openxr_loader_for_android (Gradle 依存) が prefab で提供する
find_package(OpenXR REQUIRED CONFIG)

# OpenSSL (作成済みの静的ライブラリ)。置き場所は third_party/README.md を参照
set(SSL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/openssl")
foreach(f include/openssl/ssl.h lib/arm64-v8a/libssl.a lib/arm64-v8a/libcrypto.a)
    if(NOT EXISTS "${SSL_DIR}/${f}")
        message(FATAL_ERROR "OpenSSL file not found: ${SSL_DIR}/${f}  (copy deps/openssl here, see third_party/README.md)")
    endif()
endforeach()
# moonlight-common-c の find_package(OpenSSL) がこれを使う
set(OPENSSL_INCLUDE_DIR    "${SSL_DIR}/include"                    CACHE PATH     "" FORCE)
set(OPENSSL_SSL_LIBRARY    "${SSL_DIR}/lib/arm64-v8a/libssl.a"    CACHE FILEPATH "" FORCE)
set(OPENSSL_CRYPTO_LIBRARY "${SSL_DIR}/lib/arm64-v8a/libcrypto.a" CACHE FILEPATH "" FORCE)

# moonlight-common-c (無改造) を静的ライブラリとして組み込む
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(third_party/moonlight-common-c EXCLUDE_FROM_ALL)
target_compile_options(moonlight-common-c PRIVATE
        -Wno-error      # 新しい NDK で警告が増えてもビルドを止めない
        -O2)            # デバッグ版でも受信処理を遅くしない

target_compile_options(enet PRIVATE -O2)

# NDK 同梱の NativeActivity 用グルー
add_library(native_app_glue STATIC
        ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC
        ${ANDROID_NDK}/sources/android/native_app_glue)

# ---------------------------------------------------------------- アプリ本体
add_library(moonlight3d SHARED
        main.cpp            # 起動・メインループ・1フレームの流れ
        xr_core.cpp         # EGL / OpenXR (セッション、スワップチェーン、コントローラー入力)
        gfx.cpp             # GLES3 の描画
        panel.cpp           # 左手パネル (Android の Canvas で文字を描く)
        ui.cpp              # パネルの中身 (タブ、ボタン)
        settings.cpp        # 設定の保存
        screen.cpp          # 画面の形・立体視・操作
        video_layer.cpp     # 映像の合成レイヤー
        video_texture.cpp   # 映像の従来方式 (凸面・球面用)
        passthrough.cpp     # パススルー (現実の部屋を映す)
        room.cpp            # 部屋の壁などの読み取り
        background.cpp      # 背景 (.glb) の描画
        background_load.cpp # 背景の読み込み
        third_party/impl.c  # cgltf, stb_image
        gauge.cpp           # 距離測定の十字
        fov_overlay.cpp     # 視野範囲の表示
        wifi_lock.cpp       # 接続中の Wi-Fi 低遅延
        stream/stream.cpp   # moonlight-common-c とのつなぎ
        stream/video_decoder.cpp   # 映像のデコード
        stream/audio_player.cpp    # 音声のデコードと再生
        pc_input.cpp        # PC へのマウス操作
        net/launch.cpp      # ストリーム開始の前準備
        net/identity.cpp    # この端末の鍵と証明書
        net/http.cpp        # HTTP 通信
        net/discovery.cpp   # サーバー検索
        net/pairing.cpp     # ペアリング
        net/session.cpp)    # 検索・ペアリング・接続の流れ

set_source_files_properties(third_party/impl.c PROPERTIES COMPILE_OPTIONS -w)
target_include_directories(moonlight3d PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(moonlight3d SYSTEM PRIVATE ${OPENSSL_INCLUDE_DIR})
if(NOT APP_VERSION)
    set(APP_VERSION "dev")
endif()
target_compile_definitions(moonlight3d PRIVATE APP_VERSION="${APP_VERSION}")     # build.gradle.kts から渡す
target_compile_options(moonlight3d PRIVATE -O2 -Wall -Wextra -Wno-missing-field-initializers)

target_link_options(moonlight3d PRIVATE
        # ANativeActivity_onCreate がリンカに捨てられないようにする
        -u ANativeActivity_onCreate
        # 16KB ページ対応
        -Wl,-z,max-page-size=16384)

target_link_libraries(moonlight3d PRIVATE
        native_app_glue
        moonlight-common-c
        ${OPENSSL_SSL_LIBRARY}
        ${OPENSSL_CRYPTO_LIBRARY}
        OpenXR::openxr_loader
        android
        log
        mediandk
        aaudio
        EGL
        GLESv3)
