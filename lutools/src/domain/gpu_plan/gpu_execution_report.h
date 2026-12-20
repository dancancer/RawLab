#pragma once

#include <cstdint>

namespace sony2fuji {

enum class GpuExecutionTier : uint8_t {
    Resident = 0,
    PartialResident = 1,
    Banded = 2,
    Unsupported = 3
};

inline constexpr uint32_t kMaxGpuTierRetries = 2;

struct GpuExecutionReport {
    bool planned = false;
    GpuExecutionTier tier = GpuExecutionTier::Unsupported;
    GpuExecutionTier plannedTier = GpuExecutionTier::Unsupported;
    uint32_t retries = 0;
    uint32_t bandRows = 0;
    uint32_t haloRows = 0;
    uint32_t workWidth = 0, workHeight = 0;
    uint64_t plannedPeakBytes = 0;
    uint64_t budgetBytes = 0;
};

}
