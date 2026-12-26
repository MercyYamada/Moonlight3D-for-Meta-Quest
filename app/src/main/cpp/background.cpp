// SPDX-License-Identifier: GPL-3.0-only
#include "background.h"
#include "gfx.h"
#include "log.h"

#include <GLES2/gl2ext.h>
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <dirent.h>
#include <set>
#include <strings.h>

static constexpr size_t UPLOAD_PER_FRAME = 8 << 20;      // 1 フレームに GPU へ送る量の目安

static const char* VS = R"(#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec3 aNormal;
layout(location=2) in vec2 aUv;
layout(location=3) in vec4 aColor;
uniform mat4 uMvp;
out vec3 vNormal;
out highp vec2 vUv;
out vec4 vColor;
void main(){ vNormal = aNormal; vUv = aUv; vColor = aColor; gl_Position = uMvp * vec4(aPos, 1.0); })";

// 先頭に #version と CUTOUT の有無を付けて使う。uParams = (切り抜きの境目, ライト計算をするか, 半透明か)
static const char* FS = R"(
precision mediump float;
uniform sampler2D uTex, uEmissiveTex;
uniform vec4 uColor;
uniform vec3 uEmissive, uSunDir, uSunColor, uParams;
in vec3 vNormal;
in highp vec2 vUv;
in vec4 vColor;
out vec4 o;
void main(){
    vec4 c = texture(uTex, vUv) * uColor * vColor;
#ifdef CUTOUT
    if (c.a < uParams.x) discard;
#endif
    vec3 n = normalize(vNormal) * (gl_FrontFacing ? 1.0 : -1.0);
    vec3 light = mix(vec3(0.16, 0.15, 0.14), vec3(0.30, 0.33, 0.38), n.y * 0.5 + 0.5) + uSunColor * max(dot(n, uSunDir), 0.0);
    vec3 e = uEmissive * texture(uEmissiveTex, vUv).rgb;
    o = vec4(c.rgb * mix(vec3(1.0), light, uParams.y) + e, uParams.z > 0.5 ? c.a : 1.0);
})";

// ---------------------------------------------------------------- 一覧
void Background::refresh(const std::vector<std::string>& dirs) {
    entries_.clear();
    std::set<std::string> seen;
    bool denied = false;
    for (const auto& dir : dirs) {
        DIR* d = opendir(dir.c_str());
        if (!d) {
            denied = denied || errno == EACCES || errno == EPERM;
            LOGI("背景: %s: %s", dir.c_str(), strerror(errno));
            continue;
        }
        std::vector<std::string> names;
        while (const dirent* f = readdir(d)) {
            const std::string n = f->d_name;
            if (n.size() > 4 && n[0] != '.' && strcasecmp(n.c_str() + n.size() - 4, ".glb") == 0) names.push_back(n);
        }
        closedir(d);
        std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
        for (const auto& n : names) if (seen.insert(n).second) entries_.push_back({n, dir + "/" + n});
    }
    if (busy() || ready()) return;
    status_ = !entries_.empty() ? std::to_string(entries_.size()) + " 件見つかりました"
              : denied ? "フォルダを読む許可がありません" : "背景ファイルがありません";
}

// ---------------------------------------------------------------- 読み込み
void Background::cancelJob() {
    if (cancel_) *cancel_ = true;
    cancel_.reset();
    if (job_.valid()) oldJobs_.push_back(std::move(job_));    // ここで待つと画面が止まるので、後で片付ける
}

void Background::load(const Entry& e) {
    unload();
    if (!initGl()) { status_ = "描画の準備に失敗しました (Logcat を確認)"; return; }
    name_ = e.name;
    status_ = "読み込み中...";
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    job_ = std::async(std::launch::async, [path = e.path, c = cancel_] { return loadGlb(path, *c); });
    state_ = LOADING;
}

void Background::unload() {
    cancelJob();
    freeGl();
    data_.reset();
    name_.clear();
    status_ = "背景なし";
    state_ = NONE;
}

