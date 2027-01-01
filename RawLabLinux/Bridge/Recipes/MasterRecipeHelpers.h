#pragma once

#include "../CatalogModels.h"

#include <optional>
#include <utility>

namespace rawlab {

// 套用 v6 大师配方：保留 5 项用户基础值，仅写 masterRecipeID、settingsVersion: 6、recipeOverlay 与风格项；
// 若当前为旧记录（无匹配 recipeOverlay），先将曝光/高光/阴影/色调归零并保留 RAW 自定义色温。
void applyMasterRecipeToState(
    DarkroomState& state,
    const MasterRecipeInfo& recipe,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
);

// 取消大师配方：v6 记录只清配方、recipeOverlay 与风格项（含柔焦/胶片模拟），保留 5 项用户基础值；
// 旧记录保持既有行为。
void clearMasterRecipeFromState(
    DarkroomState& state,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
);

// 判断当前 5 项基础调整（曝光、色温、色调、高光、阴影）是否偏离原片默认。
bool hasNonOriginalBaseAdjustments(const DarkroomState& state, bool isRaster) noexcept;

// 将 5 项基础调整恢复为原片默认（供“从原片套用”使用）。
void resetBaseAdjustmentsToOriginal(
    DarkroomState& state,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
);

// 按 v6 规则随强度 s∈[0,2] 缩放柔焦（仅缩 intensity）与胶片模拟（仅缩 strength）；s=0 置 enabled=false。
AnalogDiffusionState scaleAnalogDiffusionForRecipe(const AnalogDiffusionState& src, double strength);
AnalogFilmState scaleAnalogFilmForRecipe(const AnalogFilmState& src, double strength);

}  // namespace rawlab
