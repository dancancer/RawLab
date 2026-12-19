#pragma once

#include "domain/recipe/edit_recipe_params.h"

#include <algorithm>
#include <string>

namespace sony2fuji {
namespace recipe_detail {

inline bool isLowerHex64(const std::string& value) {
    return value.size() == 64 &&
        std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

// SDR 文档 v17 / HDR 处理版本 9 只放开端点 y；SDR v18 / HDR 处理版本 10 起端点 x 也放开。
inline ToneCurveEndpoints sdrCurveEndpoints(uint32_t schemaVersion) {
    if (schemaVersion >= 18) return ToneCurveEndpoints::Free;
    return schemaVersion >= 17 ? ToneCurveEndpoints::FreeY : ToneCurveEndpoints::Pinned;
}

inline ToneCurveEndpoints hdrStateCurveEndpoints(uint32_t processingVersion) {
    if (processingVersion >= kHdrProcessingFreeCurveXVersion) return ToneCurveEndpoints::Free;
    return processingVersion >= kHdrProcessingV2GradingCurveVersion
        ? ToneCurveEndpoints::FreeY
        : ToneCurveEndpoints::Pinned;
}

} // namespace recipe_detail
} // namespace sony2fuji
