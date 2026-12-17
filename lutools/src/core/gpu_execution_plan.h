#pragma once

#include "gpu/gpu_memory_budget.h"
#include "gpu/stage_footprint.h"

#include <cstdint>

namespace sony2fuji {

// 执行层级（#933）。数值即 T 编号；本步只产出 Resident、Banded 和 Unsupported，
// PartialResident 留给 G3。Banded 目前就是各后端现有的分带路径，G4 再为它加入预算检查。
enum class GpuExecutionTier : uint8_t {
    Resident = 0,         // T0：整幅常驻
    PartialResident = 1,  // T1：部分常驻（G3）
    Banded = 2,           // T2：GPU 分带
    Unsupported = 3       // T3：Auto 退 CPU，Force 失败
};

enum class GpuPlanLimit : uint8_t {
    None = 0,
    ResidentTotal = 1,    // 整幅常驻总量超过常驻预算
    BufferSize = 2,       // 某个缓冲超过单资源上限
};

// 各尺度的像素尺寸；0 表示与源图相同（Analysis 为 0 时按源图）。
struct GpuPlanSize {
    uint32_t sourceWidth = 0, sourceHeight = 0;
    uint32_t workWidth = 0, workHeight = 0;
    uint32_t geometryWidth = 0, geometryHeight = 0;
    uint32_t outputWidth = 0, outputHeight = 0;
    uint32_t analysisWidth = 0, analysisHeight = 0;  // 去雾分析与色调场的参照尺寸（atmosphereSourceWidth/Height）

    static constexpr GpuPlanSize uniform(uint32_t width, uint32_t height) noexcept {
        return GpuPlanSize{width, height, width, height, width, height, width, height, 0, 0};
    }
};

struct GpuExecutionPlan {
    GpuExecutionTier tier = GpuExecutionTier::Unsupported;
    GpuPlanLimit limit = GpuPlanLimit::None;
    uint64_t residentDeviceBytes = 0;   // 整幅常驻时本地显存缓冲之和
    uint64_t residentLargestBufferBytes = 0;
    uint64_t bandedDeviceBytes = 0;     // 现有分带路径的估计（不作准入依据，G4 前未经实测核对）
    uint64_t hostStagingBytes = 0;      // 读回中转（主机内存）
    uint64_t plannedPeakBytes = 0;      // 所选层级的本地显存峰值；Unsupported 时为整幅常驻量
    uint64_t residentGroups = 0;        // 整幅常驻用到的缓冲组（gpuGroupBit 掩码）
    uint32_t haloRows = 0;
    bool globalPrecompute = false;
    bool bandable = true;
};

// 单个缓冲组在给定尺寸下的字节数与最大单缓冲字节数。
struct GpuGroupBytes {
    uint64_t totalBytes = 0;
    uint64_t largestBytes = 0;
};
GpuGroupBytes gpuBufferGroupBytes(GpuBufferGroup group, const GpuPlanSize& size) noexcept;

// 纯函数：只看阶段、尺寸和预算。预算字段为 0 表示该项不检查。
GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget) noexcept;

const char* gpuExecutionTierName(GpuExecutionTier tier) noexcept;

} // namespace sony2fuji
