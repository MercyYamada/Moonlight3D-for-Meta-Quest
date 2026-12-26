// SPDX-License-Identifier: GPL-3.0-only
#include "xr_core.h"
#include "log.h"

#include <GLES2/gl2ext.h>
#include <algorithm>
#include <cstring>
#include <unistd.h>

#ifndef EGL_OPENGL_ES3_BIT_KHR
#define EGL_OPENGL_ES3_BIT_KHR 0x00000040
#endif

bool xrCheck(XrInstance instance, XrResult r, const char* what) {
    if (XR_SUCCEEDED(r)) return true;
    char name[XR_MAX_RESULT_STRING_SIZE] = "";
    if (instance) xrResultToString(instance, r, name);
    LOGE("%s failed: %d %s", what, (int)r, name);
    return false;
}
#define XR(call) xrCheck(instance, (call), #call)

Mat4 fromPose(const XrPosef& p) {
    float x = p.orientation.x, y = p.orientation.y, z = p.orientation.z, w = p.orientation.w;
    Mat4 r = identity();
    r.m[0] = 1 - 2 * (y * y + z * z); r.m[1] = 2 * (x * y + z * w);     r.m[2]  = 2 * (x * z - y * w);
    r.m[4] = 2 * (x * y - z * w);     r.m[5] = 1 - 2 * (x * x + z * z); r.m[6]  = 2 * (y * z + x * w);
    r.m[8] = 2 * (x * z + y * w);     r.m[9] = 2 * (y * z - x * w);     r.m[10] = 1 - 2 * (x * x + y * y);
    r.m[12] = p.position.x; r.m[13] = p.position.y; r.m[14] = p.position.z;
    return r;
}

XrPosef toPose(const Mat4& a) {
    const float* m = a.m;
    XrPosef p{};
    XrQuaternionf& q = p.orientation;
    const float tr = m[0] + m[5] + m[10];
    if (tr > 0) {
        const float s = sqrtf(tr + 1) * 2;
        q = {(m[6] - m[9]) / s, (m[8] - m[2]) / s, (m[1] - m[4]) / s, s / 4};
    } else if (m[0] > m[5] && m[0] > m[10]) {
        const float s = sqrtf(1 + m[0] - m[5] - m[10]) * 2;
        q = {s / 4, (m[1] + m[4]) / s, (m[8] + m[2]) / s, (m[6] - m[9]) / s};
    } else if (m[5] > m[10]) {
        const float s = sqrtf(1 + m[5] - m[0] - m[10]) * 2;
        q = {(m[1] + m[4]) / s, s / 4, (m[6] + m[9]) / s, (m[8] - m[2]) / s};
    } else {
        const float s = sqrtf(1 + m[10] - m[0] - m[5]) * 2;
        q = {(m[8] + m[2]) / s, (m[6] + m[9]) / s, s / 4, (m[1] - m[4]) / s};
    }
    const float n = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    q = {q.x / n, q.y / n, q.z / n, q.w / n};
    p.position = {m[12], m[13], m[14]};
    return p;
}

Mat4 projFov(const XrFovf& f, float n, bool reversed) {
    float tl = tanf(f.angleLeft), tr = tanf(f.angleRight);
    float tu = tanf(f.angleUp),   td = tanf(f.angleDown);
    float w = tr - tl, h = tu - td;
    Mat4 r{};
    r.m[0] = 2 / w;  r.m[8] = (tr + tl) / w;
    r.m[5] = 2 / h;  r.m[9] = (tu + td) / h;
    r.m[10] = reversed ? 0.0f : -1.0f;
    r.m[14] = reversed ? n : -2 * n;
    r.m[11] = -1;
    return r;
}

