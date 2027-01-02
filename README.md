# Moonlight3D for Meta Quest

PC の画面を Meta Quest に映して、大きな画面や立体視で楽しむための [Moonlight](https://moonlight-stream.org/) クライアントです。PC 側では [Sunshine](https://github.com/LizardByte/Sunshine) を使います。

An open-source, unofficial Moonlight client for Meta Quest, focused on stereoscopic 3D (SBS / TAB). See [English summary](#english-summary) below.

## できること

- 平面、凹面、凸面、球面の画面。大きさと距離は自由
- 立体視: サイドバイサイド (SBS) とトップアンドボトム (TAB)、コンバージェンスの調整
- H.264 / HEVC、最大 120fps、低遅延の Wi-Fi モード
- コントローラーのレイで、PC のマウスを操作 (クリック、ドラッグ、ホイール)
- パススルーと、部屋の壁や天井への貼り付け
- 自分で用意した 3D の背景 (`.glb`)、自分の大きさの変更
- 距離の測定

ゲームパッド、キーボード、HDR、AV1、サラウンド音声には対応していません。

## 必要な物

- Meta Quest 3 で動作を確認しています。Quest 3S / 2 / Pro は動くように作ってありますが、確認していません
- Sunshine を入れた PC と、同じ LAN。PC は有線、Quest は 5GHz か 6GHz の Wi-Fi をおすすめします

## インストール

1. Quest を開発者モードにします
2. [Releases](../../releases) から APK をダウンロードします
3. PC とつなぎ、次を実行します (SideQuest などでも入れられます)

   ```
   adb install Moonlight3D-1.0.0.apk
   ```

4. Quest のアプリ一覧で「提供元不明」を選び、「Moonlight3D for Meta Quest」を起動します

## 使い方

1. 起動すると、LAN の中の PC を探します。左手のパネルで PC を選びます
2. パネルに出た 4 桁の PIN を、PC の Sunshine の画面 (`https://localhost:47990` の PIN) に入力します
3. 次からは自動でつながります

パネルは右手のレイで指し、右トリガーで押します。左手の X で表示と非表示を切り替えます。

| 操作 | 動き |
|---|---|
| 左スティック左右 | 画面の縮小 / 拡大 |
| 左トリガー + 左スティック上下 | 画面を遠く / 近くへ |
| 左グリップ + 左スティック | 画面をスライド |
| 左グリップ + X | 見ている点を自分の真正面へ |
| 左グリップ + Y | 画面の中央を視野の中心へ |
| A / B | 左クリック / 右クリック |
| 右トリガー + 右スティック | ホイール (縦 / 横) |
| 右スティック | 前後に移動 / 向きを回す |
| 右グリップ + 右スティック | 画面と平行に移動 |
| 右グリップ + A / B | 見ている点 / 画面の中央の正面へ移動 |
| 右グリップ + 左スティック左右 | コンバージェンス (X で 0 に戻す、Y ではみ出しの切り替え) |

### 壁に貼る

「部屋」タブの「貼る場所を選ぶ」で、壁や天井を指して右トリガーを引きます。Quest の「スペース設定」で登録した部屋の情報を使い、初回は空間データの許可を求めます。

### 背景

`.glb` ファイルを次のフォルダに置き、「背景」タブで選びます。

```
adb push my_room.glb /sdcard/Android/data/dev.mercy.moonlight3dformetaquest/files/Backgrounds/
```

ノードに次の名前を付けておくと、画面と立ち位置を自動で合わせます。

| 名前 | 意味 |
|---|---|
| `MoonlightScreen` | 画面を置く場所。板を付けると、その高さが画面の高さになる (板は表示されない) |
| `MoonlightSpawn` | 立つ場所 (床の高さ) |
| `MoonlightSpawnEye` | 目の位置 |

光は平行光 1 つと環境光だけです。影、アニメーション、圧縮したメッシュ (Draco など)、PNG / JPEG 以外の画像には対応していません。

`/sdcard/MoonlightBackgrounds/` に置くこともできます。その場合は、PC からの許可が必要です。

```
adb shell appops set --uid dev.mercy.moonlight3dformetaquest MANAGE_EXTERNAL_STORAGE allow
```
[glb_samples](glb_samples) に、見本の `simple.glb` と、元の Blender ファイル `simple.blend` があります。
目印の付け方の参考にしてください。サンプルのライセンスも GPL v3 です。
ただし、空の画像 `NightSkyHDRI002` は [ambientCG.com](https://ambientcg.com/view?id=NightSkyHDRI002) の素材で、CC0 です。


## 安全について

- 鍵と証明書は、最初の起動のときに Quest の中で作ります。アプリや配布物には入っていません
- ペアリングでは PC 側の証明も確認し、以後は同じ証明書の PC とだけ通信します
- 操作と音声は暗号化して送ります。**映像は、PC 側が求めない限り暗号化しません。** 信頼できる LAN の中で使ってください
- 広告、利用状況の収集、LAN の外への通信はありません

| 権限 | 使い道 |
|---|---|
| ネットワーク、Wi-Fi | PC との通信、Wi-Fi の低遅延モード |
| 空間データ (`USE_SCENE`) | 壁の位置を読む。壁に貼るときだけ許可を求める |
| 全ファイルへのアクセス | `/sdcard/MoonlightBackgrounds/` などを読む。PC から許可しない限り使われない |

## ビルド

Android Studio と、OpenSSL を作るための Linux か WSL が必要です。

1. このリポジトリを取得します
2. OpenSSL を作ります (Linux 版の NDK が必要です)

   ```
   tools/build_openssl.sh /path/to/android-ndk
   ```

3. Android Studio で開き、Quest をつないで実行します

配布用に署名するときは、一番上のフォルダに `keystore.properties` を作ります。このファイルと鍵は公開しないでください。

```
storeFile=C:/path/to/mykey.jks
storePassword=...
keyAlias=...
keyPassword=...
```

## ライセンス

Copyright (C) 2026 Mercy

[GNU General Public License v3](LICENSE) で公開しています。無保証です。使っている部品の一覧と著作権表示は [THIRD_PARTY_NOTICES.txt](app/src/main/assets/licenses/THIRD_PARTY_NOTICES.txt) にあります。

## 謝辞と商標

- 通信には [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c) を使っています。Moonlight を作った皆さんに感謝します
- このアプリは、Leia 社の [Moonlight3D](https://github.com/LeiaInc/Moonlight3D) (Lume Pad 2 用) へのリスペクトアプリです。このアプリはその派生ではありません (共通なのは moonlight-common-c だけです)
- Moonlight プロジェクト、Leia Inc.、Meta とは関係のない、非公式のアプリです。Meta Quest は Meta Platforms, Inc. の商標です。そのほかの名前も、それぞれの持ち主の商標です

## English summary

Moonlight3D for Meta Quest streams your PC screen to a Meta Quest headset from a [Sunshine](https://github.com/LizardByte/Sunshine) host. It is a native C++ / OpenXR app.

- Flat, curved and spherical screens of any size, SBS / TAB stereoscopic 3D with convergence control
- H.264 / HEVC up to 120 fps, passthrough, pinning the screen to a real wall, custom `.glb` environments
- The user interface is in Japanese only
- Tested on Quest 3. No gamepad, keyboard, HDR, AV1 or surround support
- Video is not encrypted unless the host requires it, so use it on a trusted LAN

Licensed under GPL-3.0 with no warranty. The name is a tribute to Leia Inc.'s [Moonlight3D](https://github.com/LeiaInc/Moonlight3D) for the Lume Pad 2; this project is not a fork of it (both use moonlight-common-c). Not affiliated with or endorsed by the Moonlight project, Leia Inc. or Meta. Meta Quest is a trademark of Meta Platforms, Inc.
