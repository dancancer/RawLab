#pragma once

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

// 运行期设备显存不足（E_OUTOFMEMORY）时最多降级重试的次数（#933 G5：T0 -> T1 -> T2）。
inline constexpr uint32_t kMaxGpuTierRetries = 2;

// 最近一次渲染的执行层级诊断（#933 G5），经 sony2fuji_session_get_gpu_execution_report 报告；界面不展示。
// planned 为 false 表示这次渲染没有经过 GPU 执行计划器（GPU 关闭、整条链在 CPU，或该后端还没有分层）。
struct GpuExecutionReport {
    bool planned = false;
    GpuExecutionTier tier = GpuExecutionTier::Unsupported;         // 实际执行层级；没在 GPU 上完成时为 T3
    GpuExecutionTier plannedTier = GpuExecutionTier::Unsupported;  // 降级重试之前，计划器首先选的层级
    uint32_t retries = 0;      // 设备显存不足后的降级重试次数（<= kMaxGpuTierRetries）
    uint32_t bandRows = 0;     // T1/T2：规划的每带输出行数；T0、T3 为 0
    uint32_t haloRows = 0;     // T1/T2：每带上下各多读的行数；T0、T3 为 0
    uint32_t workWidth = 0, workHeight = 0;
    uint64_t plannedPeakBytes = 0;  // 最后一次计划的本地显存峰值
    uint64_t budgetBytes = 0;       // 计划用的常驻预算（DXGI 额度扣除其他占用后的 80%）
};

} // namespace sony2fuji
