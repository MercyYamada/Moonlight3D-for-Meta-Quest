// SPDX-License-Identifier: GPL-3.0-only
// 背景 (.glb)。読み込みと画像の展開は別スレッドで行い、GPU への転送は 1 フレームに少しずつ進める。
//
// 描けるもの: 三角形、基本色 (色・画像・頂点色)、発光、透明 (切り抜き / 半透明)、ライト計算なしの材質。
// 光は平行光 1 つと環境光だけ。金属感、法線マップ、影、アニメーションには対応しない。
#pragma once
#include <GLES3/gl3.h>
#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>
#include "mathx.h"

// 読み込んだ結果 (GL を使わない)
struct BgVertex {
    float pos[3];
    int8_t normal[4];
    float uv[2];
    uint8_t color[4];
};

struct BgBatch {                          // 材質が同じ三角形のかたまり
    int material = 0;
    uint32_t first = 0, count = 0;        // インデックスの範囲
    float lo[3], hi[3];
};

struct BgMaterial {
    float color[4] = {1, 1, 1, 1}, emissive[3] = {0, 0, 0};
    int tex = -1, emissiveTex = -1;       // images の番号
    enum Alpha { OPAQUE_, MASK, BLEND } alpha = OPAQUE_;
    float cutoff = 0.5f;
    bool doubleSided = false, unlit = false;
};

struct BgImage {
    int w = 0, h = 0;
    std::vector<uint8_t> px;              // RGBA。GPU に送り終えたら空にする
    int wrapS = GL_REPEAT, wrapT = GL_REPEAT;
    bool nearest = false;
};

struct BgData {
    std::string error;                    // 空でなければ失敗
    std::vector<BgVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<BgBatch> batches;         // 不透明、切り抜き、半透明の順
    std::vector<BgMaterial> materials;
    std::vector<BgImage> images;
    float sunDir[3] = {0.32f, 0.77f, 0.55f};      // 光の来る方向
    float sunColor[3] = {0.8f, 0.8f, 0.8f};
    int skippedImages = 0;                // 対応していない形式の画像
    // 目印
    bool hasScreen = false, hasSpawn = false, spawnIsEye = false;
    float screenCenter[3]{}, screenHeight = 0, spawn[3]{};
};

// 空なら成功。cancel が true になったら途中でやめる
std::unique_ptr<BgData> loadGlb(const std::string& path, const std::atomic<bool>& cancel);

class Background {
public:
    struct Entry { std::string name, path; };

    // dirs の順に .glb を探す。同じ名前は先に見つけた方を使う
    void refresh(const std::vector<std::string>& dirs);
    const std::vector<Entry>& entries() const { return entries_; }

    void load(const Entry& e);            // 前の背景を片付けてから読み込みを始める
    void unload();
    // 毎フレーム呼ぶ。読み込みが終わって描けるようになったフレームでだけ true
    bool update();
    void destroy();

    bool busy() const { return state_ == LOADING || state_ == UPLOADING; }
    bool ready() const { return state_ == READY; }
    const std::string& name() const { return name_; }      // 読み込み中か表示中の背景。無ければ空
    const std::string& status() const { return status_; }
    const BgData& data() const { return *data_; }          // ready() のときだけ

    // viewProj: ワールド → クリップ空間。eye: ワールドでの目の位置
    void drawOpaque(const Mat4& viewProj);
    void drawTransparent(const Mat4& viewProj, const float eye[3]);

private:
    struct Program { GLuint id = 0; GLint mvp = -1, color = -1, emissive = -1, sunDir = -1, sunColor = -1, params = -1; };
    bool initGl();
    bool uploadSome();                    // 全部終わったら true
    void freeGl();
    void cancelJob();
    void bindCommon();
    void drawBatch(const BgBatch& b, const Mat4& viewProj);

    std::vector<Entry> entries_;
    enum State { NONE, LOADING, UPLOADING, READY } state_ = NONE;
    std::string name_, status_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    std::future<std::unique_ptr<BgData>> job_;
    std::vector<std::future<std::unique_ptr<BgData>>> oldJobs_;     // やめるよう頼んだが、まだ終わっていないもの
    std::unique_ptr<BgData> data_;

    Program progs_[2];                    // [1] は切り抜き用 (discard を含む)
    GLuint vao_ = 0, vbo_ = 0, ibo_ = 0, white_ = 0;
    std::vector<GLuint> tex_;
    size_t upVertex_ = 0, upIndex_ = 0, upImage_ = 0;     // 転送がどこまで進んだか
    int upRow_ = 0;
    float maxAniso_ = 0;
};
