// SPDX-License-Identifier: GPL-3.0-only
#include "video_texture.h"
#include "log.h"

#include <GLES2/gl2ext.h>
#include <android/surface_texture_jni.h>

ANativeWindow* VideoTexture::prepare(JNIEnv* env, int w, int h) {
    if (window_ && w == w_ && h == h_) return window_;
    destroy();
    env_ = env;
    glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex_);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    jclass cls = env->FindClass("android/graphics/SurfaceTexture");
    jobject o = env->NewObject(cls, env->GetMethodID(cls, "<init>", "(I)V"), (jint)tex_);
    if (!env->ExceptionCheck() && o) {
        env->CallVoidMethod(o, env->GetMethodID(cls, "setDefaultBufferSize", "(II)V"), (jint)w, (jint)h);
        object_ = env->NewGlobalRef(o);
        st_ = ASurfaceTexture_fromSurfaceTexture(env, object_);
        if (st_) window_ = ASurfaceTexture_acquireANativeWindow(st_);
    }
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    if (o) env->DeleteLocalRef(o);
    env->DeleteLocalRef(cls);
    if (!window_) { LOGE("video: SurfaceTexture を作れません"); destroy(); return nullptr; }
    w_ = w;
    h_ = h;
    LOGI("video: SurfaceTexture %dx%d を作成", w, h);
    return window_;
}

void VideoTexture::update() {
    if (!st_) return;
    const int r = ASurfaceTexture_updateTexImage(st_);
    if (r != 0) { LOGW("video: updateTexImage %d", r); return; }
    ASurfaceTexture_getTransformMatrix(st_, matrix_);
}

void VideoTexture::destroy() {
    if (window_) ANativeWindow_release(window_);
    if (st_) ASurfaceTexture_release(st_);
    if (object_) {
        env_->CallVoidMethod(object_, env_->GetMethodID(env_->GetObjectClass(object_), "release", "()V"));
        env_->DeleteGlobalRef(object_);
    }
    if (tex_) glDeleteTextures(1, &tex_);
    *this = VideoTexture{};
}
