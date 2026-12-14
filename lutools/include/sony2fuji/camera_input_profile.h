#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/dcp_compiler.h"
#include "sony2fuji/dcp_look.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sony2fuji {

enum class CameraInputProfileError : uint32_t {
    None = 0,
    Malformed = 1,
    TooLarge = 2,
    TripleIlluminant = 3,
    UnsupportedIlluminant = 4,
    InvalidCalibration = 5,
    InvalidTable = 6,
    InvalidToneCurve = 7,
    UnsupportedStages = 8,
    CameraModelMismatch = 9,
    UnsupportedSource = 10,
    UnsupportedProcessingVersion = 11,
    NonIdentityDngCalibration = 12,
    DngVersionTooNew = 13,
};

struct InputProfileCalibration {
    uint16_t illuminant = 0; // DNG CalibrationIlluminant tag (50778 / 50779)
    double temperatureK = 0.0;
    std::array<double, 9> colorMatrix{}; // XYZ -> camera
    bool hasForwardMatrix = false;
    std::array<double, 9> forwardMatrix{}; // white-balanced camera -> XYZ D50
    DcpTable hueSatMap; // optional; empty entries when absent
};

struct CameraInputProfile {
    std::string uniqueCameraModel;
    std::string profileName;
    std::array<uint8_t, 32> sha256{};
    // 1 or 2 calibrations; sorted ascending by temperatureK when 2 are present.
    std::vector<InputProfileCalibration> calibrations;
    DcpTable lookTable; // optional; empty entries when absent
    std::optional<std::array<double, 4097>> tone; // optional Adobe spline resampled to 4097 samples
    // Recorded for profile identity only (D6); never applied during scene-linear decode.
    double baselineExposureOffset = 0.0;
    uint32_t defaultBlackRender = 1;
};

struct InputProfileOptions {
    bool hueSatMap = true;
    bool lookTable = true;
    bool toneCurve = false;
};

struct ResolvedInputTransform {
    double temperatureK = 6500.0;
    double tint = 0.0;
    double whiteX = 0.3127;
    double whiteY = 0.3290;
    double weight1 = 1.0; // reciprocal-temperature (mired) weight for calibrations[0]
    bool usedForwardMatrix = false;

    std::array<double, 9> colorMatrix{};               // interpolated XYZ -> camera
    std::array<double, 9> cameraBalancedToXyzD50{};    // white-balanced camera -> XYZ D50
    std::array<double, 9> cameraBalancedToProPhoto{};  // white-balanced camera -> linear ProPhoto
    std::array<double, 9> proPhotoToLinearSrgb{};      // linear ProPhoto -> linear BT.709/sRGB
    std::array<double, 9> cameraBalancedToLinearSrgb{}; // linear approximation (no HSV/tone)

    DcpTable hueSatMap; // interpolated if enabled & present
    DcpTable lookTable; // copied if enabled & present
    bool applyToneCurve = false;
    std::array<double, 4097> tone{};
    double toneSlopeAtOne = 1.0;

    bool hasNonLinearStages() const noexcept {
        return !hueSatMap.entries.empty() || !lookTable.entries.empty() || applyToneCurve;
    }

    // Evaluates unbounded scene-linear white-balanced camera RGB -> unbounded linear BT.709/sRGB.
    // Never clamps pixel values to [0, 1]; negative out-of-ProPhoto inputs pass through HSV tables
    // unchanged and increment *outOfProPhotoCount when non-null.
    RGB applyPixel(const RGB& balancedCameraRgb, uint64_t* outOfProPhotoCount = nullptr) const noexcept;
};

// Maps DNG CalibrationIlluminant tag value to correlated color temperature (Kelvin).
// Returns 0.0 for unknown or custom illuminants (e.g., 255).
double dngIlluminantTemperature(uint16_t illuminant) noexcept;

// Parses and validates a standalone .dcp binary buffer for scene-linear RAW input calibration.
std::optional<CameraInputProfile> parseCameraInputProfile(
    const void* data,
    std::size_t size,
    CameraInputProfileError& error);

// Reads embedded camera profiles from a DNG file's IFD0 and ExtraCameraProfiles (tag 50933).
// Non-DNG buffers return an empty vector.
std::vector<CameraInputProfile> readDngEmbeddedProfiles(const void* data, std::size_t size);

// Resolves dual-illuminant mired interpolation and builds the per-pixel scene-linear transform
// from white-balanced camera RGB to unbounded linear BT.709/sRGB.
std::optional<ResolvedInputTransform> resolveInputTransform(
    const CameraInputProfile& profile,
    const std::array<double, 3>& cameraNeutral,
    const InputProfileOptions& options = {});

// Computes green-normalized white-balance multipliers from (temperature, tint) using the
// profile's dual-illuminant ColorMatrix interpolation.
bool computeInputProfileWhiteBalance(
    const CameraInputProfile& profile,
    double temperature,
    double tint,
    float multipliers[4]);

// Solves (temperature, tint) from a camera neutral chromaticity using the profile's
// dual-illuminant ColorMatrix interpolation (DNG Spec Chapter 6).
bool solveInputProfileTemperatureTint(
    const CameraInputProfile& profile,
    const std::array<double, 3>& cameraNeutral,
    double& outTemperature,
    double& outTint);

// Case-insensitive ASCII camera model match between RAW camera identity and profile UniqueCameraModel.
bool cameraProfileMatchesModel(std::string_view rawCameraModel, std::string_view profileUniqueCameraModel) noexcept;

} // namespace sony2fuji
