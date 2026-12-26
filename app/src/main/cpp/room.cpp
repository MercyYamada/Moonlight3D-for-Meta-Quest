// SPDX-License-Identifier: GPL-3.0-only
#include "room.h"
#include "log.h"

#include <algorithm>

#define XR(call) xrCheck(instance_, (call), #call)

static constexpr const char* PERMISSION = "com.oculus.permission.USE_SCENE";
static constexpr float MAX_RAY = 30;

void Room::init(const XrCore& xr) {
    instance_ = xr.instance;
    session_ = xr.session;
    if (!xr.extScene) { status_ = "この機種では使えません"; return; }
    auto get = [&](const char* name, auto& f) { return XR_SUCCEEDED(xrGetInstanceProcAddr(instance_, name, (PFN_xrVoidFunction*)&f)) && f; };
    supported_ = get("xrQuerySpacesFB", query_) && get("xrRetrieveSpaceQueryResultsFB", results_) &&
                 get("xrGetSpaceComponentStatusFB", componentStatus_) && get("xrSetSpaceComponentStatusFB", setComponentStatus_) &&
                 get("xrGetSpaceBoundingBox2DFB", box_) && get("xrGetSpaceSemanticLabelsFB", labels_);
    if (!supported_) status_ = "この機種では使えません";
    if (xr.extSceneCapture && !get("xrRequestSceneCaptureFB", capture_)) capture_ = nullptr;
}

void Room::destroy() {
    for (const auto* list : {&planes_, &incoming_}) for (const RoomPlane& p : *list) xrDestroySpace(p.space);
    *this = Room{};
}

// ---------------------------------------------------------------- 許可
bool Room::permitted(JNIEnv* env, jobject activity) {
    jclass c = env->GetObjectClass(activity);
    jmethodID check = env->GetMethodID(c, "checkSelfPermission", "(Ljava/lang/String;)I");
    jstring s = env->NewStringUTF(PERMISSION);
    const bool ok = check && env->CallIntMethod(activity, check, s) == 0;     // PERMISSION_GRANTED = 0
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->DeleteLocalRef(s);
    env->DeleteLocalRef(c);
    return ok;
}

void Room::request(JNIEnv* env, jobject activity) {
    if (!supported_ || querying_) return;
    if (permitted(env, activity)) { waiting_ = false; query(); return; }
    jclass c = env->GetObjectClass(activity), sc = env->FindClass("java/lang/String");
    jmethodID ask = env->GetMethodID(c, "requestPermissions", "([Ljava/lang/String;I)V");
    jstring s = env->NewStringUTF(PERMISSION);
    jobjectArray a = env->NewObjectArray(1, sc, s);
    if (ask) env->CallVoidMethod(activity, ask, a, (jint)1);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->DeleteLocalRef(a);
    env->DeleteLocalRef(s);
    env->DeleteLocalRef(sc);
    env->DeleteLocalRef(c);
    waiting_ = true;                               // 結果の通知は受け取れないので、update で様子を見る
    status_ = "空間データの許可を待っています";
}

void Room::update(JNIEnv* env, jobject activity, double now) {
    if (!waiting_ || now < checkAt_) return;
    checkAt_ = now + 0.5;
    if (!permitted(env, activity)) return;
    waiting_ = false;
    query();
}

// ---------------------------------------------------------------- 読み取り
void Room::query() {
    if (!supported_ || querying_) return;
    XrSpaceStorageLocationFilterInfoFB where{XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB};
    where.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    XrSpaceComponentFilterInfoFB filter{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB};
    filter.next = &where;
    filter.componentType = XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB;
    XrSpaceQueryInfoFB q{XR_TYPE_SPACE_QUERY_INFO_FB};
    q.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB;
    q.maxResultCount = 1024;
    q.filter = (const XrSpaceFilterInfoBaseHeaderFB*)&filter;
    if (!XR(query_(session_, (const XrSpaceQueryInfoBaseHeaderFB*)&q, &queryId_))) { status_ = "部屋を読めません (Logcat を確認)"; return; }
    querying_ = true;
    status_ = "部屋を読んでいます...";
}

