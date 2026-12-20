#pragma once
#include "sony2fuji/common.h"
#include "sony2fuji/lens_correction.h"

namespace sony2fuji {

LensCorrectionReport applyDisplayLensCorrection(ImageData& image,
    std::shared_ptr<const LensCorrectionDatabase> database, const LensMetadata& metadata,
    const LensCorrectionOptions& options, int sourceOrientation);

}
