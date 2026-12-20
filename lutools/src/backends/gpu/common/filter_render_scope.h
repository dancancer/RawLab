#pragma once

#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/eaw_gpu.h"

namespace sony2fuji {

class FilterRenderScope {
public:
    explicit FilterRenderScope(FilterExecutionContext* context) noexcept : context_(context) {
        beginFilterRender();
    }
    ~FilterRenderScope() {
        if (context_) releaseIdleFilterBuffers(*context_);
        if (endFilterRender()) {
            releaseIdleStandaloneFilterBuffers();
            releaseIdleStandaloneEawBuffers();
        }
    }
    FilterRenderScope(const FilterRenderScope&) = delete;
    FilterRenderScope& operator=(const FilterRenderScope&) = delete;

private:
    FilterExecutionContext* context_;
};

}
