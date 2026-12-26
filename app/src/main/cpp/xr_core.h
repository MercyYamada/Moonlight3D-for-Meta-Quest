// SPDX-License-Identifier: GPL-3.0-only
// EGL と OpenXR の面倒をまとめて見る部分。
#pragma once
#include <jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <functional>
#include <string>
#include <vector>
#include "mathx.h"
#include "ui.h"          // InputState

bool xrCheck(XrInstance instance, XrResult r, const char* what);

Mat4 fromPose(const XrPosef& p);
XrPosef toPose(const Mat4& m);                             // 回転と移動だけの行列から
// OpenXR の非対称 FOV から GL 用の射影行列を作る。奥の限界はない (無限遠まで描ける)。
// reversed: 手前 1、無限遠 0 の深度 (glClipControl で 0〜1 にしてあるとき用)
Mat4 projFov(const XrFovf& f, float zNear, bool reversed);

struct EyeSwapchain {
    XrSwapchain handle = XR_NULL_HANDLE;
    int w = 0, h = 0;
    std::vector<XrSwapchainImageOpenGLESKHR> images;
    std::vector<GLuint> fbos;
    GLuint depth = 0;
    bool msaa = false;                                      // 4x アンチエイリアス
};

class XrCore {
public:
    bool init(JavaVM* vm, jobject activity);
    void destroy();

    void pollEvents();
    std::function<void(const XrEventDataBuffer&)> onEvent;  // セッションの状態以外の通知
    bool running() const { return running_; }
    // 終了や中断のとき 1 回だけ true を返す
    bool takeExitRequest() { bool e = exitRequested_; exitRequested_ = false; return e; }
    bool takeStopped() { bool s = stopped_; stopped_ = false; return s; }

    void syncInput(InputState& in);                         // xrSyncActions + 全ボタンの読み取り
    bool locate(XrSpace space, XrTime time, XrPosef& pose) const;   // LOCAL 空間での姿勢
    // 深度を「手前 1、奥 0」の浮動小数で持てるか。遠くの物のちらつきがほぼなくなる
    bool reversedZ = false;

    float refreshRate() const;
    bool requestRefreshRate(float hz);
    std::vector<float> refreshRates;                        // 選べる更新速度 [Hz]

    // 描画解像度の倍率 (推奨の解像度に対して)。フレームの外で呼ぶ
    bool setRenderScale(float scale);

    // 目 e の画像を取得して FBO を結び付ける / 描き終わった画像を返す
    bool beginEye(int e);
    void endEye(int e);

    XrInstance instance = XR_NULL_HANDLE;
    XrSession session = XR_NULL_HANDLE;
    XrSpace local = XR_NULL_HANDLE, stage = XR_NULL_HANDLE;
    XrSpace leftAim = XR_NULL_HANDLE, rightAim = XR_NULL_HANDLE;
    EyeSwapchain eyes[2];
    std::string runtimeName;
    bool extSurface = false, extCylinder = false, extImageLayout = false, extRefreshRate = false;
    bool extPerf = false, extThread = false;
    bool extPassthrough = false, passthroughSystem = false;     // 拡張があるか / 機種が対応しているか
    bool extScene = false, extSceneCapture = false;

private:
    bool createInstance(JavaVM* vm, jobject activity);
    bool initEgl();
    bool createSwapchains();
    void destroySwapchains();
    bool createActions();
    XrPath path(const char* s) const;
    XrAction makeAction(XrActionType type, const char* name);
    float getFloat(XrAction a) const;
    bool getBool(XrAction a) const;
    void getStick(XrAction a, float& x, float& y) const;

    EGLDisplay dpy_ = EGL_NO_DISPLAY;
    EGLConfig cfg_ = nullptr;
    EGLContext ctx_ = EGL_NO_CONTEXT;
    EGLSurface surf_ = EGL_NO_SURFACE;
    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    float renderScale_ = 1;
    bool running_ = false, exitRequested_ = false, stopped_ = false;

    XrActionSet actionSet_ = XR_NULL_HANDLE;
    XrAction aLAim_ = XR_NULL_HANDLE, aRAim_ = XR_NULL_HANDLE;
    XrAction aLStick_ = XR_NULL_HANDLE, aRStick_ = XR_NULL_HANDLE;
    XrAction aLTrig_ = XR_NULL_HANDLE, aRTrig_ = XR_NULL_HANDLE;
    XrAction aLGrip_ = XR_NULL_HANDLE, aRGrip_ = XR_NULL_HANDLE;
    XrAction aA_ = XR_NULL_HANDLE, aB_ = XR_NULL_HANDLE, aX_ = XR_NULL_HANDLE, aY_ = XR_NULL_HANDLE;

    void applyPerformanceHints();

    PFN_xrGetDisplayRefreshRateFB getRefreshRate_ = nullptr;
};
