// SPDX-License-Identifier: GPL-3.0-only
// 部屋の壁・天井・床・机などの平面。Quest の「スペース設定」で登録した部屋の情報を読む (XR_FB_scene ほか)。
#pragma once
#include <string>
#include <vector>
#include "xr_core.h"

struct RoomPlane {
    XrSpace space = XR_NULL_HANDLE;
    std::string uuid;                      // 16 進 32 文字。次の起動でも同じ
    std::string label;                     // "WALL_FACE" など
    XrRect2Df rect{};                      // 平面の範囲。space の XY 平面の上 [m]
    bool located = false;
    Mat4 pose = translate(0, 0, 0);        // トラッキング空間での space の姿勢

    Mat4 center() const {                  // 範囲の中心。X と Y は rect の辺の向き
        return mul(pose, translate(rect.offset.x + rect.extent.width / 2, rect.offset.y + rect.extent.height / 2, 0));
    }
};

class Room {
public:
    void init(const XrCore& xr);
    void destroy();
    bool supported() const { return supported_; }
    bool canCapture() const { return capture_ != nullptr; }

    // 許可がなければ求め、もらえたら部屋を読む
    void request(JNIEnv* env, jobject activity);
    // Quest の「スペース設定」を開く。終わったら自動で読み直す
    void openSetup();
    void onEvent(const XrEventDataBuffer& ev);
    void update(JNIEnv* env, jobject activity, double now);      // 毎フレーム。許可の待ち
    static bool permitted(JNIEnv* env, jobject activity);
    void query();                                                // 許可を調べずに読む

    // 平面の今の位置を調べる。uuid が空なら全部
    void locate(XrSpace base, XrTime time, const std::string& uuid = "");
    const std::vector<RoomPlane>& planes() const { return planes_; }
    const RoomPlane* find(const std::string& uuid) const;
    // 貼れる平面のうち、レイが最初に当たるもの。なければ nullptr
    const RoomPlane* raycast(const float o[3], const float d[3], float& t) const;
    static bool usable(const RoomPlane& p);

    const std::string& status() const { return status_; }

private:
    void retrieve();
    void finish(XrResult r);
    void setLocatable(XrSpace s);

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSession session_ = XR_NULL_HANDLE;
    bool supported_ = false, waiting_ = false, querying_ = false;
    double checkAt_ = 0;
    XrAsyncRequestIdFB queryId_ = 0, captureId_ = 0;
    std::vector<RoomPlane> planes_, incoming_;
    std::string status_ = "まだ読んでいません";

    PFN_xrQuerySpacesFB query_ = nullptr;
    PFN_xrRetrieveSpaceQueryResultsFB results_ = nullptr;
    PFN_xrGetSpaceComponentStatusFB componentStatus_ = nullptr;
    PFN_xrSetSpaceComponentStatusFB setComponentStatus_ = nullptr;
    PFN_xrGetSpaceBoundingBox2DFB box_ = nullptr;
    PFN_xrGetSpaceSemanticLabelsFB labels_ = nullptr;
    PFN_xrRequestSceneCaptureFB capture_ = nullptr;
};

// 平面に画面を貼るときの向き (トラッキング空間)。at = 貼る場所。表 (+Z) は頭の側、上は現実の上。
// 天井や床では、頭の上の向きに合わせる
Mat4 poseOnPlane(const RoomPlane& p, const float at[3], const Mat4& head);
// その向きで見た平面の幅と高さ
void sizeOnPlane(const RoomPlane& p, const Mat4& pose, float& w, float& h);
