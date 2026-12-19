#pragma once

#include "gpu/gpu_memory_budget.h"
#include "gpu/stage_footprint.h"

#include <cstdint>

namespace sony2fuji {

// 执行层级（#933）。数值即 T 编号：T0 整幅常驻、T1 部分常驻（前段线性阶段常驻、后段分带，G3）、
// T2 现有分带（G4 加入蒙版/污点修复与预算检查）、T3 不支持（Auto 退 CPU，Force 失败）。
enum class GpuExecutionTier : uint8_t {
    Resident = 0,         // T0：整幅常驻
    PartialResident = 1,  // T1：部分常驻（前段线性阶段常驻，后段分带）
    Banded = 2,           // T2：GPU 分带
    Unsupported = 3       // T3：Auto 退 CPU，Force 失败
};

enum class GpuPlanLimit : uint8_t {
    None = 0,
    ResidentTotal = 1,    // 整幅常驻总量超过常驻预算
    BufferSize = 2,       // 某个缓冲超过单资源上限
    LegacyBuffer = 3,     // 能分带的配方：某个缓冲超过旧常驻规则的单缓冲上限，按改动前的选择走分带
    HostStaging = 4,      // T1 主机中转线性图超过主机中转预算（hostStagingBudgetBytes > 0 时检查）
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
    uint64_t residentDeviceBytes = 0;                // 整幅常驻（T0）时本地显存缓冲之和
    uint64_t residentLargestBufferBytes = 0;
    uint64_t partialResidentDeviceBytes = 0;         // 部分常驻（T1）本地显存峰值：max(前段常驻, 后段分带)
    uint64_t partialResidentLargestBufferBytes = 0;  // T1 最大单缓冲字节数
    uint64_t partialHostTransferBytes = 0;           // T1 前后段主机中转整幅线性图的字节数（workW * workH * 12）
    uint64_t bandedDeviceBytes = 0;                  // 现有分带路径的估计（不作准入依据，G4 前未经实测核对）
    uint64_t hostStagingBytes = 0;                   // 读回中转（主机内存）
    uint64_t plannedPeakBytes = 0;                   // 所选层级的本地显存峰值；Unsupported 时为整幅常驻量
    uint64_t residentGroups = 0;                     // T0 整幅常驻用到的缓冲组（gpuGroupBit 掩码）
    uint64_t partialResidentGroups = 0;              // T1 前段常驻用到的缓冲组（gpuGroupBit 掩码）
    uint32_t haloRows = 0;
    bool globalPrecompute = false;
    bool bandable = true;
    bool partialResidentSupported = true;
};

// 单个缓冲组在给定尺寸下的字节数与最大单缓冲字节数。
struct GpuGroupBytes {
    uint64_t totalBytes = 0;
    uint64_t largestBytes = 0;
};
GpuGroupBytes gpuBufferGroupBytes(GpuBufferGroup group, const GpuPlanSize& size) noexcept;

// 纯函数：只看阶段、尺寸和预算。预算字段为 0 表示未知，该项规则不放行。选择规则（#933 G2/G3）：
// - 旧规则下本来就常驻（除色度降噪 guided 条带外，每个缓冲 <= legacyResidentBufferBytes）：T0；
// - 否则含不能分带的阶段（局部蒙版、污点修复、共享纹理输出），且 T0 总量 <= 常驻预算、
//   每个缓冲 <= 单资源上限：T0；
// - 否则能分带的配方走现有分带（T2；125 实测 60 MP 重配方常驻并不比分带快，却多占约 6 GiB 显存）；
// - 否则支持部分常驻（不含共享纹理输出），且 T1 峰值 <= 常驻预算、最大单缓冲 <= 单资源上限、
//   主机中转量 <= 主机中转预算（非 0 时检查）：T1（前段线性阶段常驻，后段分带）；
// - 否则不支持（T3：Auto 退 CPU，Force 失败）。
GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget) noexcept;

// #933 G6：没有阶段登记表的渲染路径（HDR）先按自己的分配算好占用，再走同一个预算选择 T0/T2/T3。
struct GpuFootprintTotals {
    uint64_t residentDeviceBytes = 0;         // 整幅常驻时本地显存缓冲之和（含固定小表）
    uint64_t residentLargestBufferBytes = 0;
    uint64_t legacyResidentBytes = 0;         // 改动前的常驻规则比较的总量（与 legacyResidentBufferBytes 比）
    uint64_t bandedDeviceBytes = 0;           // 分带峰值（含固定小表与一次扩容时新旧缓冲并存）
    uint64_t bandedLargestBufferBytes = 0;
    bool bandable = true;
};

// 纯函数。预算 source 为 Unknown 时 residentBudgetBytes 不参与判断（保持改动前的行为）；
// 其余来源下 residentBudgetBytes（可用额度的 80%，可能为 0）就是上限。选择规则：
// - 能分带：legacyResidentBytes <= legacyResidentBufferBytes、最大单缓冲 <= 单资源上限、
//   且整幅常驻总量 <= 常驻预算：T0；否则分带峰值 <= 常驻预算且分带单缓冲 <= 单资源上限：T2；否则 T3；
// - 不能分带（共享纹理输出）：最大单缓冲 <= 单资源上限，且总量 <= 常驻预算（来源未知时按旧规则比较）：T0；
//   否则 T3（Auto 退 CPU，Force 失败）。
GpuExecutionPlan planGpuFootprint(const GpuFootprintTotals& footprint, const GpuMemoryBudget& budget) noexcept;

const char* gpuExecutionTierName(GpuExecutionTier tier) noexcept;

} // namespace sony2fuji