// ---------------------------------------------------------------- 初期化
bool XrCore::createInstance(JavaVM* vm, jobject activity) {
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    if (XR_SUCCEEDED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                           (PFN_xrVoidFunction*)&initLoader)) && initLoader) {
        XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        li.applicationVM = vm;
        li.applicationContext = activity;
        initLoader((const XrLoaderInitInfoBaseHeaderKHR*)&li);
    }

    // 使える拡張を調べ、必須 2 つ + あれば使うものを有効にする
    uint32_t n = 0;
    if (!XR(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr))) return false;
    std::vector<XrExtensionProperties> props(n, {XR_TYPE_EXTENSION_PROPERTIES});
    if (!XR(xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data()))) return false;

    std::vector<const char*> exts = {XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                                     XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME};
    auto want = [&](const char* name) {
        for (const auto& p : props)
            if (strcmp(p.extensionName, name) == 0) { exts.push_back(name); return true; }
        LOGW("拡張なし: %s", name);
        return false;
    };
    extSurface     = want(XR_KHR_ANDROID_SURFACE_SWAPCHAIN_EXTENSION_NAME);
    extCylinder    = want(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
    extImageLayout = want(XR_FB_COMPOSITION_LAYER_IMAGE_LAYOUT_EXTENSION_NAME);
    extRefreshRate = want(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    extPerf        = want(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    extThread      = want(XR_KHR_ANDROID_THREAD_SETTINGS_EXTENSION_NAME);

    extPassthrough = want(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    extScene = want(XR_FB_SPATIAL_ENTITY_EXTENSION_NAME);
    for (const char* e : {XR_FB_SPATIAL_ENTITY_QUERY_EXTENSION_NAME, XR_FB_SPATIAL_ENTITY_STORAGE_EXTENSION_NAME, XR_FB_SCENE_EXTENSION_NAME})
        extScene = extScene && want(e);
    extSceneCapture = extScene && want(XR_FB_SCENE_CAPTURE_EXTENSION_NAME);

    XrInstanceCreateInfoAndroidKHR aci{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    aci.applicationVM = vm;
    aci.applicationActivity = activity;
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &aci;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.enabledExtensionNames = exts.data();
    strcpy(ci.applicationInfo.applicationName, "Moonlight3D");
    ci.applicationInfo.applicationVersion = 1;
    strcpy(ci.applicationInfo.engineName, "none");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    if (!XR(xrCreateInstance(&ci, &instance))) return false;

    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    if (XR(xrGetInstanceProperties(instance, &ip))) {
        runtimeName = ip.runtimeName;
        LOGI("runtime: %s %d.%d.%d", ip.runtimeName, (int)XR_VERSION_MAJOR(ip.runtimeVersion),
             (int)XR_VERSION_MINOR(ip.runtimeVersion), (int)XR_VERSION_PATCH(ip.runtimeVersion));
    }
    if (extRefreshRate)
        xrGetInstanceProcAddr(instance, "xrGetDisplayRefreshRateFB", (PFN_xrVoidFunction*)&getRefreshRate_);
    return true;
}

bool XrCore::initEgl() {
    dpy_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy_, nullptr, nullptr)) { LOGE("eglInitialize"); return false; }
    const EGLint cfgAttr[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0,
                              EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
                              EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    EGLint num = 0;
    if (!eglChooseConfig(dpy_, cfgAttr, &cfg_, 1, &num) || num < 1) { LOGE("eglChooseConfig"); return false; }
    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    ctx_ = eglCreateContext(dpy_, cfg_, EGL_NO_CONTEXT, ctxAttr);
    if (ctx_ == EGL_NO_CONTEXT) { LOGE("eglCreateContext"); return false; }
    const EGLint pb[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    surf_ = eglCreatePbufferSurface(dpy_, cfg_, pb);
    if (!eglMakeCurrent(dpy_, surf_, surf_, ctx_)) { LOGE("eglMakeCurrent"); return false; }

    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    auto clipControl = (void (*)(GLenum, GLenum))eglGetProcAddress("glClipControlEXT");
    if (ext && strstr(ext, "GL_EXT_clip_control") && clipControl) {
        clipControl(0x8CA1 /* GL_LOWER_LEFT */, 0x935F /* GL_ZERO_TO_ONE */);
        reversedZ = glGetError() == GL_NO_ERROR;
    }
    LOGI("GL: %s / %s / reversedZ=%d", glGetString(GL_RENDERER), glGetString(GL_VERSION), reversedZ);
    return true;
}

bool XrCore::createSwapchains() {
    // sRGB 形式を優先
    uint32_t nf = 0;
    xrEnumerateSwapchainFormats(session, 0, &nf, nullptr);
    std::vector<int64_t> formats(nf);
    xrEnumerateSwapchainFormats(session, nf, &nf, formats.data());
    int64_t format = formats.empty() ? GL_RGBA8 : formats[0];
    for (int64_t f : formats) if (f == GL_SRGB8_ALPHA8) { format = f; break; }

    XrViewConfigurationView vcv[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    uint32_t nv = 0;
    if (!XR(xrEnumerateViewConfigurationViews(instance, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                              2, &nv, vcv))) return false;
    for (int e = 0; e < 2; e++) {
        EyeSwapchain& es = eyes[e];
        es.w = std::min((int)((float)vcv[e].recommendedImageRectWidth * renderScale_) & ~3, (int)vcv[e].maxImageRectWidth);
        es.h = std::min((int)((float)vcv[e].recommendedImageRectHeight * renderScale_) & ~3, (int)vcv[e].maxImageRectHeight);
        XrSwapchainCreateInfo sc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sc.format = format;
        sc.sampleCount = 1;
        sc.width = (uint32_t)es.w; sc.height = (uint32_t)es.h;
        sc.faceCount = 1; sc.arraySize = 1; sc.mipCount = 1;
        if (!XR(xrCreateSwapchain(session, &sc, &es.handle))) return false;

        uint32_t ni = 0;
        xrEnumerateSwapchainImages(es.handle, 0, &ni, nullptr);
        es.images.assign(ni, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        if (!XR(xrEnumerateSwapchainImages(es.handle, ni, &ni, (XrSwapchainImageBaseHeader*)es.images.data())))
            return false;

        // 背景の輪郭のギザギザを減らすため、使えれば 4x MSAA で描く (書き込み時に自動で平均される)
        const char* ext = (const char*)glGetString(GL_EXTENSIONS);
        const auto texMs = (PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC)eglGetProcAddress("glFramebufferTexture2DMultisampleEXT");
        const auto rbMs = (PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC)eglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        es.msaa = ext && strstr(ext, "GL_EXT_multisampled_render_to_texture") && texMs && rbMs;
        const GLenum depthFormat = reversedZ ? GL_DEPTH_COMPONENT32F : GL_DEPTH_COMPONENT24;
        es.fbos.resize(ni);
        glGenFramebuffers((GLsizei)ni, es.fbos.data());
        for (;;) {
            if (!es.depth) glGenRenderbuffers(1, &es.depth);
            glBindRenderbuffer(GL_RENDERBUFFER, es.depth);
            if (es.msaa) rbMs(GL_RENDERBUFFER, 4, depthFormat, es.w, es.h);
            else glRenderbufferStorage(GL_RENDERBUFFER, depthFormat, es.w, es.h);
            GLenum st = GL_FRAMEBUFFER_COMPLETE;
            for (uint32_t i = 0; i < ni && st == GL_FRAMEBUFFER_COMPLETE; i++) {
                glBindFramebuffer(GL_FRAMEBUFFER, es.fbos[i]);
                if (es.msaa) texMs(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, es.images[i].image, 0, 4);
                else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, es.images[i].image, 0);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, es.depth);
                st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            }
            if (st == GL_FRAMEBUFFER_COMPLETE) break;
            LOGE("FBO incomplete: 0x%x (msaa=%d)", st, es.msaa);
            if (!es.msaa) return false;
            es.msaa = false;                                    // MSAA なしでやり直す
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        LOGI("eye %d swapchain %dx%d images=%u msaa=%d", e, es.w, es.h, ni, es.msaa);
    }
    return true;
}

bool XrCore::init(JavaVM* vm, jobject activity) {
    if (!createInstance(vm, activity)) return false;

    XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
    sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!XR(xrGetSystem(instance, &sgi, &systemId_))) return false;

    if (extPassthrough) {
        XrSystemPassthroughPropertiesFB pp{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
        sp.next = &pp;
        passthroughSystem = XR(xrGetSystemProperties(instance, systemId_, &sp)) && pp.supportsPassthrough;
    }

    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReq = nullptr;
    xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR", (PFN_xrVoidFunction*)&getReq);
    XrGraphicsRequirementsOpenGLESKHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    if (!getReq || !XR(getReq(instance, systemId_, &req))) return false;

    if (!initEgl()) return false;

    XrGraphicsBindingOpenGLESAndroidKHR gb{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    gb.display = dpy_; gb.config = cfg_; gb.context = ctx_;
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &gb;
    sci.systemId = systemId_;
    if (!XR(xrCreateSession(instance, &sci, &session))) return false;

    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace.orientation.w = 1.0f;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (!XR(xrCreateReferenceSpace(session, &rs, &local))) return false;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;      // 床の高さを知るため。無くても続行する
    if (!XR(xrCreateReferenceSpace(session, &rs, &stage))) stage = XR_NULL_HANDLE;

    PFN_xrEnumerateDisplayRefreshRatesFB rates = nullptr;
    if (extRefreshRate)
        xrGetInstanceProcAddr(instance, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&rates);
    uint32_t n = 0;
    if (rates && XR(rates(session, 0, &n, nullptr))) {
        refreshRates.resize(n);
        if (!XR(rates(session, n, &n, refreshRates.data()))) refreshRates.clear();
        std::string list;
        for (float x : refreshRates) list += " " + std::to_string((int)lroundf(x));
        LOGI("更新速度の一覧:%s", list.c_str());
    }

    // 96 と 100 は、一覧に出なくても要求できることがある (Quest 3 / 3S / 2)。断られたら一覧から外す
    if (!refreshRates.empty())
        for (float hz : {96.0f, 100.0f})
            if (std::none_of(refreshRates.begin(), refreshRates.end(), [&](float x) { return fabsf(x - hz) < 0.5f; }))
                refreshRates.push_back(hz);
    std::sort(refreshRates.begin(), refreshRates.end());

    return createSwapchains() && createActions();
}

void XrCore::destroySwapchains() {
    for (auto& es : eyes) {
        if (!es.fbos.empty()) glDeleteFramebuffers((GLsizei)es.fbos.size(), es.fbos.data());
        if (es.depth) glDeleteRenderbuffers(1, &es.depth);
        if (es.handle) xrDestroySwapchain(es.handle);
        es = EyeSwapchain{};
    }
}

bool XrCore::setRenderScale(float scale) {
    if (scale == renderScale_) return true;
    const float before = renderScale_;
    glFinish();
    destroySwapchains();
    renderScale_ = scale;
    if (createSwapchains()) return true;
    LOGE("描画解像度 x%.1f を作れないため x%.1f に戻します", (double)scale, (double)before);
    destroySwapchains();
    renderScale_ = before;
    if (!createSwapchains()) exitRequested_ = true;       // 元にも戻せない。続けられない
    return false;
}

void XrCore::destroy() {
    destroySwapchains();
    for (XrSpace s : {leftAim, rightAim, local, stage}) if (s) xrDestroySpace(s);
    if (actionSet_) xrDestroyActionSet(actionSet_);
    if (session) xrDestroySession(session);
    if (instance) xrDestroyInstance(instance);
    if (dpy_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surf_ != EGL_NO_SURFACE) eglDestroySurface(dpy_, surf_);
        if (ctx_ != EGL_NO_CONTEXT) eglDestroyContext(dpy_, ctx_);
        eglTerminate(dpy_);
    }
    *this = XrCore{};
}

// ---------------------------------------------------------------- セッションの状態
void XrCore::pollEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            exitRequested_ = true;
        } else if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto* sc = (const XrEventDataSessionStateChanged*)&ev;
            LOGI("session state -> %d", (int)sc->state);
            switch (sc->state) {
                case XR_SESSION_STATE_READY: {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    if (XR(xrBeginSession(session, &bi))) { running_ = true; applyPerformanceHints(); }
                    break;
                }
                case XR_SESSION_STATE_STOPPING:
                    XR(xrEndSession(session));
                    running_ = false;
                    stopped_ = true;
                    break;
                case XR_SESSION_STATE_EXITING:
                case XR_SESSION_STATE_LOSS_PENDING:
                    exitRequested_ = true;
                    break;
                default: break;
            }
        } else if (onEvent) {
            onEvent(ev);
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

// CPU のクロックを高めに保ち、このスレッドを描画用として優先してもらう。失敗しても動作は続けられる
void XrCore::applyPerformanceHints() {
    if (extPerf) {
        PFN_xrPerfSettingsSetPerformanceLevelEXT setLevel = nullptr;
        xrGetInstanceProcAddr(instance, "xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction*)&setLevel);
        if (setLevel) XR(setLevel(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT));
    }
    if (extThread) {
        PFN_xrSetAndroidApplicationThreadKHR setThread = nullptr;
        xrGetInstanceProcAddr(instance, "xrSetAndroidApplicationThreadKHR", (PFN_xrVoidFunction*)&setThread);
        if (setThread) XR(setThread(session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR, (uint32_t)gettid()));
    }
}

bool XrCore::locate(XrSpace space, XrTime time, XrPosef& pose) const {
    if (!space) return false;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    constexpr XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (XR_FAILED(xrLocateSpace(space, local, time, &loc)) || (loc.locationFlags & need) != need) return false;
    pose = loc.pose;
    return true;
}

bool XrCore::requestRefreshRate(float hz) {
    PFN_xrRequestDisplayRefreshRateFB request = nullptr;
    if (extRefreshRate)
        xrGetInstanceProcAddr(instance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&request);
    if (!request || !XR(request(session, hz))) return false;
    LOGI("更新速度 %.0f Hz を要求", (double)hz);
    return true;
}

float XrCore::refreshRate() const {
    float hz = 0;
    if (getRefreshRate_) getRefreshRate_(session, &hz);
    return hz;
}

// ---------------------------------------------------------------- スワップチェーン
bool XrCore::beginEye(int e) {
    uint32_t idx = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (!XR(xrAcquireSwapchainImage(eyes[e].handle, &ai, &idx))) return false;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    if (!XR(xrWaitSwapchainImage(eyes[e].handle, &wi))) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, eyes[e].fbos[idx]);
    glViewport(0, 0, eyes[e].w, eyes[e].h);
    return true;
}

void XrCore::endEye(int e) {
    const GLenum depth = GL_DEPTH_ATTACHMENT;                   // 深度は使い終わったので書き戻さない
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    XR(xrReleaseSwapchainImage(eyes[e].handle, &ri));
}

// ---------------------------------------------------------------- コントローラー入力
XrPath XrCore::path(const char* s) const {
    XrPath p = XR_NULL_PATH;
    xrCheck(instance, xrStringToPath(instance, s, &p), s);
    return p;
}

XrAction XrCore::makeAction(XrActionType type, const char* name) {
    XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
    ci.actionType = type;
    strncpy(ci.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
    strncpy(ci.localizedActionName, name, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
    XrAction a = XR_NULL_HANDLE;
    XR(xrCreateAction(actionSet_, &ci, &a));
    return a;
}

// アクションはセッションに結び付けた後から足せないので、最終的に使うボタンを最初に全部登録しておく
bool XrCore::createActions() {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy(asci.actionSetName, "main");
    strcpy(asci.localizedActionSetName, "Main");
    if (!XR(xrCreateActionSet(instance, &asci, &actionSet_))) return false;

    aLAim_   = makeAction(XR_ACTION_TYPE_POSE_INPUT, "left_aim");
    aRAim_   = makeAction(XR_ACTION_TYPE_POSE_INPUT, "right_aim");
    aLStick_ = makeAction(XR_ACTION_TYPE_VECTOR2F_INPUT, "left_stick");
    aRStick_ = makeAction(XR_ACTION_TYPE_VECTOR2F_INPUT, "right_stick");
    aLTrig_  = makeAction(XR_ACTION_TYPE_FLOAT_INPUT, "left_trigger");
    aRTrig_  = makeAction(XR_ACTION_TYPE_FLOAT_INPUT, "right_trigger");
    aLGrip_  = makeAction(XR_ACTION_TYPE_FLOAT_INPUT, "left_grip");
    aRGrip_  = makeAction(XR_ACTION_TYPE_FLOAT_INPUT, "right_grip");
    aA_      = makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_a");
    aB_      = makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_b");
    aX_      = makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_x");
    aY_      = makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "button_y");

    const std::vector<XrActionSuggestedBinding> b = {
        {aLAim_,   path("/user/hand/left/input/aim/pose")},
        {aRAim_,   path("/user/hand/right/input/aim/pose")},
        {aLStick_, path("/user/hand/left/input/thumbstick")},
        {aRStick_, path("/user/hand/right/input/thumbstick")},
        {aLTrig_,  path("/user/hand/left/input/trigger/value")},
        {aRTrig_,  path("/user/hand/right/input/trigger/value")},
        {aLGrip_,  path("/user/hand/left/input/squeeze/value")},
        {aRGrip_,  path("/user/hand/right/input/squeeze/value")},
        {aA_,      path("/user/hand/right/input/a/click")},
        {aB_,      path("/user/hand/right/input/b/click")},
        {aX_,      path("/user/hand/left/input/x/click")},
        {aY_,      path("/user/hand/left/input/y/click")},
    };
    XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    sb.countSuggestedBindings = (uint32_t)b.size();
    sb.suggestedBindings = b.data();
    if (!XR(xrSuggestInteractionProfileBindings(instance, &sb))) return false;

    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1;
    ai.actionSets = &actionSet_;
    if (!XR(xrAttachSessionActionSets(session, &ai))) return false;

    XrActionSpaceCreateInfo sci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    sci.poseInActionSpace.orientation.w = 1.0f;
    sci.action = aLAim_;
    if (!XR(xrCreateActionSpace(session, &sci, &leftAim))) return false;
    sci.action = aRAim_;
    return XR(xrCreateActionSpace(session, &sci, &rightAim));
}

float XrCore::getFloat(XrAction a) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO}; gi.action = a;
    XrActionStateFloat s{XR_TYPE_ACTION_STATE_FLOAT};
    xrGetActionStateFloat(session, &gi, &s);
    return s.isActive ? s.currentState : 0.0f;
}

bool XrCore::getBool(XrAction a) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO}; gi.action = a;
    XrActionStateBoolean s{XR_TYPE_ACTION_STATE_BOOLEAN};
    xrGetActionStateBoolean(session, &gi, &s);
    return s.isActive && s.currentState;
}

void XrCore::getStick(XrAction a, float& x, float& y) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO}; gi.action = a;
    XrActionStateVector2f s{XR_TYPE_ACTION_STATE_VECTOR2F};
    xrGetActionStateVector2f(session, &gi, &s);
    auto shape = [](float v) {
        const float dz = 0.15f;
        if (fabsf(v) <= dz) return 0.0f;
        return (fabsf(v) - dz) / (1 - dz) * (v > 0 ? 1.0f : -1.0f);
    };
    x = s.isActive ? shape(s.currentState.x) : 0.0f;
    y = s.isActive ? shape(s.currentState.y) : 0.0f;
}

void XrCore::syncInput(InputState& in) {
    in = InputState{};
    XrActiveActionSet aas{actionSet_, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &aas;
    if (xrSyncActions(session, &si) != XR_SUCCESS) return;      // メニュー表示中など。全部「離した」扱いになる

    in.active = true;
    getStick(aLStick_, in.lx, in.ly);
    getStick(aRStick_, in.rx, in.ry);
    in.lTrig = getFloat(aLTrig_); in.rTrig = getFloat(aRTrig_);
    in.lGrip = getFloat(aLGrip_); in.rGrip = getFloat(aRGrip_);
    in.a = getBool(aA_); in.b = getBool(aB_);
    in.x = getBool(aX_); in.y = getBool(aY_);
}