bool Background::update() {
    oldJobs_.erase(std::remove_if(oldJobs_.begin(), oldJobs_.end(),
                                  [](auto& j) { return j.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }),
                   oldJobs_.end());
    if (state_ == LOADING && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        data_ = job_.get();
        if (!data_->error.empty() || data_->indices.empty()) {
            const std::string why = data_->error.empty() ? "描ける物がありません" : data_->error;
            LOGE("背景 %s: %s", name_.c_str(), why.c_str());
            unload();
            status_ = "読めません: " + why;
            return false;
        }
        status_ = "転送中...";
        state_ = UPLOADING;
        upVertex_ = upIndex_ = upImage_ = 0;
        upRow_ = 0;
    } else if (state_ == UPLOADING && uploadSome()) {
        const BgData& d = *data_;
        LOGI("背景 %s: 頂点 %zu 三角形 %zu かたまり %zu 画像 %zu 画面=%d 立ち位置=%d(目=%d)", name_.c_str(), d.vertices.size(),
             d.indices.size() / 3, d.batches.size(), d.images.size(), d.hasScreen, d.hasSpawn, d.spawnIsEye);
        status_ = "表示中";
        if (!d.hasScreen) status_ += "  画面の目印なし";
        if (!d.hasSpawn) status_ += "  立ち位置の目印なし";
        if (d.skippedImages) status_ += "  読めない画像 " + std::to_string(d.skippedImages) + " 枚";
        std::vector<BgVertex>().swap(data_->vertices);        // GPU に送ったので、手元の分は捨てる
        std::vector<uint32_t>().swap(data_->indices);
        state_ = READY;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- GL
bool Background::initGl() {
    if (vao_) return true;
    for (int i = 0; i < 2; i++) {
        const std::string fs = std::string("#version 300 es\n") + (i ? "#define CUTOUT\n" : "") + FS;
        Program& p = progs_[i];
        p.id = linkProgram(VS, fs.c_str());
        if (!p.id) return false;
        p.mvp = glGetUniformLocation(p.id, "uMvp");
        p.color = glGetUniformLocation(p.id, "uColor");
        p.emissive = glGetUniformLocation(p.id, "uEmissive");
        p.sunDir = glGetUniformLocation(p.id, "uSunDir");
        p.sunColor = glGetUniformLocation(p.id, "uSunColor");
        p.params = glGetUniformLocation(p.id, "uParams");
        glUseProgram(p.id);
        glUniform1i(glGetUniformLocation(p.id, "uTex"), 0);
        glUniform1i(glGetUniformLocation(p.id, "uEmissiveTex"), 1);
    }
    const uint8_t w[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, w);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    if (ext && strstr(ext, "GL_EXT_texture_filter_anisotropic")) glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAniso_);
    glGenVertexArrays(1, &vao_);
    return true;
}

bool Background::uploadSome() {
    BgData& d = *data_;
    size_t left = UPLOAD_PER_FRAME;
    glBindVertexArray(vao_);
    auto buffer = [&](GLenum target, GLuint& id, const void* src, size_t total, size_t& done) {
        if (!id) {
            glGenBuffers(1, &id);
            glBindBuffer(target, id);
            glBufferData(target, (GLsizeiptr)total, nullptr, GL_STATIC_DRAW);
        }
        glBindBuffer(target, id);
        const size_t n = std::min(left, total - done);
        if (n) glBufferSubData(target, (GLintptr)done, (GLsizeiptr)n, (const char*)src + done);
        done += n;
        left -= n;
        return done == total;
    };
    if (!buffer(GL_ARRAY_BUFFER, vbo_, d.vertices.data(), d.vertices.size() * sizeof(BgVertex), upVertex_)) return false;
    if (!buffer(GL_ELEMENT_ARRAY_BUFFER, ibo_, d.indices.data(), d.indices.size() * 4, upIndex_)) return false;
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(BgVertex), (void*)offsetof(BgVertex, pos));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_BYTE, GL_TRUE, sizeof(BgVertex), (void*)offsetof(BgVertex, normal));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(BgVertex), (void*)offsetof(BgVertex, uv));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(BgVertex), (void*)offsetof(BgVertex, color));

    glActiveTexture(GL_TEXTURE0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    while (upImage_ < d.images.size()) {
        BgImage& im = d.images[upImage_];
        if (upRow_ == 0) {
            GLuint t = 0;
            glGenTextures(1, &t);
            tex_.push_back(t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexStorage2D(GL_TEXTURE_2D, 1 + (int)floorf(log2f((float)std::max(im.w, im.h))), GL_SRGB8_ALPHA8, im.w, im.h);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, im.wrapS);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, im.wrapT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, im.nearest ? GL_NEAREST : GL_LINEAR);
            if (maxAniso_ > 1) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, std::min(4.0f, maxAniso_));
        }
        glBindTexture(GL_TEXTURE_2D, tex_.back());
        const size_t line = (size_t)im.w * 4;
        const int rows = std::min(im.h - upRow_, std::max(1, (int)(left / line)));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, upRow_, im.w, rows, GL_RGBA, GL_UNSIGNED_BYTE, &im.px[(size_t)upRow_ * line]);
        upRow_ += rows;
        left -= std::min(left, (size_t)rows * line);
        if (upRow_ < im.h) return false;
        glGenerateMipmap(GL_TEXTURE_2D);
        std::vector<uint8_t>().swap(im.px);
        upRow_ = 0;
        upImage_++;
        if (left == 0) return false;                          // 残りがなくても、次のフレームで終わりになる
    }
    const GLenum e = glGetError();
    if (e != GL_NO_ERROR) LOGE("背景: GL エラー 0x%x (メモリ不足の可能性)", e);
    return true;
}

