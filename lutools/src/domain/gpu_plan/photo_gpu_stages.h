#pragma once

#include "domain/recipe/render_params.h"
#include "domain/gpu_plan/stage_footprint.h"

namespace sony2fuji {

struct CanonicalEditState;
struct PipelineEditState;

GpuStageSet photoGpuStages(const RenderParams& params, bool resize) noexcept;

RenderParams photoGpuQueryParams(const PipelineEditState& state);
RenderParams photoGpuQueryParams(const CanonicalEditState& edit, const GeometryOptions& geometry);

}
