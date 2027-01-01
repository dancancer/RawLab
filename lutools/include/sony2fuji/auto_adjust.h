#pragma once

#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sony2fuji {

// 可选的场景提示。Auto 只看画面；其余提示只会收紧或放宽对应场景的幅度，不会套风格。
enum class AutoAdjustScene : int32_t {
    Auto,
    Night,
    Sunset,
    Silhouette,
    Snow,
    Stage,
    HighKey,
    LowKey,
    Backlit
};

bool parseAutoAdjustScene(const std::string& name, AutoAdjustScene& scene);

struct AutoAdjustNote {
    const char* field = "";
    float confidence = 0.0f;
    const char* reasonCode = "";
    const char* reason = "";
};

enum class AutoAdjustWhiteBalance {
    Unavailable,  // 没有白平衡标定，保持原样
    AsShot,
    Temperature,  // RAW：绝对色温与色调
    Relative      // 栅格图：相对 6500 K，6500/0 即原片
};

struct AutoAdjustReport {
    float exposureEv = 0.0f;
    // 拍摄时白平衡换算出的色温与色调；仅 RAW 有值。
    float asShotTemperature = 0.0f;
    float asShotTint = 0.0f;
    AutoAdjustWhiteBalance whiteBalance = AutoAdjustWhiteBalance::Unavailable;
    float temperature = 6500.0f;
    float tint = 0.0f;
    // 界面方向：highlights 为负时压暗高光；配方里的 tone.highlights 取反存储。
    float highlights = 0.0f;
    float shadows = 0.0f;
    float blackPoint = 0.0f;
    float whitePoint = 0.0f;
    float vibrance = 0.0f;
    std::vector<AutoAdjustNote> notes;

    // 测光摘要，只用于解释结果和排查，不是可编辑参数。
    float medianEv = 0.0f;
    float keyEv = 0.0f;  // 中央加权中位亮度，相对中灰
    float topEv = 0.0f;  // 最亮 0.5% 的亮度，相对中灰
    // 现场亮度由拍摄参数推算；没有参数时 known 为 false，光圈是猜的时 exact 为 false。
    bool sceneLuminanceKnown = false;
    float sceneLuminanceLog2 = 0.0f;
    bool sceneLuminanceExact = false;
    float dimness = 0.0f;
    float ambience = 0.0f;
    float darkShare = 0.0f;
    float brightShare = 0.0f;
    float nearWhiteShare = 0.0f;

    // 界面方向的对比度增量，0 为不变；配方里的 tone.contrast 存 1 加这个值。目前只有第 5 版 RAW 会给。
    float contrast = 0.0f;
};

// 以拍摄时白平衡和请求中的曝光基准测光，不渲染、不改变会话里的编辑。
// request 必须是不带调整的起点；会话需已应用同一份配方。
sony2fuji_status sessionEstimateAutoAdjust(
    sony2fuji_session* session,
    const sony2fuji_request* request,
    AutoAdjustScene scene,
    AutoAdjustReport& report);

}  // namespace sony2fuji
