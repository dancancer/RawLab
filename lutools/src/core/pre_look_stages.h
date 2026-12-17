#pragma once

#include "core/photo_local_masks.h"
#include "core/photo_spot_heal.h"
#include "gpu/stage_footprint.h"

#include <algorithm>

namespace sony2fuji {

// 污点修复与局部蒙版的占用阶段；渲染器和“能否走 GPU”查询共用，二者对同一组编辑得出同一计划。
inline GpuStageSet preLookGpuStages(const SpotHealOptions& spotHeal, const LocalMaskStackOptions& masks) {
    GpuStageSet stages;
    if (spotHeal.active()) stages.add(GpuStage::SpotHeal);
    if (masks.active()) {
        stages.add(GpuStage::LocalMasks);
        // 只有带空间操作的蒙版层才会分配 localMaskWork0/1/Aux（GPU 打包只收 active 的层）。
        if (std::any_of(masks.layers.begin(), masks.layers.end(), [](const LocalMaskLayer& layer) {
                return layer.active() && layer.adjustments.hasSpatialOps();
            })) {
            stages.add(GpuStage::LocalMaskSpatial);
        }
    }
    return stages;
}

} // namespace sony2fuji
