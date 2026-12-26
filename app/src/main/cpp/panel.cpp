// SPDX-License-Identifier: GPL-3.0-only
#include "panel.h"
#include "log.h"

bool Panel::checkExc(const char* where) {
    if (!env_->ExceptionCheck()) return false;
    env_->ExceptionDescribe();
    env_->ExceptionClear();
    LOGE("JNI exception: %s", where);
    return true;
}

bool Panel::init(JNIEnv* env) {
    env_ = env;
    px_.resize((size_t)PANEL_TEX_W * PANEL_TEX_H * 4);
    env->PushLocalFrame(32);

    jclass cfgCls = env->FindClass("android/graphics/Bitmap$Config");
    jfieldID fid = env->GetStaticFieldID(cfgCls, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
    jobject cfg = env->GetStaticObjectField(cfgCls, fid);
    jclass bmpCls = env->FindClass("android/graphics/Bitmap");
    jmethodID create = env->GetStaticMethodID(bmpCls, "createBitmap",
                                              "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    jobject bmp = env->CallStaticObjectMethod(bmpCls, create, PANEL_TEX_W, PANEL_TEX_H, cfg);
    if (checkExc("createBitmap") || !bmp) { env->PopLocalFrame(nullptr); return false; }
    bitmap_ = env->NewGlobalRef(bmp);
    copyPixels_ = env->GetMethodID(bmpCls, "copyPixelsToBuffer", "(Ljava/nio/Buffer;)V");

    jclass cvCls = env->FindClass("android/graphics/Canvas");
    jmethodID cvCtor = env->GetMethodID(cvCls, "<init>", "(Landroid/graphics/Bitmap;)V");
    canvas_ = env->NewGlobalRef(env->NewObject(cvCls, cvCtor, bitmap_));
    drawColor_ = env->GetMethodID(cvCls, "drawColor", "(I)V");
    drawText_ = env->GetMethodID(cvCls, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V");
    drawRect_ = env->GetMethodID(cvCls, "drawRect", "(FFFFLandroid/graphics/Paint;)V");

    jclass pCls = env->FindClass("android/graphics/Paint");
    jmethodID pCtor = env->GetMethodID(pCls, "<init>", "(I)V");
    paint_ = env->NewGlobalRef(env->NewObject(pCls, pCtor, 1 /* ANTI_ALIAS_FLAG */));
    setColor_ = env->GetMethodID(pCls, "setColor", "(I)V");
    setTextSize_ = env->GetMethodID(pCls, "setTextSize", "(F)V");
    bool bad = checkExc("Panel init");
    env->PopLocalFrame(nullptr);
    if (bad) return false;

    glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

void Panel::destroy() {
    if (env_) {
        if (bitmap_) env_->DeleteGlobalRef(bitmap_);
        if (canvas_) env_->DeleteGlobalRef(canvas_);
        if (paint_) env_->DeleteGlobalRef(paint_);
    }
    if (tex_) glDeleteTextures(1, &tex_);
    *this = Panel{};
}

void Panel::text(const std::string& str, float x, float y, uint32_t color, float size) {
    env_->CallVoidMethod(paint_, setTextSize_, (jfloat)size);
    env_->CallVoidMethod(paint_, setColor_, (jint)color);
    jstring s = env_->NewStringUTF(str.c_str());
    if (!s) { checkExc("NewStringUTF"); return; }
    env_->CallVoidMethod(canvas_, drawText_, s, (jfloat)x, (jfloat)y, paint_);
    env_->DeleteLocalRef(s);
}

void Panel::rect(float x, float y, float w, float h, uint32_t color) {
    env_->CallVoidMethod(paint_, setColor_, (jint)color);
    env_->CallVoidMethod(canvas_, drawRect_, (jfloat)x, (jfloat)y, (jfloat)(x + w), (jfloat)(y + h), paint_);
}

void Panel::update(const DrawList& d, int hover, double now) {
    if (!bitmap_) return;
    std::string key;
    for (const auto& t : d.texts) { key += t.s; key += '\n'; }
    for (const auto& b : d.buttons) { key += b.label; key += b.on ? '1' : '0'; }
    if (allocated_ && key == lastKey_ && hover == lastHover_) return;
    // 描き直しは重いので、数値の更新は 0.1 秒おき、ボタンの反応は 0.03 秒おきまでにする
    if (allocated_ && now - lastUpdate_ < (hover != lastHover_ ? 0.03 : 0.1)) return;
    render(d, hover);
    lastKey_ = std::move(key);
    lastHover_ = hover;
    lastUpdate_ = now;
}

void Panel::render(const DrawList& d, int hover) {
    env_->CallVoidMethod(canvas_, drawColor_, (jint)0xFF14181E);   // 不透明なので前の内容は消える
    for (const auto& b : d.buttons) {
        bool hv = b.id == hover;
        uint32_t bg = b.on ? (hv ? 0xFF3A88C8 : 0xFF2A6CA6) : (hv ? 0xFF4A525C : 0xFF2C3238);
        if (hv) rect(b.x - 4, b.y - 4, b.w + 8, b.h + 8, 0xFFFFD84A);
        rect(b.x, b.y, b.w, b.h, bg);
        text(b.label, b.x + 20, b.y + b.h * 0.5f + b.size * 0.36f, b.on ? 0xFFFFFFFF : 0xFFC8D0D8, b.size);
    }
    for (const auto& t : d.texts) text(t.s, t.x, t.y, t.color, t.size);

    jobject buf = env_->NewDirectByteBuffer(px_.data(), (jlong)px_.size());
    env_->CallVoidMethod(bitmap_, copyPixels_, buf);
    env_->DeleteLocalRef(buf);
    if (checkExc("Panel render")) return;

    glBindTexture(GL_TEXTURE_2D, tex_);
    if (!allocated_) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, PANEL_TEX_W, PANEL_TEX_H, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, px_.data());
        allocated_ = true;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, PANEL_TEX_W, PANEL_TEX_H,
                        GL_RGBA, GL_UNSIGNED_BYTE, px_.data());
    }
    glGenerateMipmap(GL_TEXTURE_2D);
}

bool Panel::raycast(const Mat4& panel, const float o[3], const float d[3], float& t, float& px, float& py) {
    Mat4 inv = invRigid(panel);
    float lo[3], ld[3];
    xform(inv, o, 1, lo);
    xform(inv, d, 0, ld);
    if (fabsf(ld[2]) < 1e-6f) return false;
    t = -lo[2] / ld[2];
    if (t <= 0 || t > 2.0f) return false;               // 後ろ向き・2m より遠いものは無視
    float hx = lo[0] + ld[0] * t, hy = lo[1] + ld[1] * t;
    if (fabsf(hx) > PANEL_W / 2 || fabsf(hy) > PANEL_H / 2) return false;
    px = (hx / PANEL_W + 0.5f) * PANEL_TEX_W;
    py = (0.5f - hy / PANEL_H) * PANEL_TEX_H;           // テクスチャは上端が 0
    return true;
}
