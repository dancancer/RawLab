#pragma once

#include "base/hdr_types.h"
#include "codecs/hdr/hdr_row_source.h"
#include "sony2fuji/common.h"
#include "sony2fuji/lens_correction.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace sony2fuji {
class HDRLook;
struct RAWBayerOverride;
struct RAWBayerSource;
}

namespace sony2fuji::hdr {

struct CameraRawProbeResult {
    int width = 0;
    int height = 0;
    bool supportsNoiseReduction = false;
    bool supportsCaptureSharpening = false;
    bool supportsDualDemosaic = false;
};

struct CameraRawDevelopmentSpec {
    bool hasDevelopment = false;
    bool preview = false;
    uint32_t longEdge = 0;
    ProcessingVersion processingVersion = ProcessingVersion::Legacy;
    bool legacySonyCrop = true;
    bool rawDetail = true;
    CaptureSharpeningConfig captureSharpening{};
    uint32_t whiteBalance = 0;
    uint32_t exposureReference = 0;
    float temperature = 0.0f;
    float tint = 0.0f;
    uint32_t fbddLevel = 0;
    uint32_t lensFlags = 0;
    const char* lensProfileId = nullptr;
    std::function<std::shared_ptr<const LensCorrectionDatabase>()> getLensDatabase;
    bool hasCameraProfile = false;
    const char* cameraProfilePath = nullptr;
    const char* cameraProfileSha256 = nullptr;
    bool useAi = false;
    std::function<std::string(const char*)> aiKeyForFile;
    std::function<RAWBayerOverride(const std::string&, const RAWBayerSource&)> loadAiOverride;
};

struct CameraRawDecodedPair {
    HDRImagePair pixels;
    uint32_t sourceHeadroomKind = kHdrHeadroomUnknown;
    bool usedCameraProfile = false;
    RAWCaptureSharpeningReport captureSharpeningReport{};
};

struct ExportSourceMetadata {
    std::array<uint8_t, 32> sourceSha256{};
    std::string sourcePath;
    std::string lookPath;
    std::string cameraProfilePath;
};

struct StreamSourceSpec {
    uint32_t nativeWidth = 0;
    uint32_t nativeHeight = 0;
    uint32_t orientationApplied = 0;
    uint32_t sourceIntent = 0;
    uint64_t decodeRevision = 0;
    const char* decoderIdentifier = nullptr;
    std::array<uint8_t, 32> sourceSha256{};
    HDRRowSource rows;
};

std::shared_ptr<const HDRLook> loadLookResource(const char* file, std::string_view expected = {});

}
