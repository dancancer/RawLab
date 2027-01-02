#include "AutoAdjustTypes.h"

#include "../DisplayV5RelativeWhiteBalance.h"
#include "../LocalizedText.h"
#include "../../Generated/AdjustmentFieldSpec.g.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

inline double cleanZero(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

// 与 Mac 端 Swift Double.rounded() 和核心 std::round 保持一致（向远离零方向四舍五入）。
inline double roundAwayFromZero(double v) noexcept {
    if (!std::isfinite(v) || v == 0.0) return 0.0;
    return v > 0.0 ? std::floor(v + 0.5) : -std::floor(-v + 0.5);
}

inline double round2(double v) noexcept {
    return cleanZero(roundAwayFromZero(v * 100.0) / 100.0);
}

inline float clampFloat(double v, double lo, double hi) noexcept {
    const double clean = std::isfinite(v) ? std::clamp(v, lo, hi) : lo;
    return static_cast<float>(cleanZero(clean));
}

inline std::pair<double, double> exposureRange() noexcept {
    constexpr auto* field = rawlab::generated::findField("light.exposure");
    static_assert(field->model.min.has_value() && field->model.max.has_value());
    return {*field->model.min, *field->model.max};
}

}  // namespace

bool AutoAdjustEstimate::operator==(const AutoAdjustEstimate& other) const noexcept {
    return exposure == other.exposure &&
           whiteBalance == other.whiteBalance &&
           temperature == other.temperature &&
           tint == other.tint &&
           asShotTemperature == other.asShotTemperature &&
           asShotTint == other.asShotTint &&
           contrast == other.contrast &&
           highlights == other.highlights &&
           shadows == other.shadows &&
           blackPoint == other.blackPoint &&
           whitePoint == other.whitePoint &&
           vibrance == other.vibrance;
}

std::optional<AutoAdjustEstimate> AutoAdjustEstimate::fromFfi(
    const sony2fuji_auto_adjust_result_v1& res
) noexcept {
    const float floats[] = {
        res.exposure_ev,
        res.temperature,
        res.tint,
        res.as_shot_temperature,
        res.as_shot_tint,
        res.contrast,
        res.highlights,
        res.shadows,
        res.black_point,
        res.white_point,
        res.vibrance,
    };
    for (float v : floats) {
        if (!std::isfinite(v)) return std::nullopt;
    }

    AutoAdjustEstimate out{};
    out.exposure = static_cast<double>(res.exposure_ev);
    out.temperature = static_cast<double>(res.temperature);
    out.tint = static_cast<double>(res.tint);
    out.asShotTemperature = static_cast<double>(res.as_shot_temperature);
    out.asShotTint = static_cast<double>(res.as_shot_tint);
    out.contrast = static_cast<double>(res.contrast);
    out.highlights = static_cast<double>(res.highlights);
    out.shadows = static_cast<double>(res.shadows);
    out.blackPoint = static_cast<double>(res.black_point);
    out.whitePoint = static_cast<double>(res.white_point);
    out.vibrance = static_cast<double>(res.vibrance);

    switch (res.white_balance) {
        case SONY2FUJI_AUTO_ADJUST_WB_AS_SHOT:
            out.whiteBalance = AutoAdjustWbKind::AsShot;
            break;
        case SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE:
            out.whiteBalance = AutoAdjustWbKind::Temperature;
            break;
        case SONY2FUJI_AUTO_ADJUST_WB_RELATIVE:
            out.whiteBalance = AutoAdjustWbKind::Relative;
            break;
        case SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE:
        default:
            out.whiteBalance = AutoAdjustWbKind::Unavailable;
            break;
    }
    return out;
}

QString autoAdjustDisabledReasonKey(
    bool isHdrEditing,
    uint32_t processingVersion,
    bool isX3f,
    uint32_t x3fMode
) {
    if (isHdrEditing) {
        return QStringLiteral("HDR 模式暂不支持自动调整。");
    }
    if (processingVersion < static_cast<uint32_t>(SONY2FUJI_PROCESSING_BASIC_V3)) {
        return QStringLiteral("自动调整仅支持处理版本 v3 及以上。");
    }
    if (isX3f && x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)) {
        return QStringLiteral("伪红外模式暂不支持自动调整。");
    }
    return {};
}

