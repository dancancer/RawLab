#include "codecs/raster/tiff_metadata.h"

#if !defined(RAWLAB_TIFF_METADATA_NO_LIBRAW)
#include "codecs/raw/file_path.h"
#include <libraw/libraw.h>
#endif
#include "codecs/raster/tiff_ifd.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sony2fuji {
namespace {

constexpr size_t kMaxMetaBoxBytes = 4ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxExifBlobBytes = 2ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxXmpBytes = 4ULL * 1024ULL * 1024ULL;
constexpr size_t kMaxStringTagBytes = 1024ULL;
constexpr uint16_t kMaxIfdEntries = 512u;
constexpr uint32_t kMaxBoxesScanned = 4096u;

static constexpr uint8_t kCr3CanonUuid[16] = {
    0x85, 0xC0, 0xB6, 0x87, 0x82, 0x0F, 0x11, 0xE0,
    0x81, 0x11, 0xF4, 0xCE, 0x46, 0x2B, 0x6A, 0x48,
};

uint16_t readBE16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((uint16_t(p[0]) << 8) | uint16_t(p[1]));
}

uint32_t readBE32(const uint8_t* p) noexcept {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint64_t readBE64(const uint8_t* p) noexcept {
    return (uint64_t(readBE32(p)) << 32) | uint64_t(readBE32(p + 4));
}

uint16_t readEndian16(const uint8_t* p, bool little) noexcept {
    return little ? static_cast<uint16_t>(uint16_t(p[0]) | (uint16_t(p[1]) << 8))
                  : readBE16(p);
}

uint32_t readEndian32(const uint8_t* p, bool little) noexcept {
    return little ? (uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
                     (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24))
                  : readBE32(p);
}

bool readEntryBytes(
    const tiff::Reader& reader,
    const tiff::Entry& entry,
    size_t maxBytes,
    std::vector<uint8_t>& outBytes
) {
    if (tiff::elementWidth(entry.type) == 0) return false;
    tiff::Payload payload;
    if (!reader.payload(entry, payload) || payload.size == 0 || payload.size > maxBytes) {
        return false;
    }
    outBytes.resize(payload.size);
    return reader.read(payload.offset, outBytes.data(), payload.size);
}

std::string decodeAsciiTag(uint16_t type, const std::vector<uint8_t>& bytes) {
    if (type != 2 /* TIFF_ASCII */ || bytes.empty()) return {};
    size_t len = std::min(bytes.size(), kMaxStringTagBytes);
    while (len > 0 && bytes[len - 1] == '\0') {
        --len;
    }
    const auto* nul = static_cast<const uint8_t*>(std::memchr(bytes.data(), '\0', len));
    if (nul) len = static_cast<size_t>(nul - bytes.data());
    std::string out(reinterpret_cast<const char*>(bytes.data()), len);
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
        out.pop_back();
    }
    return out;
}

void appendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string decodeExifEncodedTextTag(uint16_t type, const std::vector<uint8_t>& bytes, bool little) {
    if (bytes.empty()) return {};
    if (type == 2 /* TIFF_ASCII */) {
        return decodeAsciiTag(type, bytes);
    }
    if (type != 7 /* TIFF_UNDEFINED */) return {};

    static constexpr uint8_t kAsciiPrefix[8] = {'A', 'S', 'C', 'I', 'I', 0, 0, 0};
    static constexpr uint8_t kUnicodePrefix[8] = {'U', 'N', 'I', 'C', 'O', 'D', 'E', 0};
    static constexpr uint8_t kZeroPrefix[8] = {0, 0, 0, 0, 0, 0, 0, 0};

    if (bytes.size() >= 8 && std::memcmp(bytes.data(), kUnicodePrefix, 8) == 0) {
        size_t pos = 8;
        bool utf16Little = little;
        if (pos + 2 <= bytes.size()) {
            if (bytes[pos] == 0xFF && bytes[pos + 1] == 0xFE) {
                utf16Little = true;
                pos += 2;
            } else if (bytes[pos] == 0xFE && bytes[pos + 1] == 0xFF) {
                utf16Little = false;
                pos += 2;
            }
        }
        std::string out;
        while (pos + 2 <= bytes.size() && out.size() < kMaxStringTagBytes) {
            const uint16_t cu = readEndian16(bytes.data() + pos, utf16Little);
            pos += 2;
            if (cu == 0) break;
            uint32_t cp = cu;
            if (cu >= 0xD800u && cu <= 0xDBFFu && pos + 2 <= bytes.size()) {
                const uint16_t lo = readEndian16(bytes.data() + pos, utf16Little);
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((uint32_t(cu) - 0xD800u) << 10) | (uint32_t(lo) - 0xDC00u));
                    pos += 2;
                }
            }
            appendUtf8CodePoint(out, cp);
        }
        while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
            out.pop_back();
        }
        return out;
    }

    size_t start = 0;
    if (bytes.size() >= 8 &&
        (std::memcmp(bytes.data(), kAsciiPrefix, 8) == 0 ||
         std::memcmp(bytes.data(), kZeroPrefix, 8) == 0)) {
        start = 8;
    }
    if (start >= bytes.size()) return {};
    size_t len = std::min(bytes.size() - start, kMaxStringTagBytes);
    const uint8_t* ptr = bytes.data() + start;
    while (len > 0 && ptr[len - 1] == '\0') {
        --len;
    }
    const auto* nul = static_cast<const uint8_t*>(std::memchr(ptr, '\0', len));
    if (nul) len = static_cast<size_t>(nul - ptr);
    std::string out(reinterpret_cast<const char*>(ptr), len);
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
        out.pop_back();
    }
    return out;
}

bool decodeShortTag(const tiff::Entry& entry, const std::vector<uint8_t>& bytes, bool little, uint16_t& out) {
    if (entry.type != 3 /* TIFF_SHORT */ || entry.count == 0 || bytes.size() < 2) return false;
    out = readEndian16(bytes.data(), little);
    return true;
}

bool decodeUnsignedIntTag(const tiff::Entry& entry, const std::vector<uint8_t>& bytes, bool little, uint32_t& out) {
    if (entry.count == 0) return false;
    if (entry.type == 4 /* TIFF_LONG */ && bytes.size() >= 4) {
        out = readEndian32(bytes.data(), little);
        return true;
    }
    if (entry.type == 3 /* TIFF_SHORT */ && bytes.size() >= 2) {
        out = readEndian16(bytes.data(), little);
        return true;
    }
    return false;
}

bool decodeRationalAt(uint16_t type, const std::vector<uint8_t>& bytes, bool little, size_t index, TiffExifRational& out) {
    if (type != 5 /* TIFF_RATIONAL */) return false;
    const size_t offset = index * 8u;
    if (offset + 8u > bytes.size()) return false;
    out.num = readEndian32(bytes.data() + offset, little);
    out.den = readEndian32(bytes.data() + offset + 4u, little);
    return out.den != 0;
}

bool decodeGpsCoordRationalAt(uint16_t type, const std::vector<uint8_t>& bytes, bool little, size_t index, TiffExifRational& out) {
    if (type == 5 /* TIFF_RATIONAL */) {
        return decodeRationalAt(type, bytes, little, index, out);
    }
    if (type == 10 /* TIFF_SRATIONAL */) {
        const size_t offset = index * 8u;
        if (offset + 8u > bytes.size()) return false;
        const int32_t num = static_cast<int32_t>(readEndian32(bytes.data() + offset, little));
        const int32_t den = static_cast<int32_t>(readEndian32(bytes.data() + offset + 4u, little));
        if (den <= 0 || num < 0) return false;
        out.num = static_cast<uint32_t>(num);
        out.den = static_cast<uint32_t>(den);
        return true;
    }
    return false;
}

bool decodeSRationalAt(uint16_t type, const std::vector<uint8_t>& bytes, bool little, size_t index, TiffExifSRational& out) {
    if (type != 10 /* TIFF_SRATIONAL */) return false;
    const size_t offset = index * 8u;
    if (offset + 8u > bytes.size()) return false;
    out.num = static_cast<int32_t>(readEndian32(bytes.data() + offset, little));
    out.den = static_cast<int32_t>(readEndian32(bytes.data() + offset + 4u, little));
    return out.den != 0;
}

