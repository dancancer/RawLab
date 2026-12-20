#pragma once

#include "sony2fuji/common.h"
#include <array>

namespace sony2fuji {

struct CameraCalibrationOptions {
    float shadowTint = 0.0f;
    float redHue = 0.0f;
    float redSaturation = 0.0f;
    float greenHue = 0.0f;
    float greenSaturation = 0.0f;
    float blueHue = 0.0f;
    float blueSaturation = 0.0f;

    bool valid() const;
    bool active() const {
        return shadowTint != 0.0f || redHue != 0.0f || redSaturation != 0.0f ||
               greenHue != 0.0f || greenSaturation != 0.0f ||
               blueHue != 0.0f || blueSaturation != 0.0f;
    }

    bool operator==(const CameraCalibrationOptions& other) const {
        return shadowTint == other.shadowTint &&
               redHue == other.redHue && redSaturation == other.redSaturation &&
               greenHue == other.greenHue && greenSaturation == other.greenSaturation &&
               blueHue == other.blueHue && blueSaturation == other.blueSaturation;
    }
};

struct PreparedCameraCalibration {
    bool active = false;
    bool hasMatrix = false;
    std::array<float, 9> matrix{1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    float shadowTint = 0.0f;
};

PreparedCameraCalibration prepareCameraCalibration(const CameraCalibrationOptions& options);
RGB applyCameraCalibrationPixel(const RGB& linearSrgb, const PreparedCameraCalibration& prep);
void applyCameraCalibration(ImageData& image, const CameraCalibrationOptions& options);

}
