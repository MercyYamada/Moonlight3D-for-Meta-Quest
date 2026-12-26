// SPDX-License-Identifier: GPL-3.0-only
// 設定の保存。アプリの内部領域に「キー=値」のテキスト 1 ファイルで持つ。
#pragma once
#include <map>
#include <string>

class Settings {
public:
    void load(const std::string& path);
    bool save();                               // 変更があったときだけ書く

    std::string get(const std::string& key, const std::string& def = "") const;
    int   getInt(const std::string& key, int def) const;
    float getFloat(const std::string& key, float def) const;

    void set(const std::string& key, const std::string& value);   // 改行は空白に置き換える
    void setInt(const std::string& key, int value);
    void setFloat(const std::string& key, float value);

private:
    std::string path_;
    std::map<std::string, std::string> kv_;
    bool dirty_ = false;
};