bool decodePointerOffset(const tiff::Entry& entry, uint64_t& outOffset) {
    const uint64_t count = entry.count64 ? entry.count64 : uint64_t(entry.count);
    if (count != 1) return false;
    if (entry.type != 4 /* LONG */ && entry.type != 13 /* IFD */ &&
        entry.type != 16 /* LONG8 */ && entry.type != 18 /* IFD8 */) {
        return false;
    }
    outOffset = entry.value64 ? entry.value64 : uint64_t(entry.value);
    return outOffset != 0;
}

void assignIfEmpty(std::string& dst, std::string value) {
    if (dst.empty() && !value.empty()) dst = std::move(value);
}

bool isWantedExifTag(uint16_t tag) noexcept {
    switch (tag) {
        case 0x829A: case 0x829D: case 0x8822: case 0x8827:
        case 0x8830: case 0x8831: case 0x8832: case 0x8833:
        case 0x9003: case 0x9004: case 0x9010: case 0x9011: case 0x9012:
        case 0x9201: case 0x9202: case 0x9203: case 0x9204: case 0x9205:
        case 0x9206: case 0x9207: case 0x9208: case 0x9209: case 0x920A:
        case 0x9286: case 0x9290: case 0x9291: case 0x9292:
        case 0xA402: case 0xA403: case 0xA404: case 0xA405: case 0xA406:
        case 0xA407: case 0xA408: case 0xA409: case 0xA40A: case 0xA40C:
        case 0xA420: case 0xA430: case 0xA431: case 0xA432: case 0xA433:
        case 0xA434: case 0xA435:
            return true;
        default:
            return false;
    }
}

