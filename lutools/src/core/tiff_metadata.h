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
};

struct TiffCaptureMetadata {
    // IFD0 attribution tags (sensor/tile/strip/orientation/thumbnail tags are never copied).
    std::string make;
    std::string model;
    std::string artist;
    std::string copyright;
    std::string imageDescription;
    std::string dateTime;

    // ExifIFD capture tags.
    TiffExifRational exposureTime{};
    bool hasExposureTime = false;
    TiffExifRational fNumber{};
    bool hasFNumber = false;
    uint16_t exposureProgram = 0;
    bool hasExposureProgram = false;
    uint16_t isoSpeed = 0;
    bool hasIsoSpeed = false;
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
    std::string subSecTimeOriginal;
    std::string subSecTimeDigitized;
    uint16_t exposureMode = 0;
    bool hasExposureMode = false;
    uint16_t whiteBalance = 0;
    bool hasWhiteBalance = false;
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
               !dateTimeOriginal.empty() || !dateTimeDigitized.empty() ||
               !offsetTime.empty() || !offsetTimeOriginal.empty() || !offsetTimeDigitized.empty() ||
               hasShutterSpeedValue || hasApertureValue || hasBrightnessValue ||
               hasExposureBiasValue || hasMaxApertureValue || hasMeteringMode ||
               hasLightSource || hasFlash || hasFocalLength || hasFocalLengthIn35mm ||
               !subSecTimeOriginal.empty() || !subSecTimeDigitized.empty() ||
               hasExposureMode || hasWhiteBalance || !cameraOwnerName.empty() || !bodySerialNumber.empty() ||
               !lensMake.empty() || !lensModel.empty() || !lensSerialNumber.empty() ||
               hasLensSpecification;
    }
};

// Bounded pure-C++ EXIF/GPS/XMP extractor for RAW, DNG, TIFF, JPEG, PNG, and HEIF sources.
// Returns an empty/default TiffCaptureMetadata if sourcePath is empty, unreadable, or lacks metadata.
TiffCaptureMetadata extractTiffCaptureMetadata(const std::filesystem::path& sourcePath);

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
