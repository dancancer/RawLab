#pragma once

#include "domain/geometry/photo_geometry.h"
#include "base/pixel_buffer.h"
#include "sony2fuji/common.h"
#include "sony2fuji/lens_correction.h"

#include <cstdint>
#include <string>

namespace sony2fuji {

enum class FocusPointStatus : int32_t {
    Unavailable = 0,
    Available = 1,
    ManualFocus = 2,
    NoAfMetadata = 3,
    UnsupportedFormat = 4,
    OutsideCrop = 5,
    NotRaw = 6
};

enum class FocusPointSource : int32_t {
    None = 0,
    SonyFocusLocation = 1,
    SonyFlexibleSpot = 2,
    CanonAfInfo = 3,
    NikonAfInfo = 4,
    FujiFocusPixel = 5,
    OlympusAf = 6,
    PentaxRicohAf = 7,
    PanasonicAf = 8,
    ExifSubjectArea = 9
};

enum class FocusModeKind : int32_t {
    Unknown = 0,
    Auto = 1,
    Manual = 2
};

struct RawFocusPointInfo {
    bool available = false;
    FocusPointStatus status = FocusPointStatus::Unavailable;
    FocusPointSource source = FocusPointSource::None;
    FocusModeKind focusMode = FocusModeKind::Unknown;
    uint32_t orientedSourceWidth = 0;
    uint32_t orientedSourceHeight = 0;
    double normX = 0.0;
    double normY = 0.0;
    double normWidth = 0.0;
    double normHeight = 0.0;
    bool hasBox = false;
    int32_t exifOrientation = 0;
    int32_t rawFlip = 0;
};

struct RawFocusPointProjection {
    bool visible = false;
    bool hasBox = false;
    double normX = 0.0;
    double normY = 0.0;
    double normWidth = 0.0;
    double normHeight = 0.0;
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
};

RenderStatus inspectRawFocusPoint(const std::string& inputPath, RawFocusPointInfo& outInfo);

RenderStatus projectFocusPoint(
    const RawFocusPointInfo& info,
    const GeometryOptions& geometry,
    const LensCorrectionTransform* lensTransform,
    RawFocusPointProjection& outProjection
);

} // namespace sony2fuji
