#pragma once

#include "sony2fuji/common.h"

namespace sony2fuji {

struct ToneControlsOptions {
    float blackPoint = 0;
    float whitePoint = 0;
    float vibrance = 0;
    bool valid() const;
    bool active() const { return blackPoint != 0 || whitePoint != 0 || vibrance != 0; }
};

float blackWhiteOffset(float luminance, const ToneControlsOptions& options);
RGB applyBlackWhite(const RGB& pixel, const ToneControlsOptions& options);
RGB applyVibrance(const RGB& pixel, const ToneControlsOptions& options);
void applyBlackWhite(ImageData& image, const ToneControlsOptions& options);
void applyVibrance(ImageData& image, const ToneControlsOptions& options);

}
