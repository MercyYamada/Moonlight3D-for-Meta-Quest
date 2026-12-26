// SPDX-License-Identifier: GPL-3.0-only
#include "settings.h"
#include "log.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

void Settings::load(const std::string& path) {
    path_ = path;
    kv_.clear();
    dirty_ = false;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        kv_[line.substr(0, eq)] = line.substr(eq + 1);
    }
}

bool Settings::save() {
    if (!dirty_ || path_.empty()) return true;
    // 書いている途中で落ちても前の設定が残るよう、別名で書いてから置き換える
    const std::string tmp = path_ + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        for (const auto& [k, v] : kv_) f << k << '=' << v << '\n';
        f.close();
        if (!f) { LOGE("settings: 書き込み失敗 %s", tmp.c_str()); return false; }
    }
    if (rename(tmp.c_str(), path_.c_str()) != 0) {
        LOGE("settings: rename 失敗 %s", strerror(errno));
        return false;
    }
    dirty_ = false;
    return true;
}

std::string Settings::get(const std::string& key, const std::string& def) const {
    auto it = kv_.find(key);
    return it == kv_.end() ? def : it->second;
}

int Settings::getInt(const std::string& key, int def) const {
    auto it = kv_.find(key);
    if (it == kv_.end()) return def;
    char* end = nullptr;
    long v = strtol(it->second.c_str(), &end, 10);
    return end == it->second.c_str() ? def : (int)v;
}

float Settings::getFloat(const std::string& key, float def) const {
    auto it = kv_.find(key);
    if (it == kv_.end()) return def;
    char* end = nullptr;
    float v = strtof(it->second.c_str(), &end);
    return end == it->second.c_str() ? def : v;
}

void Settings::set(const std::string& key, const std::string& value) {
    std::string v = value;
    for (char& c : v) if (c == '\n' || c == '\r') c = ' ';
    auto it = kv_.find(key);
    if (it != kv_.end() && it->second == v) return;
    kv_[key] = v;
    dirty_ = true;
}

void Settings::setInt(const std::string& key, int value) { set(key, std::to_string(value)); }

void Settings::setFloat(const std::string& key, float value) {
    char b[32];
    snprintf(b, sizeof b, "%.6g", (double)value);
    set(key, b);
}
