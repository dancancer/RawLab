#pragma once

#include <cstdint>

namespace sony2fuji {

class DemosaicCounterScope {
    uint64_t* previous_;
public:
    explicit DemosaicCounterScope(uint64_t* counter) noexcept;
    ~DemosaicCounterScope() noexcept;
    DemosaicCounterScope(const DemosaicCounterScope&) = delete;
    DemosaicCounterScope& operator=(const DemosaicCounterScope&) = delete;
};

void recordDemosaicExecution() noexcept;

} // namespace sony2fuji
