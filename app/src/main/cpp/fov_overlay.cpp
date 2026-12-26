// SPDX-License-Identifier: GPL-3.0-only
#include "fov_overlay.h"
#include "log.h"
#include "mathx.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>

static constexpr float DIST = 20;            // 線を置く距離 [m]
static constexpr float LINE_DEG = 0.4f, CROSS_DEG = 1.5f;

static bool parseEdges(const std::string& line, float out[8]) {
    size_t p = line.find("):");
    if (p == std::string::npos) return false;
    const char* s = line.c_str() + p + 2;
    for (int i = 0; i < 8; i++) {
        char* end = nullptr;
        out[i] = strtof(s, &end);
        if (end == s || !(out[i] > 0 && out[i] < 90)) return false;
        s = end;
    }
    return true;
}

bool FovOverlay::load(const std::vector<std::string>& paths) {
    bool denied = false;
    for (const auto& path : paths) {
        errno = 0;
        std::ifstream f(path);
        if (!f) { denied = denied || errno == EACCES || errno == EPERM; LOGI("fov: %s: %s", path.c_str(), strerror(errno)); continue; }
        std::string line, stamp;
        float cur[2][8]{};
        bool have[2] = {false, false}, any = false;
        while (std::getline(f, line)) {
            if (line.rfind("==== ", 0) == 0) {                 // 新しい記録の始まり。最後の記録だけが残る
                const size_t e = line.find(" ====", 5);
                stamp = line.substr(5, e == std::string::npos ? std::string::npos : e - 5);
                have[0] = have[1] = false;
                any = true;
            } else if (line.rfind("raw L 視線軸からの端", 0) == 0) {
                have[0] = parseEdges(line, cur[0]);
            } else if (line.rfind("raw R 視線軸からの端", 0) == 0) {
                have[1] = parseEdges(line, cur[1]);
            }
        }
        if (!any || !have[0] || !have[1]) { status_ = "記録の形式が違います"; return false; }
        std::copy(&cur[0][0], &cur[0][0] + 16, &edges_[0][0]);
        status_ = stamp;
        LOGI("fov: %s [%s]", path.c_str(), stamp.c_str());
        return true;
    }
    status_ = denied ? "ファイルを読む許可がありません" : "fov_results.txt がありません";
    return false;
}

// 8 方向の値を、一周つながる Catmull-Rom で補間する
static float edgeAt(const float e[8], float deg) {
    const float seg = deg / 45;
    const int i = (int)floorf(seg);
    const float t = seg - (float)i;
    const float p0 = e[(i + 7) % 8], p1 = e[i % 8], p2 = e[(i + 1) % 8], p3 = e[(i + 2) % 8];
    return 0.5f * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (3 * p1 - p0 - 3 * p2 + p3) * t * t * t);
}

void FovOverlay::build(int e, std::vector<float>& outline, std::vector<float>& cross) const {
    constexpr int N = 96;
    outline.clear();
    cross.clear();
    for (int i = 0; i <= N; i++) {
        const float deg = 360.0f * (float)(i % N) / N, r = edgeAt(edges_[e], deg);
        for (float side : {-0.5f, 0.5f}) {
            const float a = std::clamp(r + side * LINE_DEG, 0.0f, 89.0f) * DEG;
            outline.insert(outline.end(), {DIST * sinf(a) * cosf(deg * DEG), DIST * sinf(a) * sinf(deg * DEG), -DIST * cosf(a)});
        }
    }
    const float L = DIST * tanf(CROSS_DEG * DEG), W = DIST * tanf(LINE_DEG / 2 * DEG);
    for (int k = 0; k < 2; k++) {
        const float x = k ? W : L, y = k ? L : W;
        cross.insert(cross.end(), {-x, -y, -DIST, x, -y, -DIST, x, y, -DIST, -x, -y, -DIST, x, y, -DIST, -x, y, -DIST});
    }
}
