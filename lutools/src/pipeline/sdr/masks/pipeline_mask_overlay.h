#pragma once

#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/common.h"

#include <string>

namespace sony2fuji {

// 画蒙版区域用的照片。蒙版只和坐标有关时只有画布尺寸，resized 和 region 返回全黑的图。
struct Pipeline::MaskOverlaySource {
    enum class Pixels { None, Decoded, SessionRaw, Reduced };

    Pixels pixels = Pixels::None;
    int canvasWidth = 0;
    int canvasHeight = 0;
    ColorConverter::Matrix3x3 toSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
    float focal35mm = 0.0f;
    ImageData decoded;
    const PageAlignedRgbBuffer* sessionRaw = nullptr;
    std::string reducedKey;  // 刚解码的 RAW 缩小后按这个键留着

    ImageData resized(uint32_t width, uint32_t height, ProcessingVersion version = ProcessingVersion::Legacy) const;
    ImageData region(const RoiSubRect& rect) const;
    BasicToneV3Field buildBasicToneField(
        const RGB& buildWb, const CameraCalibrationOptions& cal, bool fieldAfterCal,
        ProcessingVersion pv, bool displayInput,
        const DisplayV5ExposureWbParams& displayV5ExpWb = {}) const;
};

RenderStatus writeMaskOverlayOutput(
    const std::vector<float>& outWeights,
    uint32_t outW,
    uint32_t outH,
    const Pipeline::MaskOverlayOptions& overlayOptions,
    const Pipeline::MaskOverlayBaseView* baseImage,
    OwnedPixelBuffer& outOverlay
);

}
