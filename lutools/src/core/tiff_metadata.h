#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace sony2fuji {

struct TiffExifRational {
    uint32_t num = 0;
    uint32_t den = 1;
    bool valid() const noexcept { return den != 0; }
    double toDouble() const noexcept { return den != 0 ? double(num) / double(den) : 0.0; }
};

struct TiffExifSRational {
    int32_t num = 0;
    int32_t den = 1;
    bool valid() const noexcept { return den != 0; }
    double toDouble() const noexcept { return den != 0 ? double(num) / double(den) : 0.0; }
};

struct TiffGpsMetadata {
    bool present = false;
    std::array<uint8_t, 4> versionId{};
    bool hasVersionId = false;
    std::string latitudeRef;
    std::array<TiffExifRational, 3> latitude{};
    bool hasLatitude = false;
    std::string longitudeRef;
    std::array<TiffExifRational, 3> longitude{};
    bool hasLongitude = false;
    uint8_t altitudeRef = 0;
    bool hasAltitudeRef = false;
    TiffExifRational altitude{};
    bool hasAltitude = false;
    std::string dateStamp;
    std::array<TiffExifRational, 3> timeStamp{};
    bool hasTimeStamp = false;
    std::string satellites;
    std::string status;
    std::string measureMode;
    TiffExifRational dop{};
    bool hasDop = false;
    std::string speedRef;
    TiffExifRational speed{};
    bool hasSpeed = false;
    std::string trackRef;
    TiffExifRational track{};
    bool hasTrack = false;
    std::string imgDirectionRef;
    TiffExifRational imgDirection{};
    bool hasImgDirection = false;
    std::string mapDatum;
    std::string processingMethod;
    std::string areaInformation;
    uint16_t differential = 0;
    bool hasDifferential = false;
    TiffExifRational hPositioningError{};
    bool hasHPositioningError = false;
};

struct TiffCaptureMetadata {
    // IFD0 attribution tags (sensor/tile/strip/thumbnail tags are never copied).
    std::string make;
    std::string model;
    std::string artist;
    std::string copyright;
    std::string imageDescription;
    std::string dateTime;
    uint16_t orientation = 0;
    bool hasOrientation = false;

    // ExifIFD capture tags.
    TiffExifRational exposureTime{};
    bool hasExposureTime = false;
    TiffExifRational fNumber{};
    bool hasFNumber = false;
    uint16_t exposureProgram = 0;
    bool hasExposureProgram = false;
    uint16_t isoSpeed = 0;
    bool hasIsoSpeed = false;
    uint16_t sensitivityType = 0;
    bool hasSensitivityType = false;
    uint32_t standardOutputSensitivity = 0;
    bool hasStandardOutputSensitivity = false;
    uint32_t recommendedExposureIndex = 0;
    bool hasRecommendedExposureIndex = false;
    uint32_t isoSpeedExif = 0;
    bool hasIsoSpeedExif = false;
    std::string dateTimeOriginal;
    std::string dateTimeDigitized;
    std::string offsetTime;
    std::string offsetTimeOriginal;
    std::string offsetTimeDigitized;
    TiffExifSRational shutterSpeedValue{};
    bool hasShutterSpeedValue = false;
    TiffExifRational apertureValue{};
    bool hasApertureValue = false;
    TiffExifSRational brightnessValue{};
    bool hasBrightnessValue = false;
    TiffExifSRational exposureBiasValue{};
    bool hasExposureBiasValue = false;
    TiffExifRational maxApertureValue{};
    bool hasMaxApertureValue = false;
    TiffExifRational subjectDistance{};
    bool hasSubjectDistance = false;
    uint16_t meteringMode = 0;
    bool hasMeteringMode = false;
    uint16_t lightSource = 0;
    bool hasLightSource = false;
    uint16_t flash = 0;
    bool hasFlash = false;
    TiffExifRational focalLength{};
    bool hasFocalLength = false;
    uint16_t focalLengthIn35mm = 0;
    bool hasFocalLengthIn35mm = false;
    std::string subSecTime;
    std::string subSecTimeOriginal;
    std::string subSecTimeDigitized;
    uint16_t exposureMode = 0;
    bool hasExposureMode = false;
    uint16_t whiteBalance = 0;
    bool hasWhiteBalance = false;
    TiffExifRational digitalZoomRatio{};
    bool hasDigitalZoomRatio = false;
    uint16_t sceneCaptureType = 0;
    bool hasSceneCaptureType = false;
    uint16_t gainControl = 0;
    bool hasGainControl = false;
    uint16_t contrast = 0;
    bool hasContrast = false;
    uint16_t saturation = 0;
    bool hasSaturation = false;
    uint16_t sharpness = 0;
    bool hasSharpness = false;
    uint16_t subjectDistanceRange = 0;
    bool hasSubjectDistanceRange = false;
    std::string userComment;
    std::string imageUniqueId;
    std::string cameraOwnerName;
    std::string bodySerialNumber;
    std::string lensMake;
    std::string lensModel;
    std::string lensSerialNumber;
    std::array<TiffExifRational, 4> lensSpecification{};
    bool hasLensSpecification = false;

