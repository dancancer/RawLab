#pragma once

#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/eaw_gpu.h"

namespace sony2fuji {

// 一次渲染的缓冲回收范围。缓冲池在渲染内为分块滤波保留最近调用的工作集；析构时（含各条
// 提前返回）本渲染的设备把空闲量收回固定上限。工作线程共用的进程级设备只由最后一个结束的
// 渲染收回，免得前台预览结束时清掉并发后台导出正在复用的缓冲。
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

} // namespace sony2fuji
