plugins {
    alias(libs.plugins.android.application)
}

val appVersion = "1.0.0"          // 配布するたびに上げる。versionCode も 1 ずつ増やす

// 配布用の署名鍵。鍵とパスワードは keystore.properties に書き、Git には絶対に入れない (.gitignore 済み)。
// ファイルがなければ、開発版は Android Studio の鍵、配布版は署名なしになる
val keystoreFile = rootProject.file("keystore.properties")
// 「名前=値」の行をそのまま読む。先頭の目に見えない印 (BOM) は、メモ帳などが付けることがあるので取り除く
val keystore: Map<String, String> =
    if (!keystoreFile.exists()) emptyMap()
    else keystoreFile.readText().removePrefix("\uFEFF").lines()
        .filter { "=" in it && !it.trimStart().startsWith("#") }
        .associate { it.substringBefore("=").trim() to it.substringAfter("=").trim() }

fun keystoreValue(name: String): String =
    keystore[name]?.takeIf { it.isNotEmpty() }
        ?: error("keystore.properties に「$name=...」の行がありません: $keystoreFile")

android {
    namespace = "dev.mercy.moonlight3dformetaquest"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        // 公開後に変えると別アプリ扱いになり、設定もペアリング鍵も引き継げない。変えるなら今のうちに
        applicationId = "dev.mercy.moonlight3dformetaquest"
        minSdk = 32
        // 37 にすると、LAN 内の PC へつなぐのに実行時の許可 (ACCESS_LOCAL_NETWORK) が必要になるため 34 に下げてある
        targetSdk = 34
        versionCode = 1
        versionName = appVersion

        ndk {
            abiFilters += "arm64-v8a"
        }

        externalNativeBuild {
            cmake {
                arguments += "-DANDROID_STL=c++_shared"
                arguments += "-DAPP_VERSION=$appVersion"
            }
        }
    }

    signingConfigs {
        if (keystoreFile.exists()) create("mine") {
            val jks = rootProject.file(keystoreValue("storeFile"))
            check(jks.exists()) { "鍵のファイルがありません: $jks (keystore.properties の storeFile を確認)" }
            storeFile = jks
            storePassword = keystoreValue("storePassword")
            keyAlias = keystoreValue("keyAlias")
            keyPassword = keystoreValue("keyPassword")
        }
    }

    // 開発版も同じ鍵で署名する。違う鍵だと、入れ替えるたびにアンインストール (= ペアリングのやり直し) が要る
    buildTypes {
        debug {
            signingConfigs.findByName("mine")?.let { signingConfig = it }
        }
        release {
            signingConfigs.findByName("mine")?.let { signingConfig = it }
            optimization {
                enable = false
            }
        }
    }

    lint {
        disable += "ExpiredTargetSdkVersion"   // Google Play には出さないので不要
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    buildFeatures {
        prefab = true
    }
}

dependencies {
    implementation("org.khronos.openxr:openxr_loader_for_android:1.1.63")
}