DarkroomState applyAutoAdjustEstimate(
    const AutoAdjustEstimate& estimate,
    const DarkroomState& current,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
) {
    DarkroomState next = current;
    const auto [expMin, expMax] = exposureRange();

    // 曝光（EV，界面方向与模型一致）
    next.params.exposureEv = clampFloat(round2(estimate.exposure), expMin, expMax);

    // 对比度：先按配方刻度 1 + delta 四舍五入再回到 Linux 的界面增量刻度 [-1, 1]，确保边界舍入与 Mac/命令行一致。
    const double wireContrast = std::clamp(round2(1.0 + estimate.contrast), 0.0, 2.0);
    next.params.contrast = clampFloat(round2(wireContrast - 1.0), -1.0, 1.0);

    // 高光与阴影：Linux 模型本身采用界面方向（高光负值压暗，阴影正值提亮），写给核心时再取反。
    next.params.highlights = clampFloat(round2(estimate.highlights), -1.0, 1.0);
    next.params.shadows = clampFloat(round2(estimate.shadows), -1.0, 1.0);

    // 黑场、白场、自然饱和度：按整数百分比取整后存回 Linux 的 [-1, 1] 刻度。
    const double blackPct = std::clamp(cleanZero(roundAwayFromZero(estimate.blackPoint * 100.0)), -100.0, 100.0);
    const double whitePct = std::clamp(cleanZero(roundAwayFromZero(estimate.whitePoint * 100.0)), -100.0, 100.0);
    const double vibrancePct = std::clamp(cleanZero(roundAwayFromZero(estimate.vibrance * 100.0)), -100.0, 100.0);
    next.params.blackPoint = clampFloat(blackPct / 100.0, -1.0, 1.0);
    next.params.whitePoint = clampFloat(whitePct / 100.0, -1.0, 1.0);
    next.params.vibrance = clampFloat(vibrancePct / 100.0, -1.0, 1.0);

    const bool isLegacyRecipe = (current.lookKind == QStringLiteral("recipe")) && !current.hasActiveRecipeOverlay();
    constexpr double kTempMin = 2000.0;
    constexpr double kTempMax = 50000.0;
    constexpr double kRawTintMin = -150.0;
    constexpr double kRawTintMax = 150.0;

    switch (estimate.whiteBalance) {
        case AutoAdjustWbKind::Unavailable:
            break;
        case AutoAdjustWbKind::AsShot:
            if (!isRaster) {
                next.params.wbMode = 0u;
                if (asShotWb.has_value()) {
                    next.params.wbTempKelvin = clampFloat(asShotWb->first, kTempMin, kTempMax);
                    if (!isLegacyRecipe) {
                        next.params.wbTint = clampFloat(asShotWb->second, kRawTintMin, kRawTintMax);
                    }
                } else {
                    if (estimate.asShotTemperature > 0.0) {
                        next.params.wbTempKelvin = clampFloat(roundAwayFromZero(estimate.asShotTemperature), kTempMin, kTempMax);
                    }
                    if (!isLegacyRecipe) {
                        next.params.wbTint = clampFloat(cleanZero(roundAwayFromZero(estimate.asShotTint)), kRawTintMin, kRawTintMax);
                    }
                }
            }
            break;
        case AutoAdjustWbKind::Temperature:
            if (!isRaster) {
                next.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
                next.params.wbTempKelvin = clampFloat(roundAwayFromZero(estimate.temperature), kTempMin, kTempMax);
                if (!isLegacyRecipe) {
                    next.params.wbTint = clampFloat(cleanZero(roundAwayFromZero(estimate.tint)), kRawTintMin, kRawTintMax);
                }
            }
            break;
        case AutoAdjustWbKind::Relative:
            if (isRaster && !isLegacyRecipe) {
                const bool usesV5Relative = display_v5_wb::usesRelativeSlider(
                    false, false, static_cast<int>(next.params.processingVersion)
                );
                const double tintMin = usesV5Relative ? display_v5_wb::kSliderMin : kRawTintMin;
                const double tintMax = usesV5Relative ? display_v5_wb::kSliderMax : kRawTintMax;
                next.params.wbMode = 0u;
                next.params.wbTempKelvin = clampFloat(roundAwayFromZero(estimate.temperature), kTempMin, kTempMax);
                next.params.wbTint = clampFloat(cleanZero(roundAwayFromZero(estimate.tint)), tintMin, tintMax);
            }
            break;
    }

    return next;
}

QString formatAutoAdjustFailureMessage(
    sony2fuji_status status,
    const QString& x3fDetail,
    const QString& fallbackDetail
) {
    if (status == SONY2FUJI_STATUS_UNSUPPORTED) {
        if (!x3fDetail.isEmpty()) return x3fDetail;
        return localizedText(QStringLiteral("画面几乎全黑或暂不支持自动调整。"));
    }
    QString detail = !x3fDetail.isEmpty() ? x3fDetail : fallbackDetail;
    if (detail.isEmpty()) {
        const char* statusMsg = sony2fuji_status_message(status);
        detail = QString::fromUtf8(statusMsg != nullptr ? statusMsg : "unknown error");
    }
    return localizedText(QStringLiteral("无法自动调整：{0}")).replace(QStringLiteral("{0}"), detail);
}

}  // namespace rawlab