void Background::freeGl() {
    if (!tex_.empty()) glDeleteTextures((GLsizei)tex_.size(), tex_.data());
    tex_.clear();
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (ibo_) glDeleteBuffers(1, &ibo_);
    vbo_ = ibo_ = 0;
}

void Background::destroy() {
    unload();
    for (Program& p : progs_) if (p.id) glDeleteProgram(p.id);
    if (white_) glDeleteTextures(1, &white_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    *this = Background{};                                     // 読み込みが残っていれば、ここで終わるのを待つ
}

// ---------------------------------------------------------------- 描画
static bool outside(const BgBatch& b, const Mat4& m) {
    int out[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < 8; i++) {
        const float p[3] = {i & 1 ? b.hi[0] : b.lo[0], i & 2 ? b.hi[1] : b.lo[1], i & 4 ? b.hi[2] : b.lo[2]};
        const float x = m.m[0] * p[0] + m.m[4] * p[1] + m.m[8] * p[2] + m.m[12];
        const float y = m.m[1] * p[0] + m.m[5] * p[1] + m.m[9] * p[2] + m.m[13];
        const float w = m.m[3] * p[0] + m.m[7] * p[1] + m.m[11] * p[2] + m.m[15];
        out[0] += x < -w; out[1] += x > w; out[2] += y < -w; out[3] += y > w; out[4] += w <= 0;
    }
    return std::any_of(out, out + 5, [](int n) { return n == 8; });
}

void Background::bindCommon() {
    glBindVertexArray(vao_);
    for (const Program& p : progs_) {
        glUseProgram(p.id);
        glUniform3fv(p.sunDir, 1, data_->sunDir);
        glUniform3fv(p.sunColor, 1, data_->sunColor);
    }
}

void Background::drawBatch(const BgBatch& b, const Mat4& viewProj) {
    const BgMaterial& m = data_->materials[(size_t)b.material];
    const Program& p = progs_[m.alpha == BgMaterial::MASK];
    glUseProgram(p.id);
    glUniformMatrix4fv(p.mvp, 1, GL_FALSE, viewProj.m);
    glUniform4fv(p.color, 1, m.color);
    glUniform3fv(p.emissive, 1, m.emissive);
    glUniform3f(p.params, m.cutoff, m.unlit ? 0.0f : 1.0f, m.alpha == BgMaterial::BLEND ? 1.0f : 0.0f);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, m.emissiveTex >= 0 ? tex_[(size_t)m.emissiveTex] : white_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m.tex >= 0 ? tex_[(size_t)m.tex] : white_);
    if (m.doubleSided) glDisable(GL_CULL_FACE); else glEnable(GL_CULL_FACE);
    glDrawElements(GL_TRIANGLES, (GLsizei)b.count, GL_UNSIGNED_INT, (void*)((size_t)b.first * 4));
}

void Background::drawOpaque(const Mat4& viewProj) {
    if (!ready()) return;
    bindCommon();
    for (const BgBatch& b : data_->batches)
        if (data_->materials[(size_t)b.material].alpha != BgMaterial::BLEND && !outside(b, viewProj)) drawBatch(b, viewProj);
    glDisable(GL_CULL_FACE);
}

void Background::drawTransparent(const Mat4& viewProj, const float eye[3]) {
    if (!ready()) return;
    std::vector<std::pair<float, const BgBatch*>> list;
    for (const BgBatch& b : data_->batches) {
        if (data_->materials[(size_t)b.material].alpha != BgMaterial::BLEND || outside(b, viewProj)) continue;
        float d = 0;
        for (int k = 0; k < 3; k++) { const float v = (b.lo[k] + b.hi[k]) / 2 - eye[k]; d += v * v; }
        list.push_back({d, &b});
    }
    if (list.empty()) return;
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    bindCommon();
    glEnable(GL_BLEND);
    // 書き込む色はアルファを掛けた形。映像の穴の手前でも、奥の映像と正しく混ざる
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    for (const auto& i : list) drawBatch(*i.second, viewProj);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
}
