#pragma once

#include "domain/recipe/render_params.h"
#include "domain/gpu_plan/stage_footprint.h"

namespace sony2fuji {

struct CanonicalEditState;
struct PipelineEditState;

// 照片 GPU 渲染要用到的显存占用阶段（#933）。渲染器按本次 RenderParams 推导；“能否走 GPU”查询拿不到
// 本次渲染参数，先用 photoGpuQueryParams 从会话编辑状态填出同样的字段，再走这一个推导，所以二者对同一组
// 编辑得出同一计划。resize：输出尺寸与几何输出不同，需要单独的缩放缓冲。
GpuStageSet photoGpuStages(const RenderParams& params, bool resize) noexcept;

// 按 PipelineRenderEngine 给 local_ 赋值的规则，从会话状态（或查询带来的编辑状态 JSON）填出 photoGpuStages
// 读取的字段；只有本次渲染才知道的输出方式（直写缓冲、共享纹理、缩放）不填。定义在 pipeline_query.cpp：
// 它依赖会话状态，D3D11 独立回归测试库只链接 photoGpuStages。
RenderParams photoGpuQueryParams(const PipelineEditState& state);
RenderParams photoGpuQueryParams(const CanonicalEditState& edit, const GeometryOptions& geometry);

} // namespace sony2fuji
