// SPDX-License-Identifier: GPL-3.0-only
#include "gfx.h"
#include "log.h"
#include "screen.h"          // RectF

#include <GLES2/gl2ext.h>

static const char* VS_COLOR = R"(#version 300 es
layout(location=0) in vec3 aPos;
uniform mat4 uMvp;
void main(){ gl_Position = uMvp * vec4(aPos, 1.0); })";

static const char* FS_COLOR = R"(#version 300 es
precision mediump float;
uniform vec4 uColor;
out vec4 o;
void main(){ o = uColor; })";

static const char* VS_TEX = R"(#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec2 aUv;
uniform mat4 uMvp;
out vec2 vUv;
void main(){ vUv = aUv; gl_Position = uMvp * vec4(aPos, 1.0); })";

static const char* FS_TEX = R"(#version 300 es
precision mediump float;
uniform sampler2D uTex;
in vec2 vUv;
out vec4 o;
void main(){ o = vec4(texture(uTex, vUv).rgb, 1.0); })";

// 映像は sRGB の値で届く。書き込み先が sRGB 形式で、書くときに変換されるため、リニアに直して出す
static const char* FS_VIDEO = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES uTex;
uniform mat4 uTexMatrix;
uniform vec4 uDst, uSrc;
in vec2 vUv;
out vec4 o;
void main(){
    vec2 k = (vUv - uDst.xy) / uDst.zw;
    if (any(lessThan(k, vec2(-0.0005))) || any(greaterThan(k, vec2(1.0005)))) { o = vec4(0.0, 0.0, 0.0, 1.0); return; }
    vec2 p = uSrc.xy + clamp(k, 0.0, 1.0) * uSrc.zw;
    vec3 c = texture(uTex, (uTexMatrix * vec4(p.x, 1.0 - p.y, 0.0, 1.0)).xy).rgb;
    o = vec4(mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)), 1.0);
})";

static GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, nullptr, log); LOGE("shader: %s", log); }
    return s;
}

GLuint linkProgram(const char* vs, const char* fs) {
    GLuint p = glCreateProgram();
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v); glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024]; glGetProgramInfoLog(p, sizeof log, nullptr, log); LOGE("link: %s", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

bool Gfx::init() {
    progColor_ = linkProgram(VS_COLOR, FS_COLOR);
    progTex_ = linkProgram(VS_TEX, FS_TEX);
    if (!progColor_ || !progTex_) return false;
    uColMvp_ = glGetUniformLocation(progColor_, "uMvp");
    uColColor_ = glGetUniformLocation(progColor_, "uColor");
    uTexMvp_ = glGetUniformLocation(progTex_, "uMvp");
    uTexSampler_ = glGetUniformLocation(progTex_, "uTex");
    progVideo_ = linkProgram(VS_TEX, FS_VIDEO);          // 作れなくても、合成レイヤーでの表示はできる
    if (progVideo_) {
        uVidMvp_ = glGetUniformLocation(progVideo_, "uMvp");
        uVidTex_ = glGetUniformLocation(progVideo_, "uTex");
        uVidMatrix_ = glGetUniformLocation(progVideo_, "uTexMatrix");
        uVidDst_ = glGetUniformLocation(progVideo_, "uDst");
        uVidSrc_ = glGetUniformLocation(progVideo_, "uSrc");
    }
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);

    grid_.clear(); axis_.clear();
    // 目の横を通って後ろまで続く長い線は、クリップの計算で乱れることがあるので 1m ごとに区切る
    for (int i = -5; i <= 5; i++) {
        auto& v = i == 0 ? axis_ : grid_;
        const float f = (float)i;
        for (int j = -5; j < 5; j++) {
            const float s = (float)j;
            const float q[] = {f, 0, s, f, 0, s + 1,   s, 0, f, s + 1, 0, f};
            v.insert(v.end(), q, q + 12);
        }
    }
    return true;
}

void Gfx::destroy() {
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (progColor_) glDeleteProgram(progColor_);
    if (progTex_) glDeleteProgram(progTex_);
    if (progVideo_) glDeleteProgram(progVideo_);
    *this = Gfx{};
}

void Gfx::drawColored(const std::vector<float>& xyz, GLenum mode, const Mat4& mvp, float r, float g, float b, float a,
                      int stride) {
    if (xyz.empty()) return;
    glUseProgram(progColor_);
    glUniformMatrix4fv(uColMvp_, 1, GL_FALSE, mvp.m);
    glUniform4f(uColColor_, r, g, b, a);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(xyz.size() * sizeof(float)), xyz.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride * 4, (void*)0);
    glDisableVertexAttribArray(1);
    glDrawArrays(mode, 0, (GLsizei)(xyz.size() / (size_t)stride));
}

void Gfx::drawTexturedQuad(GLuint tex, float w, float h, const Mat4& mvp) {
    const float x = w / 2, y = h / 2;
    const float q[] = {
        -x, -y, 0, 0, 1,   x, -y, 0, 1, 1,   x, y, 0, 1, 0,
        -x, -y, 0, 0, 1,   x,  y, 0, 1, 0,  -x, y, 0, 0, 0,
    };
    glUseProgram(progTex_);
    glUniformMatrix4fv(uTexMvp_, 1, GL_FALSE, mvp.m);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(uTexSampler_, 0);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, (void*)12);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void Gfx::drawHole(const std::vector<float>& mesh, const Mat4& mvp) {
    drawColored(mesh, GL_TRIANGLES, mvp, 0, 0, 0, 0, 5);
}

void Gfx::drawVideo(const std::vector<float>& mesh, const Mat4& mvp, GLuint tex, const float texMatrix[16],
                    const RectF& dst, const RectF& src) {
    if (!progVideo_ || mesh.empty()) return;
    glUseProgram(progVideo_);
    glUniformMatrix4fv(uVidMvp_, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(uVidMatrix_, 1, GL_FALSE, texMatrix);
    glUniform4f(uVidDst_, dst.x, dst.y, dst.w, dst.h);
    glUniform4f(uVidSrc_, src.x, src.y, src.w, src.h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glUniform1i(uVidTex_, 0);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(mesh.size() * sizeof(float)), mesh.data(), GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, (void*)12);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(mesh.size() / 5));
}

void Gfx::drawFloorGrid(const Mat4& mvp) {
    drawColored(grid_, GL_LINES, mvp, 0.10f, 0.14f, 0.20f);
    drawColored(axis_, GL_LINES, mvp, 0.15f, 0.40f, 0.60f);
}