void parseExifDirectory(const tiff::Reader& reader, const tiff::Directory& dir, TiffCaptureMetadata& out) {
    if (dir.count > kMaxIfdEntries) return;
    const bool little = reader.littleEndian();
    reader.entries(dir, [&](const tiff::Entry& entry) -> bool {
        if (!isWantedExifTag(entry.tag)) return true;
        std::vector<uint8_t> bytes;
        if (!readEntryBytes(reader, entry, 65536u, bytes)) return true;

        switch (entry.tag) {
            case 0x829A:
                if (!out.hasExposureTime && decodeRationalAt(entry.type, bytes, little, 0, out.exposureTime)) {
                    out.hasExposureTime = true;
                }
                break;
            case 0x829D:
                if (!out.hasFNumber && decodeRationalAt(entry.type, bytes, little, 0, out.fNumber)) {
                    out.hasFNumber = true;
                }
                break;
            case 0x8822:
                if (!out.hasExposureProgram && decodeShortTag(entry, bytes, little, out.exposureProgram)) {
                    out.hasExposureProgram = true;
                }
                break;
            case 0x8827: {
                uint32_t isoVal = 0;
                if (!out.hasIsoSpeed && decodeUnsignedIntTag(entry, bytes, little, isoVal) && isoVal <= 65535u) {
                    out.isoSpeed = static_cast<uint16_t>(isoVal);
                    out.hasIsoSpeed = true;
                }
                break;
            }
            case 0x8830:
                if (!out.hasSensitivityType && decodeShortTag(entry, bytes, little, out.sensitivityType)) {
                    out.hasSensitivityType = true;
                }
                break;
            case 0x8831:
                if (!out.hasStandardOutputSensitivity &&
                    decodeUnsignedIntTag(entry, bytes, little, out.standardOutputSensitivity)) {
                    out.hasStandardOutputSensitivity = true;
                }
                break;
            case 0x8832:
                if (!out.hasRecommendedExposureIndex &&
                    decodeUnsignedIntTag(entry, bytes, little, out.recommendedExposureIndex)) {
                    out.hasRecommendedExposureIndex = true;
                }
                break;
            case 0x8833:
                if (!out.hasIsoSpeedExif && decodeUnsignedIntTag(entry, bytes, little, out.isoSpeedExif)) {
                    out.hasIsoSpeedExif = true;
                }
                break;
            case 0x9003:
                assignIfEmpty(out.dateTimeOriginal, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9004:
                assignIfEmpty(out.dateTimeDigitized, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9010:
                assignIfEmpty(out.offsetTime, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9011:
                assignIfEmpty(out.offsetTimeOriginal, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9012:
                assignIfEmpty(out.offsetTimeDigitized, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9201:
                if (!out.hasShutterSpeedValue && decodeSRationalAt(entry.type, bytes, little, 0, out.shutterSpeedValue)) {
                    out.hasShutterSpeedValue = true;
                }
                break;
            case 0x9202:
                if (!out.hasApertureValue && decodeRationalAt(entry.type, bytes, little, 0, out.apertureValue)) {
                    out.hasApertureValue = true;
                }
                break;
            case 0x9203:
                if (!out.hasBrightnessValue && decodeSRationalAt(entry.type, bytes, little, 0, out.brightnessValue)) {
                    out.hasBrightnessValue = true;
                }
                break;
            case 0x9204:
                if (!out.hasExposureBiasValue && decodeSRationalAt(entry.type, bytes, little, 0, out.exposureBiasValue)) {
                    out.hasExposureBiasValue = true;
                }
                break;
            case 0x9205:
                if (!out.hasMaxApertureValue && decodeRationalAt(entry.type, bytes, little, 0, out.maxApertureValue)) {
                    out.hasMaxApertureValue = true;
                }
                break;
            case 0x9206:
                if (!out.hasSubjectDistance && decodeRationalAt(entry.type, bytes, little, 0, out.subjectDistance)) {
                    out.hasSubjectDistance = true;
                }
                break;
            case 0x9207:
                if (!out.hasMeteringMode && decodeShortTag(entry, bytes, little, out.meteringMode)) {
                    out.hasMeteringMode = true;
                }
                break;
            case 0x9208:
                if (!out.hasLightSource && decodeShortTag(entry, bytes, little, out.lightSource)) {
                    out.hasLightSource = true;
                }
                break;
            case 0x9209:
                if (!out.hasFlash && decodeShortTag(entry, bytes, little, out.flash)) {
                    out.hasFlash = true;
                }
                break;
            case 0x920A:
                if (!out.hasFocalLength && decodeRationalAt(entry.type, bytes, little, 0, out.focalLength)) {
                    out.hasFocalLength = true;
                }
                break;
            case 0x9286:
                assignIfEmpty(out.userComment, decodeExifEncodedTextTag(entry.type, bytes, little));
                break;
            case 0x9290:
                assignIfEmpty(out.subSecTime, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9291:
                assignIfEmpty(out.subSecTimeOriginal, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x9292:
                assignIfEmpty(out.subSecTimeDigitized, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA402:
                if (!out.hasExposureMode && decodeShortTag(entry, bytes, little, out.exposureMode)) {
                    out.hasExposureMode = true;
                }
                break;
            case 0xA403:
                if (!out.hasWhiteBalance && decodeShortTag(entry, bytes, little, out.whiteBalance)) {
                    out.hasWhiteBalance = true;
                }
                break;
            case 0xA404:
                if (!out.hasDigitalZoomRatio && decodeRationalAt(entry.type, bytes, little, 0, out.digitalZoomRatio)) {
                    out.hasDigitalZoomRatio = true;
                }
                break;
            case 0xA405:
                if (!out.hasFocalLengthIn35mm && decodeShortTag(entry, bytes, little, out.focalLengthIn35mm)) {
                    out.hasFocalLengthIn35mm = true;
                }
                break;
            case 0xA406:
                if (!out.hasSceneCaptureType && decodeShortTag(entry, bytes, little, out.sceneCaptureType)) {
                    out.hasSceneCaptureType = true;
                }
                break;
            case 0xA407:
                if (!out.hasGainControl && decodeShortTag(entry, bytes, little, out.gainControl)) {
                    out.hasGainControl = true;
                }
                break;
            case 0xA408:
                if (!out.hasContrast && decodeShortTag(entry, bytes, little, out.contrast)) {
                    out.hasContrast = true;
                }
                break;
            case 0xA409:
                if (!out.hasSaturation && decodeShortTag(entry, bytes, little, out.saturation)) {
                    out.hasSaturation = true;
                }
                break;
            case 0xA40A:
                if (!out.hasSharpness && decodeShortTag(entry, bytes, little, out.sharpness)) {
                    out.hasSharpness = true;
                }
                break;
            case 0xA40C:
                if (!out.hasSubjectDistanceRange && decodeShortTag(entry, bytes, little, out.subjectDistanceRange)) {
                    out.hasSubjectDistanceRange = true;
                }
                break;
            case 0xA420:
                assignIfEmpty(out.imageUniqueId, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA430:
                assignIfEmpty(out.cameraOwnerName, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA431:
                assignIfEmpty(out.bodySerialNumber, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA432:
                if (!out.hasLensSpecification &&
                    decodeRationalAt(entry.type, bytes, little, 0, out.lensSpecification[0]) &&
                    decodeRationalAt(entry.type, bytes, little, 1, out.lensSpecification[1]) &&
                    decodeRationalAt(entry.type, bytes, little, 2, out.lensSpecification[2]) &&
                    decodeRationalAt(entry.type, bytes, little, 3, out.lensSpecification[3])) {
                    out.hasLensSpecification = true;
                }
                break;
            case 0xA433:
                assignIfEmpty(out.lensMake, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA434:
                assignIfEmpty(out.lensModel, decodeAsciiTag(entry.type, bytes));
                break;
            case 0xA435:
                assignIfEmpty(out.lensSerialNumber, decodeAsciiTag(entry.type, bytes));
                break;
            default:
                break;
        }
        return true;
    });
}

bool isWantedGpsTag(uint16_t tag) noexcept {
    switch (tag) {
        case 0x0000: case 0x0001: case 0x0002: case 0x0003: case 0x0004:
        case 0x0005: case 0x0006: case 0x0007: case 0x0008: case 0x0009:
        case 0x000A: case 0x000B: case 0x000C: case 0x000D: case 0x000E:
        case 0x000F: case 0x0010: case 0x0011: case 0x0012:
        case 0x001B: case 0x001C: case 0x001D: case 0x001E: case 0x001F:
            return true;
        default:
            return false;
    }
}

void parseGpsDirectory(const tiff::Reader& reader, const tiff::Directory& dir, TiffGpsMetadata& gps) {
    if (dir.count > kMaxIfdEntries) return;
    const bool little = reader.littleEndian();
    reader.entries(dir, [&](const tiff::Entry& entry) -> bool {
        if (!isWantedGpsTag(entry.tag)) return true;
        std::vector<uint8_t> bytes;
        if (!readEntryBytes(reader, entry, 4096u, bytes)) return true;

        switch (entry.tag) {
            case 0x0000:
                if (!gps.hasVersionId && entry.type == 1 /* BYTE */ && bytes.size() >= 4) {
                    gps.versionId = {bytes[0], bytes[1], bytes[2], bytes[3]};
                    gps.hasVersionId = true;
                }
                break;
            case 0x0001:
                assignIfEmpty(gps.latitudeRef, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x0002:
                if (!gps.hasLatitude &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 0, gps.latitude[0]) &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 1, gps.latitude[1]) &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 2, gps.latitude[2])) {
                    gps.hasLatitude = true;
                    gps.present = true;
                }
                break;
            case 0x0003:
                assignIfEmpty(gps.longitudeRef, decodeAsciiTag(entry.type, bytes));
                break;
            case 0x0004:
                if (!gps.hasLongitude &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 0, gps.longitude[0]) &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 1, gps.longitude[1]) &&
                    decodeGpsCoordRationalAt(entry.type, bytes, little, 2, gps.longitude[2])) {
                    gps.hasLongitude = true;
                    gps.present = true;
                }
                break;
            case 0x0005:
                if (!gps.hasAltitudeRef && entry.type == 1 /* BYTE */ && !bytes.empty()) {
                    gps.altitudeRef = bytes[0];
                    gps.hasAltitudeRef = true;
                    gps.present = true;
                }
                break;
            case 0x0006:
                if (!gps.hasAltitude && decodeRationalAt(entry.type, bytes, little, 0, gps.altitude)) {
                    gps.hasAltitude = true;
                    gps.present = true;
                }
                break;
            case 0x0007:
                if (!gps.hasTimeStamp &&
                    decodeRationalAt(entry.type, bytes, little, 0, gps.timeStamp[0]) &&
                    decodeRationalAt(entry.type, bytes, little, 1, gps.timeStamp[1]) &&
                    decodeRationalAt(entry.type, bytes, little, 2, gps.timeStamp[2])) {
                    gps.hasTimeStamp = true;
                    gps.present = true;
                }
                break;
            case 0x0008:
                assignIfEmpty(gps.satellites, decodeAsciiTag(entry.type, bytes));
                if (!gps.satellites.empty()) gps.present = true;
                break;
            case 0x0009:
                assignIfEmpty(gps.status, decodeAsciiTag(entry.type, bytes));
                if (!gps.status.empty()) gps.present = true;
                break;
            case 0x000A:
                assignIfEmpty(gps.measureMode, decodeAsciiTag(entry.type, bytes));
                if (!gps.measureMode.empty()) gps.present = true;
                break;
            case 0x000B:
                if (!gps.hasDop && decodeRationalAt(entry.type, bytes, little, 0, gps.dop)) {
                    gps.hasDop = true;
                    gps.present = true;
                }
                break;
            case 0x000C:
                assignIfEmpty(gps.speedRef, decodeAsciiTag(entry.type, bytes));
                if (!gps.speedRef.empty()) gps.present = true;
                break;
            case 0x000D:
                if (!gps.hasSpeed && decodeRationalAt(entry.type, bytes, little, 0, gps.speed)) {
                    gps.hasSpeed = true;
                    gps.present = true;
                }
                break;
            case 0x000E:
                assignIfEmpty(gps.trackRef, decodeAsciiTag(entry.type, bytes));
                if (!gps.trackRef.empty()) gps.present = true;
                break;
            case 0x000F:
                if (!gps.hasTrack && decodeRationalAt(entry.type, bytes, little, 0, gps.track)) {
                    gps.hasTrack = true;
                    gps.present = true;
                }
                break;
            case 0x0010:
                assignIfEmpty(gps.imgDirectionRef, decodeAsciiTag(entry.type, bytes));
                if (!gps.imgDirectionRef.empty()) gps.present = true;
                break;
            case 0x0011:
                if (!gps.hasImgDirection && decodeRationalAt(entry.type, bytes, little, 0, gps.imgDirection)) {
                    gps.hasImgDirection = true;
                    gps.present = true;
                }
                break;
            case 0x0012:
                assignIfEmpty(gps.mapDatum, decodeAsciiTag(entry.type, bytes));
                if (!gps.mapDatum.empty()) gps.present = true;
                break;
            case 0x001B:
                assignIfEmpty(gps.processingMethod, decodeExifEncodedTextTag(entry.type, bytes, little));
                if (!gps.processingMethod.empty()) gps.present = true;
                break;
            case 0x001C:
                assignIfEmpty(gps.areaInformation, decodeExifEncodedTextTag(entry.type, bytes, little));
                if (!gps.areaInformation.empty()) gps.present = true;
                break;
            case 0x001D:
                assignIfEmpty(gps.dateStamp, decodeAsciiTag(entry.type, bytes));
                if (!gps.dateStamp.empty()) gps.present = true;
                break;
            case 0x001E:
                if (!gps.hasDifferential && decodeShortTag(entry, bytes, little, gps.differential)) {
                    gps.hasDifferential = true;
                    gps.present = true;
                }
                break;
            case 0x001F:
                if (!gps.hasHPositioningError && decodeRationalAt(entry.type, bytes, little, 0, gps.hPositioningError)) {
                    gps.hasHPositioningError = true;
                    gps.present = true;
                }
                break;
            default:
                break;
        }
        return true;
    });
}

bool isWantedIfd0Tag(uint16_t tag) noexcept {
    switch (tag) {
        case 0x010E: case 0x010F: case 0x0110: case 0x0112:
        case 0x0132: case 0x013B: case 0x8298:
            return true;
        default:
            return false;
    }
}

void parseTiffContainer(tiff::Reader& reader, TiffCaptureMetadata& out, bool allowExtendedMagic, bool includeXmp = true) {
    uint64_t firstOffset = 0;
    if (!reader.header(firstOffset, true, 42)) {
        if (!allowExtendedMagic) return;
        // Panasonic RW2 (magic 0x55) / Olympus ORF (magic 0x4F52 / 0x5352)
        if (!reader.header(firstOffset, false, 0x55u) &&
            !reader.header(firstOffset, false, 0x4F52u) &&
            !reader.header(firstOffset, false, 0x5352u)) {
            return;
        }
    }

    tiff::Traversal traversal;
    tiff::Directory ifd0;
    if (!traversal.open(reader, firstOffset, 0, ifd0) || ifd0.count > kMaxIfdEntries) {
        return;
    }

    uint64_t exifOffset = 0;
    uint64_t gpsOffset = 0;
    const bool little = reader.littleEndian();

    reader.entries(ifd0, [&](const tiff::Entry& entry) -> bool {
        if (entry.tag == 0x8769) {
            decodePointerOffset(entry, exifOffset);
            return true;
        }
        if (entry.tag == 0x8825) {
            decodePointerOffset(entry, gpsOffset);
            return true;
        }
        if (entry.tag == 0x02BC) {
            if (!includeXmp || !out.xmpPacket.empty()) return true;
            std::vector<uint8_t> bytes;
            if (readEntryBytes(reader, entry, kMaxXmpBytes, bytes)) {
                out.xmpPacket = sanitizeXmpPacket(bytes.data(), bytes.size(), true, true);
            }
            return true;
        }
        if (!isWantedIfd0Tag(entry.tag)) return true;

        std::vector<uint8_t> bytes;
        if (!readEntryBytes(reader, entry, 65536u, bytes)) return true;
        switch (entry.tag) {
            case 0x010E: assignIfEmpty(out.imageDescription, decodeAsciiTag(entry.type, bytes)); break;
            case 0x010F: assignIfEmpty(out.make, decodeAsciiTag(entry.type, bytes)); break;
            case 0x0110: assignIfEmpty(out.model, decodeAsciiTag(entry.type, bytes)); break;
            case 0x0112:
                if (!out.hasOrientation && decodeShortTag(entry, bytes, little, out.orientation)) {
                    out.hasOrientation = true;
                }
                break;
            case 0x0132: assignIfEmpty(out.dateTime, decodeAsciiTag(entry.type, bytes)); break;
            case 0x013B: assignIfEmpty(out.artist, decodeAsciiTag(entry.type, bytes)); break;
            case 0x8298: assignIfEmpty(out.copyright, decodeAsciiTag(entry.type, bytes)); break;
            default: break;
        }
        return true;
    });

    if (exifOffset != 0) {
        tiff::Directory exifDir;
        if (traversal.open(reader, exifOffset, 1, exifDir)) {
            parseExifDirectory(reader, exifDir, out);
        }
    }
    if (gpsOffset != 0) {
        tiff::Directory gpsDir;
        if (traversal.open(reader, gpsOffset, 1, gpsDir)) {
            parseGpsDirectory(reader, gpsDir, out.gps);
        }
    }
}

void parseDirectExifBlock(const uint8_t* data, size_t size, TiffCaptureMetadata& out) {
    if (!data || size < 8 || size > kMaxExifBlobBytes) return;
    tiff::Reader reader(data, size);
    uint64_t firstOffset = 0;
    if (!reader.header(firstOffset, true, 42)) return;
    tiff::Traversal traversal;
    tiff::Directory exifDir;
    if (traversal.open(reader, firstOffset, 0, exifDir)) {
        parseExifDirectory(reader, exifDir, out);
    }
}

void parseDirectGpsBlock(const uint8_t* data, size_t size, TiffGpsMetadata& gps) {
    if (!data || size < 8 || size > kMaxExifBlobBytes) return;
    tiff::Reader reader(data, size);
    uint64_t firstOffset = 0;
    if (!reader.header(firstOffset, true, 42)) return;
    tiff::Traversal traversal;
    tiff::Directory gpsDir;
    if (traversal.open(reader, firstOffset, 0, gpsDir)) {
        parseGpsDirectory(reader, gpsDir, gps);
    }
}

bool readAt(std::ifstream& in, uint64_t offset, uint8_t* dst, size_t length) {
    if (offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max()) ||
        length > static_cast<size_t>(std::numeric_limits<std::streamsize>::max())) {
        return false;
    }
    in.clear();
    in.seekg(static_cast<std::streamoff>(offset));
    return static_cast<bool>(in.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(length)));
}

void parseJpegMetadataRange(
    std::ifstream& in,
    uint64_t startOffset,
    uint64_t endOffset,
    TiffCaptureMetadata& out,
    bool includeXmp
) {
    if (endOffset < startOffset || endOffset - startOffset < 4) return;
    uint8_t soi[2]{};
    if (!readAt(in, startOffset, soi, 2) || soi[0] != 0xFF || soi[1] != 0xD8) return;

    static constexpr char kExifPrefix[] = "Exif\0\0";
    static constexpr char kXmpPrefix[] = "http://ns.adobe.com/xap/1.0/\0";

    uint64_t pos = startOffset + 2u;
    uint32_t markers = 0;
    while (pos < endOffset && markers++ < kMaxBoxesScanned) {
        uint8_t b = 0;
        if (!readAt(in, pos, &b, 1) || b != 0xFF) break;
        ++pos;
        uint32_t fills = 0;
        while (pos < endOffset && fills++ < 256u) {
            if (!in.read(reinterpret_cast<char*>(&b), 1)) return;
            ++pos;
            if (b != 0xFF) break;
        }
        if (b == 0xFF || b == 0x00 || b == 0xD9 || b == 0xDA) break;
        if (b == 0x01 || (b >= 0xD0 && b <= 0xD8)) continue;
        if (pos + 2u > endOffset) break;
        uint8_t lenBytes[2]{};
        if (!in.read(reinterpret_cast<char*>(lenBytes), 2)) break;
        const uint16_t segLen = readBE16(lenBytes);
        if (segLen < 2 || segLen > endOffset - pos) break;
        const size_t payloadLen = static_cast<size_t>(segLen - 2u);

        if (b == 0xE1 && payloadLen > 0) {
            std::vector<uint8_t> payload(payloadLen);
            if (!in.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(payloadLen))) break;
            if (payloadLen > sizeof(kExifPrefix) - 1u &&
                std::memcmp(payload.data(), kExifPrefix, sizeof(kExifPrefix) - 1u) == 0) {
                const size_t exifSize = std::min(payloadLen - 6u, kMaxExifBlobBytes);
                tiff::Reader reader(payload.data() + 6u, exifSize);
                parseTiffContainer(reader, out, false, includeXmp);
            } else if (includeXmp && payloadLen > sizeof(kXmpPrefix) - 1u &&
                       std::memcmp(payload.data(), kXmpPrefix, sizeof(kXmpPrefix) - 1u) == 0) {
                const size_t xmpOff = sizeof(kXmpPrefix) - 1u;
                if (out.xmpPacket.empty() && payloadLen - xmpOff <= kMaxXmpBytes) {
                    out.xmpPacket = sanitizeXmpPacket(payload.data() + xmpOff, payloadLen - xmpOff, true, true);
                }
            }
        }
        pos += segLen;
    }
}

void parseJpegMetadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    parseJpegMetadataRange(in, 0u, fileSize, out, includeXmp);
}

bool inflateBounded(const uint8_t* compressed, size_t compressedSize, std::vector<uint8_t>& out) {
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) return false;
    zs.next_in = const_cast<Bytef*>(compressed);
    zs.avail_in = static_cast<uInt>(std::min<size_t>(compressedSize, std::numeric_limits<uInt>::max()));

    std::vector<uint8_t> chunk(16384);
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_out = chunk.data();
        zs.avail_out = static_cast<uInt>(chunk.size());
        ret = inflate(&zs, Z_NO_FLUSH);
        const size_t produced = chunk.size() - zs.avail_out;
        if (out.size() + produced > kMaxXmpBytes) {
            inflateEnd(&zs);
            out.clear();
            return false;
        }
        out.insert(out.end(), chunk.begin(), chunk.begin() + produced);
    }
    inflateEnd(&zs);
    return ret == Z_STREAM_END;
}

void parsePngMetadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    static constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    uint8_t sig[8]{};
    if (fileSize < 20 || !readAt(in, 0u, sig, 8) || std::memcmp(sig, kPngSig, 8) != 0) return;

    uint64_t pos = 8u;
    uint32_t chunks = 0;
    while (pos + 12u <= fileSize && chunks++ < kMaxBoxesScanned) {
        uint8_t hdr[8]{};
        if (!readAt(in, pos, hdr, 8)) break;
        const uint32_t chunkLen = readBE32(hdr);
        const uint8_t* type = hdr + 4;
        if (chunkLen > fileSize - pos - 12u) break;

        if (std::memcmp(type, "IEND", 4) == 0) break;
        if (std::memcmp(type, "eXIf", 4) == 0 && chunkLen <= kMaxExifBlobBytes) {
            std::vector<uint8_t> data(chunkLen);
            if (readAt(in, pos + 8u, data.data(), chunkLen)) {
                tiff::Reader reader(data.data(), data.size());
                parseTiffContainer(reader, out, false, includeXmp);
            }
        } else if (includeXmp && std::memcmp(type, "iTXt", 4) == 0 &&
                   out.xmpPacket.empty() && chunkLen <= kMaxXmpBytes) {
            std::vector<uint8_t> data(chunkLen);
            if (readAt(in, pos + 8u, data.data(), chunkLen)) {
                const uint8_t* nul1 = static_cast<const uint8_t*>(std::memchr(data.data(), '\0', chunkLen));
                if (nul1 && static_cast<size_t>(nul1 - data.data()) == 17 &&
                    std::memcmp(data.data(), "XML:com.adobe.xmp", 17) == 0) {
                    size_t cur = 18;
                    if (cur + 2 <= chunkLen) {
                        const uint8_t compFlag = data[cur++];
                        const uint8_t compMethod = data[cur++];
                        const uint8_t* nul2 = static_cast<const uint8_t*>(
                            std::memchr(data.data() + cur, '\0', chunkLen - cur));
                        if (nul2) {
                            cur = static_cast<size_t>(nul2 - data.data()) + 1u;
                            const uint8_t* nul3 = static_cast<const uint8_t*>(
                                std::memchr(data.data() + cur, '\0', chunkLen - cur));
                            if (nul3) {
                                cur = static_cast<size_t>(nul3 - data.data()) + 1u;
                                if (compFlag == 0) {
                                    out.xmpPacket = sanitizeXmpPacket(data.data() + cur, chunkLen - cur, true, true);
                                } else if (compFlag == 1 && compMethod == 0) {
                                    std::vector<uint8_t> inflated;
                                    if (inflateBounded(data.data() + cur, chunkLen - cur, inflated)) {
                                        out.xmpPacket = sanitizeXmpPacket(inflated.data(), inflated.size(), true, true);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        pos += 12u + uint64_t(chunkLen);
    }
}

void parseWebpMetadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    if (fileSize < 20) return;
    static constexpr char kExifPrefix[] = "Exif\0\0";
    uint64_t pos = 12u;
    uint32_t chunks = 0;
    while (pos + 8u <= fileSize && chunks++ < kMaxBoxesScanned) {
        uint8_t hdr[8]{};
        if (!readAt(in, pos, hdr, 8)) break;
        const uint32_t chunkLen = readEndian32(hdr + 4, true);
        const uint64_t dataStart = pos + 8u;
        if (chunkLen > fileSize - dataStart) break;
        if (std::memcmp(hdr, "EXIF", 4) == 0 && chunkLen >= 8 && chunkLen <= kMaxExifBlobBytes) {
            std::vector<uint8_t> data(chunkLen);
            if (readAt(in, dataStart, data.data(), chunkLen)) {
                size_t start = 0;
                if (data.size() > 6u && std::memcmp(data.data(), kExifPrefix, 6u) == 0) {
                    start = 6u;
                }
                tiff::Reader reader(data.data() + start, data.size() - start);
                parseTiffContainer(reader, out, false, includeXmp);
            }
        } else if (includeXmp && std::memcmp(hdr, "XMP ", 4) == 0 &&
                   out.xmpPacket.empty() && chunkLen > 0 && chunkLen <= kMaxXmpBytes) {
            std::vector<uint8_t> data(chunkLen);
            if (readAt(in, dataStart, data.data(), chunkLen)) {
                out.xmpPacket = sanitizeXmpPacket(data.data(), data.size(), true, true);
            }
        }
        const uint64_t padded = uint64_t(chunkLen) + (uint64_t(chunkLen) & 1ULL);
        if (padded > fileSize - dataStart) break;
        pos = dataStart + padded;
    }
}

void parseRafMetadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    if (fileSize < 92u) return;
    uint8_t buf[8]{};
    if (!readAt(in, 84u, buf, 8)) return;
    const uint64_t jpegOffset = readBE32(buf);
    const uint64_t jpegLength = readBE32(buf + 4);
    if (jpegOffset < 92u || jpegLength < 4u || jpegOffset > fileSize || jpegLength > fileSize - jpegOffset) {
        return;
    }
    parseJpegMetadataRange(in, jpegOffset, jpegOffset + jpegLength, out, includeXmp);
}

struct BmffBoxHeader {
    char type[4]{};
    uint64_t dataStart = 0;
    uint64_t end = 0;
};

bool readBmffBoxHeader(std::ifstream& in, uint64_t pos, uint64_t limit, BmffBoxHeader& out) {
    if (pos + 8u > limit) return false;
    uint8_t hdr[16]{};
    if (!readAt(in, pos, hdr, 8)) return false;
    uint64_t size = readBE32(hdr);
    uint64_t headerSize = 8u;
    if (size == 1u) {
        if (pos + 16u > limit || !readAt(in, pos + 8u, hdr + 8, 8)) return false;
        size = readBE64(hdr + 8);
        headerSize = 16u;
    } else if (size == 0u) {
        size = limit - pos;
    }
    if (size < headerSize || size > limit - pos) return false;
    std::memcpy(out.type, hdr + 4, 4);
    out.dataStart = pos + headerSize;
    out.end = pos + size;
    return true;
}

void parseCr3Metadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    uint64_t pos = 0;
    uint32_t topCount = 0;
    BmffBoxHeader box{};
    while (pos + 8u <= fileSize && topCount++ < kMaxBoxesScanned) {
        if (!readBmffBoxHeader(in, pos, fileSize, box)) break;
        if (std::memcmp(box.type, "moov", 4) == 0) {
            uint64_t mpos = box.dataStart;
            uint32_t mcount = 0;
            BmffBoxHeader sub{};
            while (mpos + 8u <= box.end && mcount++ < kMaxBoxesScanned) {
                if (!readBmffBoxHeader(in, mpos, box.end, sub)) break;
                if (std::memcmp(sub.type, "uuid", 4) == 0 && sub.end - sub.dataStart >= 16u) {
                    uint8_t uuid[16]{};
                    if (readAt(in, sub.dataStart, uuid, 16) &&
                        std::memcmp(uuid, kCr3CanonUuid, 16) == 0) {
                        uint64_t cpos = sub.dataStart + 16u;
                        uint32_t ccount = 0;
                        BmffBoxHeader cmt{};
                        while (cpos + 8u <= sub.end && ccount++ < kMaxBoxesScanned) {
                            if (!readBmffBoxHeader(in, cpos, sub.end, cmt)) break;
                            const uint64_t payloadLen = cmt.end - cmt.dataStart;
                            if (payloadLen >= 8u && payloadLen <= kMaxExifBlobBytes) {
                                const bool isCmt1 = std::memcmp(cmt.type, "CMT1", 4) == 0;
                                const bool isCmt2 = std::memcmp(cmt.type, "CMT2", 4) == 0;
                                const bool isCmt4 = std::memcmp(cmt.type, "CMT4", 4) == 0;
                                if (isCmt1 || isCmt2 || isCmt4) {
                                    std::vector<uint8_t> bytes(static_cast<size_t>(payloadLen));
                                    if (readAt(in, cmt.dataStart, bytes.data(), bytes.size())) {
                                        if (isCmt1) {
                                            tiff::Reader reader(bytes.data(), bytes.size());
                                            parseTiffContainer(reader, out, false, includeXmp);
                                        } else if (isCmt2) {
                                            parseDirectExifBlock(bytes.data(), bytes.size(), out);
                                        } else if (isCmt4) {
                                            parseDirectGpsBlock(bytes.data(), bytes.size(), out.gps);
                                        }
                                    }
                                }
                            }
                            cpos = cmt.end;
                        }
                    }
                }
                mpos = sub.end;
            }
            break;
        }
        pos = box.end;
    }
}

struct BmffItemInfo {
    uint32_t id = 0;
    std::string type;
    std::string contentType;
};

struct BmffExtent {
    uint64_t offset = 0;
    uint64_t length = 0;
};

uint64_t readBeVar(const uint8_t* p, uint8_t size) noexcept {
    uint64_t v = 0;
    for (uint8_t i = 0; i < size; ++i) {
        v = (v << 8) | p[i];
    }
    return v;
}

void parseIsoBmffMetadata(std::ifstream& in, uint64_t fileSize, TiffCaptureMetadata& out, bool includeXmp) {
    // Scan top-level boxes cleanly without reading media data (`mdat`).
    uint64_t cursor = 0;
    uint32_t boxCount = 0;
    while (cursor + 8 <= fileSize && boxCount++ < kMaxBoxesScanned) {
        uint8_t hdr[16];
        in.clear();
        in.seekg(static_cast<std::streamoff>(cursor));
        if (!in.read(reinterpret_cast<char*>(hdr), 8)) break;
        uint64_t size = readBE32(hdr);
        uint64_t headerSize = 8;
        if (size == 1) {
            if (!in.read(reinterpret_cast<char*>(hdr + 8), 8)) break;
            size = readBE64(hdr + 8);
            headerSize = 16;
        } else if (size == 0) {
            size = fileSize - cursor;
        }
        if (size < headerSize || cursor + size > fileSize) break;
        const bool isMeta = std::memcmp(hdr + 4, "meta", 4) == 0;
        if (isMeta && size <= kMaxMetaBoxBytes) {
            const size_t bodySize = static_cast<size_t>(size - headerSize);
            if (bodySize < 4) break;
            std::vector<uint8_t> meta(bodySize);
            if (!in.read(reinterpret_cast<char*>(meta.data()), static_cast<std::streamsize>(bodySize))) break;

            std::vector<BmffItemInfo> items;
            std::vector<std::pair<uint32_t, std::vector<BmffExtent>>> locations;

            size_t pos = 4; // FullBox version + flags
            uint32_t innerBoxes = 0;
            while (pos + 8 <= meta.size() && innerBoxes++ < kMaxBoxesScanned) {
                uint64_t subSize = readBE32(&meta[pos]);
                size_t subHdr = 8;
                if (subSize == 1 && pos + 16 <= meta.size()) {
                    subSize = readBE64(&meta[pos + 8]);
                    subHdr = 16;
                }
                if (subSize < subHdr || subSize > meta.size() - pos) break;
                const uint8_t* subType = &meta[pos + 4];
                const uint8_t* subData = &meta[pos + subHdr];
                const size_t subLen = static_cast<size_t>(subSize - subHdr);

                if (std::memcmp(subType, "iinf", 4) == 0 && subLen >= 6) {
                    const uint8_t ver = subData[0];
                    size_t p = 4;
                    const uint32_t count = (ver == 0) ? readBE16(subData + p) : readBE32(subData + p);
                    p += (ver == 0) ? 2u : 4u;
                    for (uint32_t i = 0; i < count && p + 8 <= subLen; ++i) {
                        const uint32_t infeSize = readBE32(subData + p);
                        if (infeSize < 12 || p + infeSize > subLen) break;
                        if (std::memcmp(subData + p + 4, "infe", 4) == 0) {
                            const uint8_t infeVer = subData[p + 8];
                            if (infeVer == 2 || infeVer == 3) {
                                size_t ip = p + 12;
                                const uint32_t id = (infeVer == 2) ? readBE16(subData + ip) : readBE32(subData + ip);
                                ip += (infeVer == 2) ? 2u : 4u;
                                ip += 2u; // item_protection_index
                                if (ip + 4 <= p + infeSize) {
                                    BmffItemInfo info;
                                    info.id = id;
                                    info.type.assign(reinterpret_cast<const char*>(subData + ip), 4);
                                    ip += 4u;
                                    const size_t rem = p + infeSize - ip;
                                    const auto* nul1 = static_cast<const uint8_t*>(std::memchr(subData + ip, '\0', rem));
                                    if (nul1) {
                                        ip = static_cast<size_t>(nul1 - subData) + 1u;
                                        if (info.type == "mime" && ip < p + infeSize) {
                                            const size_t rem2 = p + infeSize - ip;
                                            const auto* nul2 = static_cast<const uint8_t*>(
                                                std::memchr(subData + ip, '\0', rem2));
                                            const size_t ctLen = nul2 ? static_cast<size_t>(nul2 - (subData + ip)) : rem2;
                                            info.contentType.assign(reinterpret_cast<const char*>(subData + ip), ctLen);
                                        }
                                    }
                                    items.push_back(std::move(info));
                                }
                            }
                        }
                        p += infeSize;
                    }
                } else if (std::memcmp(subType, "iloc", 4) == 0 && subLen >= 8) {
                    const uint8_t ver = subData[0];
                    const uint8_t offSize = subData[4] >> 4;
                    const uint8_t lenSize = subData[4] & 0x0F;
                    const uint8_t baseOffSize = subData[5] >> 4;
                    const uint8_t idxSize = (ver >= 1) ? (subData[5] & 0x0F) : 0;
                    size_t p = 6;
                    const uint32_t itemCount = (ver < 2)
                        ? (p + 2 <= subLen ? readBE16(subData + p) : 0u)
                        : (p + 4 <= subLen ? readBE32(subData + p) : 0u);
                    p += (ver < 2) ? 2u : 4u;
                    for (uint32_t i = 0; i < itemCount && p <= subLen; ++i) {
                        uint32_t itemId = 0;
                        if (ver < 2) {
                            if (p + 2 > subLen) break;
                            itemId = readBE16(subData + p);
                            p += 2;
                        } else {
                            if (p + 4 > subLen) break;
                            itemId = readBE32(subData + p);
                            p += 4;
                        }
                        uint8_t constructionMethod = 0;
                        if (ver == 1 || ver == 2) {
                            if (p + 2 > subLen) break;
                            constructionMethod = subData[p + 1] & 0x0F;
                            p += 2;
                        }
                        if (p + 2 + baseOffSize + 2 > subLen) break;
                        p += 2; // data_reference_index
                        const uint64_t baseOffset = readBeVar(subData + p, baseOffSize);
                        p += baseOffSize;
                        const uint16_t extCount = readBE16(subData + p);
                        p += 2;
                        std::vector<BmffExtent> extents;
                        for (uint16_t e = 0; e < extCount; ++e) {
                            if (p + idxSize + offSize + lenSize > subLen) break;
                            p += idxSize;
                            const uint64_t extOff = readBeVar(subData + p, offSize);
                            p += offSize;
                            const uint64_t extLen = readBeVar(subData + p, lenSize);
                            p += lenSize;
                            if (constructionMethod == 0 && extLen > 0) {
                                extents.push_back({baseOffset + extOff, extLen});
                            }
                        }
                        if (!extents.empty()) {
                            locations.emplace_back(itemId, std::move(extents));
                        }
                    }
                }
                pos += static_cast<size_t>(subSize);
            }

            auto readExtents = [&](const std::vector<BmffExtent>& exts, size_t maxBytes) {
                std::vector<uint8_t> data;
                for (const auto& ext : exts) {
                    if (ext.offset > fileSize || ext.length > fileSize - ext.offset) return std::vector<uint8_t>{};
                    if (data.size() + ext.length > maxBytes) return std::vector<uint8_t>{};
                    const size_t prev = data.size();
                    data.resize(prev + static_cast<size_t>(ext.length));
                    in.clear();
                    in.seekg(static_cast<std::streamoff>(ext.offset));
                    if (!in.read(reinterpret_cast<char*>(data.data() + prev),
                                 static_cast<std::streamsize>(ext.length))) {
                        return std::vector<uint8_t>{};
                    }
                }
                return data;
            };

            for (const auto& info : items) {
                const auto locIt = std::find_if(locations.begin(), locations.end(),
                    [&](const auto& kv) { return kv.first == info.id; });
                if (locIt == locations.end()) continue;
                if (info.type == "Exif") {
                    const auto payload = readExtents(locIt->second, kMaxExifBlobBytes + 4u);
                    if (payload.size() > 4u) {
                        const uint32_t tiffOffset = readBE32(payload.data());
                        const size_t start = 4u + size_t(tiffOffset);
                        if (start < payload.size()) {
                            tiff::Reader reader(payload.data() + start, payload.size() - start);
                            parseTiffContainer(reader, out, false, includeXmp);
                        }
                    }
                } else if (includeXmp && info.type == "mime" && info.contentType == "application/rdf+xml" &&
                           out.xmpPacket.empty()) {
                    const auto payload = readExtents(locIt->second, kMaxXmpBytes);
                    if (!payload.empty()) {
                        out.xmpPacket = sanitizeXmpPacket(payload.data(), payload.size(), true, true);
                    }
                }
            }
            break;
        }
        cursor += size;
    }
}

#if !defined(RAWLAB_TIFF_METADATA_NO_LIBRAW)
std::string formatUtcTimestamp(time_t ts) {
    if (ts <= 0) return {};
    std::tm tmVal{};
#ifdef _WIN32
    if (gmtime_s(&tmVal, &ts) != 0) return {};
#else
    if (!gmtime_r(&ts, &tmVal)) return {};
#endif
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d:%02d:%02d %02d:%02d:%02d",
        tmVal.tm_year + 1900, tmVal.tm_mon + 1, tmVal.tm_mday,
        tmVal.tm_hour, tmVal.tm_min, tmVal.tm_sec);
    return buf;
}

TiffExifRational positiveFloatToRational(float value, uint32_t scale = 10000u) {
    if (!std::isfinite(value) || value <= 0.0f) return {};
    if (value < 1.0f && value >= 1.0f / 32000.0f) {
        const double inv = 1.0 / double(value);
        const double roundedInv = std::round(inv);
        if (roundedInv >= 1.0 && std::abs(inv - roundedInv) < 1e-3 * roundedInv) {
            return {1u, static_cast<uint32_t>(roundedInv)};
        }
    }
    const double scaled = std::round(double(value) * double(scale));
    if (scaled <= 0.0 || scaled > double(std::numeric_limits<uint32_t>::max())) {
        return {static_cast<uint32_t>(std::max(1.0, std::round(double(value)))), 1u};
    }
    return {static_cast<uint32_t>(scaled), scale};
}

std::string cleanCStr(const char* s, size_t maxLen) {
    if (!s) return {};
    const size_t len = strnlen(s, maxLen);
    std::string out(s, len);
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) {
        out.pop_back();
    }
    return out;
}

void augmentWithLibRaw(const std::filesystem::path& sourcePath, TiffCaptureMetadata& out, bool includeXmp) {
    // LibRaw exceeds a macOS/iOS GCD worker thread's 512 KB default stack.
    ScopedRaw scoped;
    auto& raw = scoped.raw;
    const std::string utf8Path = sourcePath.u8string();
    if (openRawFile(*raw, utf8Path, scoped.dngHost) != LIBRAW_SUCCESS) {
        return;
    }

    const auto& idata = raw->imgdata.idata;
    const auto& other = raw->imgdata.other;
    const auto& lens = raw->imgdata.lens;
    const auto& shooting = raw->imgdata.shootinginfo;

    assignIfEmpty(out.make, cleanCStr(idata.make, sizeof(idata.make)));
    assignIfEmpty(out.model, cleanCStr(idata.model, sizeof(idata.model)));
    assignIfEmpty(out.artist, cleanCStr(other.artist, sizeof(other.artist)));
    assignIfEmpty(out.imageDescription, cleanCStr(other.desc, sizeof(other.desc)));

    if (!out.hasExposureTime && other.shutter > 0.0f) {
        const auto r = positiveFloatToRational(other.shutter, 1000000u);
        if (r.valid()) {
            out.exposureTime = r;
            out.hasExposureTime = true;
        }
    }
    if (!out.hasFNumber && other.aperture > 0.0f) {
        const auto r = positiveFloatToRational(other.aperture, 100u);
        if (r.valid()) {
            out.fNumber = r;
            out.hasFNumber = true;
        }
    }
    if (!out.hasIsoSpeed && other.iso_speed > 0.0f && other.iso_speed <= 65535.0f) {
        out.isoSpeed = static_cast<uint16_t>(std::lround(other.iso_speed));
        out.hasIsoSpeed = true;
    }
    if (!out.hasFocalLength && other.focal_len > 0.0f) {
        const auto r = positiveFloatToRational(other.focal_len, 100u);
        if (r.valid()) {
            out.focalLength = r;
            out.hasFocalLength = true;
        }
    }
    if (!out.hasFocalLengthIn35mm && lens.FocalLengthIn35mmFormat > 0) {
        out.focalLengthIn35mm = lens.FocalLengthIn35mmFormat;
        out.hasFocalLengthIn35mm = true;
    }
    if (out.dateTimeOriginal.empty() && other.timestamp > 0) {
        assignIfEmpty(out.dateTimeOriginal, formatUtcTimestamp(other.timestamp));
    }
    if (out.dateTime.empty()) {
        if (!out.dateTimeOriginal.empty()) {
            out.dateTime = out.dateTimeOriginal;
        } else if (other.timestamp > 0) {
            assignIfEmpty(out.dateTime, formatUtcTimestamp(other.timestamp));
        }
    }
    assignIfEmpty(out.lensMake, cleanCStr(lens.LensMake, sizeof(lens.LensMake)));
    assignIfEmpty(out.lensModel, cleanCStr(lens.Lens, sizeof(lens.Lens)));
    assignIfEmpty(out.lensSerialNumber, cleanCStr(lens.LensSerial, sizeof(lens.LensSerial)));
    assignIfEmpty(out.bodySerialNumber, cleanCStr(shooting.BodySerial, sizeof(shooting.BodySerial)));

    if (!out.gps.present && other.parsed_gps.gpsparsed != 0) {
        const auto& pg = other.parsed_gps;
        if (pg.latref != 0 && pg.longref != 0) {
            out.gps.present = true;
            out.gps.latitudeRef = std::string(1, pg.latref);
            out.gps.longitudeRef = std::string(1, pg.longref);
            out.gps.hasLatitude = true;
            out.gps.hasLongitude = true;
            for (int i = 0; i < 3; ++i) {
                out.gps.latitude[i] = positiveFloatToRational(std::abs(pg.latitude[i]), 10000u);
                out.gps.longitude[i] = positiveFloatToRational(std::abs(pg.longitude[i]), 10000u);
                out.gps.timeStamp[i] = positiveFloatToRational(std::abs(pg.gpstimestamp[i]), 100u);
            }
            out.gps.hasTimeStamp = (pg.gpstimestamp[0] != 0.0f || pg.gpstimestamp[1] != 0.0f || pg.gpstimestamp[2] != 0.0f);
            if (std::isfinite(pg.altitude) && pg.altitude != 0.0f) {
                out.gps.hasAltitudeRef = true;
                out.gps.altitudeRef = pg.altitude < 0.0f ? 1 : 0;
                out.gps.hasAltitude = true;
                out.gps.altitude = positiveFloatToRational(std::abs(pg.altitude), 100u);
            }
        }
    }

    if (includeXmp && out.xmpPacket.empty() && idata.xmpdata != nullptr && idata.xmplen > 0 && idata.xmplen <= kMaxXmpBytes) {
        out.xmpPacket = sanitizeXmpPacket(reinterpret_cast<const uint8_t*>(idata.xmpdata), idata.xmplen, true, true);
    }

    raw->recycle();
}
#endif

} // namespace

void parseTiffExifBlock(const uint8_t* data, size_t size, TiffCaptureMetadata& out) {
    if (!data || size < 8 || size > kMaxExifBlobBytes) return;
    tiff::Reader reader(data, size);
    parseTiffContainer(reader, out, false);
}

void stripXmpElementsByPrefixOrExact(std::string& xml, const std::string& tagOrPrefix, bool prefixMatch) {
    const std::string needle = "<" + tagOrPrefix;
    size_t pos = 0;
    while ((pos = xml.find(needle, pos)) != std::string::npos) {
        size_t nameEnd = pos + 1 + tagOrPrefix.size();
        if (prefixMatch) {
            while (nameEnd < xml.size() &&
                   (std::isalnum(static_cast<unsigned char>(xml[nameEnd])) || xml[nameEnd] == '_' || xml[nameEnd] == '-')) {
                ++nameEnd;
            }
        }
        if (nameEnd >= xml.size()) break;
        const char next = xml[nameEnd];
        if (next != '>' && next != '/' && next != ' ' && next != '\t' && next != '\r' && next != '\n') {
            pos = nameEnd;
            continue;
        }
        const std::string fullTag = xml.substr(pos + 1, nameEnd - (pos + 1));
        const size_t openGt = xml.find('>', nameEnd);
        if (openGt == std::string::npos) break;
        if (openGt > pos && xml[openGt - 1] == '/') {
            xml.erase(pos, openGt + 1 - pos);
            continue;
        }
        const std::string closeTag = "</" + fullTag + ">";
        const size_t closePos = xml.find(closeTag, openGt + 1);
        if (closePos == std::string::npos) {
            pos = openGt + 1;
            continue;
        }
        xml.erase(pos, closePos + closeTag.size() - pos);
    }
}

void stripXmpAttributesByPrefixOrExact(std::string& xml, const std::string& attrOrPrefix, bool prefixMatch) {
    size_t pos = 0;
    while ((pos = xml.find(attrOrPrefix, pos)) != std::string::npos) {
        if (pos == 0 || (xml[pos - 1] != ' ' && xml[pos - 1] != '\t' && xml[pos - 1] != '\r' && xml[pos - 1] != '\n')) {
            pos += attrOrPrefix.size();
            continue;
        }
        size_t nameEnd = pos + attrOrPrefix.size();
        if (prefixMatch) {
            while (nameEnd < xml.size() &&
                   (std::isalnum(static_cast<unsigned char>(xml[nameEnd])) || xml[nameEnd] == '_' || xml[nameEnd] == '-')) {
                ++nameEnd;
            }
        }
        if (nameEnd >= xml.size() || xml[nameEnd] != '=') {
            pos = nameEnd;
            continue;
        }
        const size_t qStart = nameEnd + 1;
        if (qStart >= xml.size()) break;
        const char quote = xml[qStart];
        if (quote != '"' && quote != '\'') {
            pos = qStart;
            continue;
        }
        const size_t qEnd = xml.find(quote, qStart + 1);
        if (qEnd == std::string::npos) break;
        size_t eraseStart = pos;
        while (eraseStart > 0 &&
               (xml[eraseStart - 1] == ' ' || xml[eraseStart - 1] == '\t' ||
                xml[eraseStart - 1] == '\r' || xml[eraseStart - 1] == '\n')) {
            --eraseStart;
        }
        if (eraseStart == 0 || xml[eraseStart - 1] == '<') {
            xml.erase(pos, qEnd + 1 - pos);
            pos = eraseStart;
        } else {
            xml.erase(eraseStart, qEnd + 1 - eraseStart);
            pos = eraseStart;
        }
    }
}

std::vector<uint8_t> sanitizeXmpPacket(
    const uint8_t* data,
    size_t size,
    bool includeLocation,
    bool includeSerialNumbers
) {
    if (!data || size == 0 || size > kMaxXmpBytes) return {};
    if (std::memchr(data, '\0', size) != nullptr) return {};
    std::string xml(reinterpret_cast<const char*>(data), size);
    if (xml.find('<') == std::string::npos) return {};

    // Normalize <tiff:Orientation>N</tiff:Orientation> -> 1 so rendered pixels always agree with IFD0 Orientation=1.
    size_t searchPos = 0;
    const std::string openTag = "<tiff:Orientation>";
    const std::string closeTag = "</tiff:Orientation>";
    while ((searchPos = xml.find(openTag, searchPos)) != std::string::npos) {
        const size_t valStart = searchPos + openTag.size();
        const size_t valEnd = xml.find(closeTag, valStart);
        if (valEnd == std::string::npos) break;
        xml.replace(valStart, valEnd - valStart, "1");
        searchPos = valStart + 1 + closeTag.size();
    }

    // Also normalize tiff:Orientation="..." attribute if present.
    searchPos = 0;
    const std::string attr = "tiff:Orientation=";
    while ((searchPos = xml.find(attr, searchPos)) != std::string::npos) {
        size_t qStart = searchPos + attr.size();
        if (qStart >= xml.size()) break;
        const char quote = xml[qStart];
        if (quote != '"' && quote != '\'') {
            searchPos = qStart;
            continue;
        }
        const size_t qEnd = xml.find(quote, qStart + 1);
        if (qEnd == std::string::npos) break;
        xml.replace(qStart + 1, qEnd - (qStart + 1), "1");
        searchPos = qStart + 3;
    }

    if (!includeLocation) {
        stripXmpElementsByPrefixOrExact(xml, "exif:GPS", true);
        stripXmpAttributesByPrefixOrExact(xml, "exif:GPS", true);
    }
    if (!includeSerialNumbers) {
        for (const char* tag : {
                 "aux:SerialNumber",
                 "aux:LensSerialNumber",
                 "aux:OwnerName",
                 "exifEX:BodySerialNumber",
                 "exifEX:LensSerialNumber",
                 "exifEX:CameraOwnerName",
             }) {
            stripXmpElementsByPrefixOrExact(xml, tag, false);
            stripXmpAttributesByPrefixOrExact(xml, tag, false);
        }
    }

    return std::vector<uint8_t>(xml.begin(), xml.end());
}

TiffCaptureMetadata extractTiffCaptureMetadata(const std::filesystem::path& sourcePath, bool includeXmp) {
    TiffCaptureMetadata out;
    if (sourcePath.empty()) return out;

    std::error_code ec;
    const uint64_t fileSize = std::filesystem::file_size(sourcePath, ec);
    if (ec || fileSize < 8) return out;

    std::ifstream in(sourcePath, std::ios::binary);
    if (!in) return out;

    uint8_t magic[16]{};
    in.read(reinterpret_cast<char*>(magic), sizeof(magic));
    const size_t readBytes = static_cast<size_t>(in.gcount());
    if (readBytes < 8) return out;

    static constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    static constexpr char kRafSig[16] = {
        'F', 'U', 'J', 'I', 'F', 'I', 'L', 'M', 'C', 'C', 'D', '-', 'R', 'A', 'W', ' '
    };
    const bool isJpeg = (magic[0] == 0xFF && magic[1] == 0xD8);
    const bool isPng = (std::memcmp(magic, kPngSig, 8) == 0);
    const bool isWebp = (readBytes >= 12 &&
                         std::memcmp(magic, "RIFF", 4) == 0 &&
                         std::memcmp(magic + 8, "WEBP", 4) == 0);
    const bool isRaf = (readBytes >= 16 && std::memcmp(magic, kRafSig, 16) == 0);
    const bool isBmff = (readBytes >= 12 && std::memcmp(magic + 4, "ftyp", 4) == 0);
    const bool isCr3 = isBmff && std::memcmp(magic + 8, "crx ", 4) == 0;
    const bool isTiffMagic =
        (magic[0] == 'I' && magic[1] == 'I' && ((magic[2] == 42 && magic[3] == 0) ||
                                                (magic[2] == 43 && magic[3] == 0) ||
                                                (magic[2] == 0x55 && magic[3] == 0) ||
                                                (magic[2] == 'R' && (magic[3] == 'O' || magic[3] == 'S')))) ||
        (magic[0] == 'M' && magic[1] == 'M' && ((magic[2] == 0 && magic[3] == 42) ||
                                                (magic[2] == 0 && magic[3] == 43)));

    if (isJpeg) {
        parseJpegMetadata(in, fileSize, out, includeXmp);
        return out;
    }
    if (isPng) {
        parsePngMetadata(in, fileSize, out, includeXmp);
        return out;
    }
    if (isWebp) {
        parseWebpMetadata(in, fileSize, out, includeXmp);
        return out;
    }
    if (isBmff && !isCr3) {
        parseIsoBmffMetadata(in, fileSize, out, includeXmp);
        return out;
    }
    if (isRaf) {
        parseRafMetadata(in, fileSize, out, includeXmp);
    } else if (isCr3) {
        parseCr3Metadata(in, fileSize, out, includeXmp);
    } else if (isTiffMagic) {
        in.clear();
        in.seekg(0);
        tiff::Reader reader(in, fileSize);
        parseTiffContainer(reader, out, true, includeXmp);
    }

#if !defined(RAWLAB_TIFF_METADATA_NO_LIBRAW)
    // Augment RAW / DNG / CR3 / RAF / X3F sources using LibRaw without unpacking pixel buffers.
    augmentWithLibRaw(sourcePath, out, includeXmp);
#endif
    return out;
}

} // namespace sony2fuji