    TiffGpsMetadata gps;

    // Sanitized UTF-8 XMP packet (bounded <= 4 MiB, normalized Orientation=1).
    std::vector<uint8_t> xmpPacket;

    bool hasExifCaptureFields() const noexcept {
        return hasExposureTime || hasFNumber || hasExposureProgram || hasIsoSpeed ||
               hasSensitivityType || hasStandardOutputSensitivity ||
               hasRecommendedExposureIndex || hasIsoSpeedExif ||
               !dateTimeOriginal.empty() || !dateTimeDigitized.empty() ||
               !offsetTime.empty() || !offsetTimeOriginal.empty() || !offsetTimeDigitized.empty() ||
               hasShutterSpeedValue || hasApertureValue || hasBrightnessValue ||
               hasExposureBiasValue || hasMaxApertureValue || hasSubjectDistance ||
               hasMeteringMode || hasLightSource || hasFlash || hasFocalLength ||
               hasFocalLengthIn35mm || !subSecTime.empty() ||
               !subSecTimeOriginal.empty() || !subSecTimeDigitized.empty() ||
               hasExposureMode || hasWhiteBalance || hasDigitalZoomRatio ||
               hasSceneCaptureType || hasGainControl || hasContrast ||
               hasSaturation || hasSharpness || hasSubjectDistanceRange ||
               !userComment.empty() || !imageUniqueId.empty() ||
               !cameraOwnerName.empty() || !bodySerialNumber.empty() ||
               !lensMake.empty() || !lensModel.empty() || !lensSerialNumber.empty() ||
               hasLensSpecification;
    }
};

// Bounded pure-C++ EXIF/GPS/XMP extractor for RAW, DNG, TIFF, JPEG, PNG, WebP, RAF, CR3, and HEIF sources.
// Uses seekable I/O without buffering full RAW files into memory.
// Returns an empty/default TiffCaptureMetadata if sourcePath is empty, unreadable, or lacks metadata.
TiffCaptureMetadata extractTiffCaptureMetadata(
    const std::filesystem::path& sourcePath,
    bool includeXmp = true);

// Parses a TIFF EXIF block (beginning with II*\0 or MM\0*) into TiffCaptureMetadata.
void parseTiffExifBlock(const uint8_t* data, size_t size, TiffCaptureMetadata& out);

// Sanitizes raw XMP XML bytes (rejects oversized/NUL payloads, rewrites tiff:Orientation to 1,
// and strips GPS/serial/owner tags unless explicitly enabled).
std::vector<uint8_t> sanitizeXmpPacket(
    const uint8_t* data,
    size_t size,
    bool includeLocation = false,
    bool includeSerialNumbers = false);

} // namespace sony2fuji
