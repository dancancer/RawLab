#pragma once

#include "../CatalogModels.h"
#include "sony2fuji_auto_adjust.h"

#include <QString>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace rawlab {

// 与核心 C 接口 sony2fuji_auto_adjust_white_balance 一一对应的白平衡建议状态。
enum class AutoAdjustWbKind {
    Unavailable = 0,
    AsShot = 1,
    Temperature = 2,
    Relative = 3
};

// 核心估算出的自动调整建议值（界面方向与核心单位）。
struct AutoAdjustEstimate {
    double exposure = 0.0;
    AutoAdjustWbKind whiteBalance = AutoAdjustWbKind::Unavailable;
    double temperature = 6500.0;
    double tint = 0.0;
    double asShotTemperature = 0.0;
    double asShotTint = 0.0;
    double contrast = 0.0;
    double highlights = 0.0;
    double shadows = 0.0;
    double blackPoint = 0.0;
    double whitePoint = 0.0;
    double vibrance = 0.0;

    bool operator==(const AutoAdjustEstimate& other) const noexcept;
    bool operator!=(const AutoAdjustEstimate& other) const noexcept { return !(*this == other); }

    static std::optional<AutoAdjustEstimate> fromFfi(const sony2fuji_auto_adjust_result_v1& res) noexcept;
};

struct AutoAdjustJob {
    uint64_t requestId = 0u;
    uint64_t photoEpoch = 0u;
    uint64_t cancelEpoch = 0u;
    std::string photoPath;
    std::string editStateJson;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    sony2fuji_auto_adjust_scene scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO;
};

struct AutoAdjustResult {
    uint64_t requestId = 0u;
    uint64_t photoEpoch = 0u;
    bool ok = false;
    bool cancelled = false;
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    AutoAdjustEstimate estimate{};
    QString x3fDetail;
    QString errorDetail;
};

// 返回不支持自动调整的词条键；空字符串表示当前组合支持自动调整。
QString autoAdjustDisabledReasonKey(
    bool isHdrEditing,
    uint32_t processingVersion,
    bool isX3f,
    uint32_t x3fMode
);

// 集中把估算结果换算并写入八个基础普通滑杆，不动外观、配方、曲线、蒙版、裁切、降噪、锐化等其余项。
DarkroomState applyAutoAdjustEstimate(
    const AutoAdjustEstimate& estimate,
    const DarkroomState& current,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb = std::nullopt
);

// 按统一文案格式生成失败提示；核心给了 X3F 详情时优先使用。
QString formatAutoAdjustFailureMessage(
    sony2fuji_status status,
    const QString& x3fDetail,
    const QString& fallbackDetail
);

}  // namespace rawlab
