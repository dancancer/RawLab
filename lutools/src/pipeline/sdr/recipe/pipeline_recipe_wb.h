#pragma once

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/master_recipe_overlay.h"

#include <string>

namespace sony2fuji {

struct ProcessingCancellation;
struct PipelineRawCache;

RenderStatus resolveMasterRecipeAutoWb(
    const std::string& inputPath,
    ProcessingVersion processingVersion,
    X3fMode x3fMode,
    RawExposureMode exposureMode,
    PipelineRawCache& rawCache,
    ProcessingCancellation& cancellation,
    std::string& errorDetail,
    float& outTemp,
    float& outTint,
    bool& outMonochrome
);

RenderStatus resolveMasterRecipeOverlayWb(
    const MasterRecipeWbConfig& mr,
    const CanonicalEditState* committed,
    ProcessingVersion processingVersion,
    X3fMode x3fMode,
    RawExposureMode exposureMode,
    PipelineRawCache& rawCache,
    ProcessingCancellation& cancellation,
    std::string& errorDetail,
    RenderParams& params,
    bool& outNeedsCameraLookup
);

}