void Room::openSetup() {
    if (!capture_) return;
    XrSceneCaptureRequestInfoFB ci{XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB};
    if (XR(capture_(session_, &ci, &captureId_))) status_ = "スペース設定を開いています...";
    else status_ = "スペース設定を開けません (Quest の設定から開いてください)";
}

void Room::onEvent(const XrEventDataBuffer& ev) {
    if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB) {
        if (querying_ && ((const XrEventDataSpaceQueryResultsAvailableFB*)&ev)->requestId == queryId_) retrieve();
    } else if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB) {
        const auto& e = *(const XrEventDataSpaceQueryCompleteFB*)&ev;
        if (querying_ && e.requestId == queryId_) finish(e.result);
    } else if (ev.type == XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB) {
        const auto& e = *(const XrEventDataSceneCaptureCompleteFB*)&ev;
        LOGI("スペース設定の終了: %d", (int)e.result);
        if (e.requestId == captureId_) query();
    }
}

void Room::retrieve() {
    XrSpaceQueryResultsFB r{XR_TYPE_SPACE_QUERY_RESULTS_FB};
    if (!XR(results_(session_, queryId_, &r)) || r.resultCountOutput == 0) return;
    std::vector<XrSpaceQueryResultFB> list(r.resultCountOutput);
    r.resultCapacityInput = (uint32_t)list.size();
    r.results = list.data();
    if (!XR(results_(session_, queryId_, &r))) return;
    list.resize(std::min((size_t)r.resultCountOutput, list.size()));
    for (const auto& x : list) {
        RoomPlane p;
        p.space = x.space;
        for (uint8_t b : x.uuid.data) p.uuid += fmt("%02x", b);
        char text[256];
        XrSemanticLabelsFB l{XR_TYPE_SEMANTIC_LABELS_FB};
        l.bufferCapacityInput = sizeof text;
        l.buffer = text;
        XrSpaceComponentStatusFB st{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
        if (XR_SUCCEEDED(componentStatus_(x.space, XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, &st)) && st.enabled &&
            XR(labels_(session_, x.space, &l)))
            p.label.assign(text, std::min((size_t)l.bufferCountOutput, sizeof text));
        while (!p.label.empty() && p.label.back() == '\0') p.label.pop_back();
        if (!XR(box_(session_, x.space, &p.rect))) p.rect = {};       // 範囲がなければ usable で除かれる
        setLocatable(x.space);
        incoming_.push_back(p);
    }
}

void Room::setLocatable(XrSpace s) {
    XrSpaceComponentStatusFB st{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
    if (XR_SUCCEEDED(componentStatus_(s, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &st)) && (st.enabled || st.changePending)) return;
    XrSpaceComponentStatusSetInfoFB i{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB};
    i.componentType = XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB;
    i.enabled = XR_TRUE;
    XrAsyncRequestIdFB id = 0;
    XR(setComponentStatus_(s, &i, &id));           // 終わると locate で位置が取れるようになる
}

void Room::finish(XrResult r) {
    querying_ = false;
    if (!xrCheck(instance_, r, "部屋の読み取り")) {
        for (const RoomPlane& p : incoming_) xrDestroySpace(p.space);
        incoming_.clear();
        status_ = "部屋を読めません (Logcat を確認)";
        return;
    }
    for (const RoomPlane& old : planes_)
        if (std::none_of(incoming_.begin(), incoming_.end(), [&](const RoomPlane& n) { return n.space == old.space; }))
            xrDestroySpace(old.space);
    planes_ = std::move(incoming_);
    incoming_.clear();
    int walls = 0, others = 0;
    for (const RoomPlane& p : planes_) {
        LOGI("部屋: %s %.2f x %.2f m", p.label.c_str(), (double)p.rect.extent.width, (double)p.rect.extent.height);
        if (usable(p)) (p.label.find("WALL") != std::string::npos ? walls : others)++;
    }
    status_ = planes_.empty() ? "部屋が登録されていません" : fmt("壁 %d 面、そのほか %d 面を読みました", walls, others);
}

void Room::locate(XrSpace base, XrTime time, const std::string& uuid) {
    for (RoomPlane& p : planes_) {
        if (!uuid.empty() && p.uuid != uuid) continue;
        XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
        constexpr XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        p.located = XR_SUCCEEDED(xrLocateSpace(p.space, base, time, &l)) && (l.locationFlags & need) == need;
        if (p.located) p.pose = fromPose(l.pose);
    }
}

const RoomPlane* Room::find(const std::string& uuid) const {
    for (const RoomPlane& p : planes_) if (p.uuid == uuid) return &p;
    return nullptr;
}

// 壁と同じ面にあるドアや窓は除く (下の壁に貼れる)
bool Room::usable(const RoomPlane& p) {
    if (p.rect.extent.width < 0.1f || p.rect.extent.height < 0.1f) return false;
    for (const char* s : {"DOOR", "WINDOW", "WALL_ART", "OPENING", "INVISIBLE"}) if (p.label.find(s) != std::string::npos) return false;
    return true;
}

const RoomPlane* Room::raycast(const float o[3], const float d[3], float& t) const {
    const RoomPlane* best = nullptr;
    t = MAX_RAY;
    for (const RoomPlane& p : planes_) {
        if (!p.located || !usable(p)) continue;
        const Mat4 inv = invRigid(p.center());     // 表裏はどちらでもよい
        float lo[3], ld[3];
        xform(inv, o, 1, lo);
        xform(inv, d, 0, ld);
        if (fabsf(ld[2]) < 1e-4f) continue;
        const float k = -lo[2] / ld[2];
        if (k <= 0 || k >= t) continue;
        if (fabsf(lo[0] + ld[0] * k) > p.rect.extent.width / 2 || fabsf(lo[1] + ld[1] * k) > p.rect.extent.height / 2) continue;
        t = k;
        best = &p;
    }
    return best;
}

// ---------------------------------------------------------------- 向き
Mat4 poseOnPlane(const RoomPlane& p, const float at[3], const Mat4& head) {
    float n[3], side = 0;
    for (int k = 0; k < 3; k++) { n[k] = p.pose.m[8 + k]; side += (head.m[12 + k] - at[k]) * n[k]; }
    if (side < 0) for (float& x : n) x = -x;
    float up[3] = {0, 1, 0};
    if (fabsf(n[1]) > 0.7f) {                      // 天井、床、机
        const float a = head.m[4] * n[0] + head.m[5] * n[1] + head.m[6] * n[2];
        const bool tilted = 1 - a * a > 0.1f;      // 見上げるか見下ろしている。そうでなければ、正面の向きから決める
        for (int k = 0; k < 3; k++) up[k] = tilted ? head.m[4 + k] : -head.m[8 + k] * (n[1] > 0 ? 1.0f : -1.0f);
    }
    float d = 0, l = 0;
    for (int k = 0; k < 3; k++) d += up[k] * n[k];
    for (int k = 0; k < 3; k++) { up[k] -= n[k] * d; l += up[k] * up[k]; }
    l = sqrtf(l);
    Mat4 r = translate(at[0], at[1], at[2]);
    for (int k = 0; k < 3; k++) { r.m[8 + k] = n[k]; r.m[4 + k] = up[k] / l; }
    r.m[0] = r.m[5] * r.m[10] - r.m[6] * r.m[9];   // X = Y × Z
    r.m[1] = r.m[6] * r.m[8] - r.m[4] * r.m[10];
    r.m[2] = r.m[4] * r.m[9] - r.m[5] * r.m[8];
    return r;
}

void sizeOnPlane(const RoomPlane& p, const Mat4& pose, float& w, float& h) {
    float c = 0;                                   // 画面の右と、範囲の X 辺がそろっているか
    for (int k = 0; k < 3; k++) c += pose.m[k] * p.pose.m[k];
    const bool same = fabsf(c) > 0.7071f;
    w = same ? p.rect.extent.width : p.rect.extent.height;
    h = same ? p.rect.extent.height : p.rect.extent.width;
}
