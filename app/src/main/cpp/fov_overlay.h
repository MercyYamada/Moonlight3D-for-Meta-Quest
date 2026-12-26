// SPDX-License-Identifier: GPL-3.0-only
// FOV Meter で測った「実際に見えている範囲」の輪郭。頭に固定し、左目の線は左目だけに見せる。
#pragma once
#include <string>
#include <vector>

class FovOverlay {
public:
    bool on = false;

    // 順に探し、最初に開けたファイルの最新の記録を読む
    bool load(const std::vector<std::string>& paths);
    const std::string& status() const { return status_; }      // 記録の日時か、読めなかった理由

    // 目 e の座標系 (-Z が視線軸) での形。outline = 三角形の帯、cross = 三角形
    void build(int e, std::vector<float>& outline, std::vector<float>& cross) const;

private:
    float edges_[2][8]{};                                      // 右, 右上, 上, ... 右下 [度]
    std::string status_ = "未読込";
};
