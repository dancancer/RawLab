#include "codecs/raster/display_image.h"
#include "codecs/raster/display_image_portable_internal.h"
#include "codecs/raster/file_detect.h"
#include "codecs/raster/icc_profiles.h"
#include "codecs/raster/raster_icc_color.h"
#include "codecs/raster/tiff_ifd.h"
#include "codecs/raster/tiff_raster_decoder.h"
#include "codecs/hdr/hdr_heif.h"

#include <lcms2.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace sony2fuji::portable_raster {
namespace {

std::atomic<uint64_t> gDisplayImageDecodeCount{0};

bool regularFile(const char* path) noexcept {
    try {
        std::error_code error;
        const auto file = std::filesystem::u8path(path);
        return std::filesystem::is_regular_file(file, error) && !error;
    } catch (...) {
        return false;
    }
}

RenderStatus mapTiffException(const std::exception& error) noexcept {
    const std::string msg = error.what() ? error.what() : "";
    if (msg.find("Unable to open") != std::string::npos) return RenderStatus::IoError;
    static constexpr const char* kProcessingNeedles[] = {
        "Truncated",
        "Invalid TIFF",
        "Missing TIFF",
    };
    for (const char* needle : kProcessingNeedles) {
        if (msg.find(needle) != std::string::npos) return RenderStatus::ProcessingError;
    }
    return RenderStatus::Unsupported;
}

template <typename PixelT>
RenderStatus orientPixels(const PixelT* src, uint32_t width, uint32_t height,
                          uint32_t orientation, PixelBufferFormat format,
                          OwnedPixelBuffer& out) noexcept {
    const bool swapAxes = orientation >= 5;
    const uint32_t outW = swapAxes ? height : width;
    const uint32_t outH = swapAxes ? width : height;
    const auto st = allocatePixelBuffer(outW, outH, format, out);
    if (st != RenderStatus::Ok) return st;
    auto* dst = static_cast<PixelT*>(out.data);
    for (uint32_t sy = 0; sy < height; ++sy) {
        for (uint32_t sx = 0; sx < width; ++sx) {
            uint32_t dx = sx, dy = sy;
            switch (orientation) {
                case 2: dx = width - 1 - sx; break;
                case 3: dx = width - 1 - sx; dy = height - 1 - sy; break;
                case 4: dy = height - 1 - sy; break;
                case 5: dx = sy; dy = sx; break;
                case 6: dx = height - 1 - sy; dy = sx; break;
                case 7: dx = height - 1 - sy; dy = width - 1 - sx; break;
                case 8: dx = sy; dy = width - 1 - sx; break;
                default: break;
            }
            const PixelT* s = src + (static_cast<size_t>(sy) * width + sx) * 4u;
            PixelT* d = dst + (static_cast<size_t>(dy) * outW + dx) * 4u;
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
            d[3] = s[3];
        }
    }
    return RenderStatus::Ok;
}

RenderStatus loadDisplayPortableImpl(const char* path,
                                     bool isPreview,
                                     uint32_t previewEdge,
                                     OwnedPixelBuffer& output,
                                     uint32_t* orientedSourceWidth,
                                     uint32_t* orientedSourceHeight,
                                     bool* gainMap) {
    if (gainMap) *gainMap = false;
    if (orientedSourceWidth) *orientedSourceWidth = 0;
    if (orientedSourceHeight) *orientedSourceHeight = 0;
    output.reset();
    if (!path || path[0] == '\0') return RenderStatus::InvalidArgument;
    if (isPreview && previewEdge == 0) return RenderStatus::InvalidArgument;
    if (!regularFile(path)) return RenderStatus::IoError;

    const auto detected = sony2fuji::detectFileKind(path);
    if (detected.status == SONY2FUJI_STATUS_IO_ERROR) return RenderStatus::IoError;
    if (detected.kind == SONY2FUJI_FILE_KIND_RAW) return RenderStatus::Unsupported;

    PortableDecodeResult result;
    RenderStatus status = RenderStatus::Unsupported;
    switch (detected.container) {
        case SONY2FUJI_FILE_CONTAINER_JPEG:
            status = decodeJpegPortable(path, isPreview, previewEdge, result, gainMap);
            break;
        case SONY2FUJI_FILE_CONTAINER_PNG:
            status = decodePngPortable(path, isPreview, previewEdge, result);
            break;
        case SONY2FUJI_FILE_CONTAINER_TIFF:
            status = decodeTiffPortable(path, isPreview, previewEdge, result);
            break;
        case SONY2FUJI_FILE_CONTAINER_HEIF:
            status = decodeHeifPortable(path, isPreview, previewEdge, result, gainMap);
            break;
        default:
            return RenderStatus::Unsupported;
    }
    if (status != RenderStatus::Ok) return status;

    output = std::move(result.buffer);
    if (orientedSourceWidth) *orientedSourceWidth = result.orientedSourceWidth;
    if (orientedSourceHeight) *orientedSourceHeight = result.orientedSourceHeight;
    return RenderStatus::Ok;
}

RenderStatus loadDisplayPortable(const char* path,
                                 bool isPreview,
                                 uint32_t previewEdge,
                                 OwnedPixelBuffer& output,
                                 uint32_t* orientedSourceWidth,
                                 uint32_t* orientedSourceHeight,
                                 bool* gainMap) {
    RenderStatus status = RenderStatus::ProcessingError;
    try {
        return loadDisplayPortableImpl(
            path, isPreview, previewEdge, output, orientedSourceWidth, orientedSourceHeight, gainMap);
    } catch (const std::bad_alloc&) {
        status = RenderStatus::OutOfMemory;
    } catch (...) {
    }
    if (orientedSourceWidth) *orientedSourceWidth = 0;
    if (orientedSourceHeight) *orientedSourceHeight = 0;
    output.reset();
    return status;
}

struct CmsProfileDeleter {
    void operator()(cmsHPROFILE p) const noexcept {
        if (p) cmsCloseProfile(p);
    }
};
using UniqueCmsProfile = std::unique_ptr<void, CmsProfileDeleter>;

std::vector<uint8_t> serializeCmsProfile(cmsHPROFILE rawProfile) {
    UniqueCmsProfile profile(rawProfile);
    if (!profile) return {};
    cmsUInt32Number size = 0;
    if (cmsSaveProfileToMem(profile.get(), nullptr, &size) == 0 || size == 0) return {};
    std::vector<uint8_t> bytes(size);
    if (cmsSaveProfileToMem(profile.get(), bytes.data(), &size) == 0) return {};
    bytes.resize(size);
    return bytes;
}

bool readExifRational(const tiff::Reader& reader, size_t offset, double& outValue) noexcept {
    uint64_t num = 0, den = 0;
    if (!reader.integer(offset, 4, num) || !reader.integer(offset + 4, 4, den) || den == 0) {
        return false;
    }
    outValue = static_cast<double>(num) / static_cast<double>(den);
    return std::isfinite(outValue);
}

bool validChromaticity(double x, double y) noexcept {
    return std::isfinite(x) && std::isfinite(y) &&
           x >= 0.001 && x <= 0.9 && y >= 0.001 && y <= 0.9 && (x + y) < 0.999;
}

std::vector<uint8_t> buildExifColorProfile(bool hasWp, const std::array<double, 2>& wp,
                                           bool hasPrim, const std::array<double, 6>& prim,
                                           bool hasGamma, double gamma,
                                           bool hasColorSpace, uint32_t colorSpace,
                                           bool hasInteropR03) {
    if (hasWp && hasPrim && hasGamma) {
        const auto near = [](double a, double b, double tol) { return std::abs(a - b) <= tol; };
        const bool isAdobeRgb =
            near(wp[0], 0.313, 0.005) && near(wp[1], 0.329, 0.005) &&
            near(prim[0], 0.64, 0.005) && near(prim[1], 0.33, 0.005) &&
            near(prim[2], 0.21, 0.005) && near(prim[3], 0.71, 0.005) &&
            near(prim[4], 0.15, 0.005) && near(prim[5], 0.06, 0.005) &&
            near(gamma, 2.2, 0.05);
        if (isAdobeRgb) {
            return sony2fuji::iccProfileBytes(sony2fuji::ExportColorSpace::AdobeRGB);
        }
        if (validChromaticity(wp[0], wp[1]) &&
            validChromaticity(prim[0], prim[1]) &&
            validChromaticity(prim[2], prim[3]) &&
            validChromaticity(prim[4], prim[5]) &&
            gamma >= 0.5 && gamma <= 4.0) {
            const double twiceArea = std::abs(
                (prim[2] - prim[0]) * (prim[5] - prim[1]) -
                (prim[3] - prim[1]) * (prim[4] - prim[0]));
            if (twiceArea > 1e-3) {
                const cmsCIExyY white{wp[0], wp[1], 1.0};
                const cmsCIExyYTRIPLE rgb{
                    {prim[0], prim[1], 1.0},
                    {prim[2], prim[3], 1.0},
                    {prim[4], prim[5], 1.0},
                };
                cmsToneCurve* trc = cmsBuildGamma(nullptr, gamma);
                if (trc) {
                    cmsToneCurve* curves[3] = {trc, trc, trc};
                    cmsHPROFILE profile = cmsCreateRGBProfile(&white, &rgb, curves);
                    cmsFreeToneCurve(trc);
                    return serializeCmsProfile(profile);
                }
            }
        }
    }
    if ((!hasColorSpace || colorSpace == 65535u || colorSpace == 2u) &&
        (!hasColorSpace || colorSpace != 1u) &&
        (hasInteropR03 || colorSpace == 2u)) {
        return sony2fuji::iccProfileBytes(sony2fuji::ExportColorSpace::AdobeRGB);
    }
    return {};
}

}

void incrementDisplayImageDecodeCount() noexcept {
    gDisplayImageDecodeCount.fetch_add(1, std::memory_order_relaxed);
}

void previewTargetSize(uint32_t orientedWidth,
                       uint32_t orientedHeight,
                       uint32_t edge,
                       uint32_t& outWidth,
                       uint32_t& outHeight) noexcept {
    if (edge == 0 || edge >= std::max(orientedWidth, orientedHeight)) {
        outWidth = orientedWidth;
        outHeight = orientedHeight;
        return;
    }
    const uint64_t longEdge = std::max(orientedWidth, orientedHeight);
    const uint64_t shortEdge = std::min(orientedWidth, orientedHeight);
    const uint64_t scaledShort = std::max<uint64_t>(1, (shortEdge * edge + longEdge / 2) / longEdge);
    if (orientedWidth >= orientedHeight) {
        outWidth = edge;
        outHeight = static_cast<uint32_t>(scaledShort);
    } else {
        outWidth = static_cast<uint32_t>(scaledShort);
        outHeight = edge;
    }
}

bool equalBytes(const uint8_t* data, size_t size, const char* value, size_t length) noexcept {
    return size >= length && std::memcmp(data, value, length) == 0;
}

bool containsInsensitive(const uint8_t* data, size_t size, const char* needle) noexcept {
    const size_t length = std::strlen(needle);
    if (length == 0 || size < length) return false;
    for (size_t i = 0; i + length <= size; ++i) {
        bool match = true;
        for (size_t j = 0; j < length; ++j) {
            if (std::tolower(static_cast<unsigned char>(data[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool hasGainMapXmpMarker(const uint8_t* data, size_t size) noexcept {
    static constexpr const char* kMarkers[] = {
        "http://ns.adobe.com/hdr-gain-map/",
        "hdrgm:",
        "urn:com:apple:photo:2020:aux:hdrgainmap",
        "http://ns.apple.com/hdrgainmap/",
        "urn:iso:std:iso:ts:21496",
        "android:gainmap",
        "item:semantic=\"gainmap\"",
        "item:semantic='gainmap'",
        "<item:semantic>gainmap</item:semantic>",
    };
    for (const char* marker : kMarkers) {
        if (containsInsensitive(data, size, marker)) return true;
    }
    return false;
}

RenderStatus parseExifMetadata(const uint8_t* data, size_t size,
                               uint32_t& outOrientation, bool& outOrientationSpecified,
                               std::vector<uint8_t>& outFallbackIcc) noexcept {
    outOrientation = 1;
    outOrientationSpecified = false;
    outFallbackIcc.clear();
    tiff::Reader reader(data, size);
    uint32_t ifdOffset = 0;
    tiff::Directory dir{};
    if (!reader.header(ifdOffset) || !reader.directory(ifdOffset, dir)) {
        return RenderStatus::Unsupported;
    }

    bool invalidOrientation = false;
    bool hasWp = false, hasPrim = false, hasExifIfd = false;
    std::array<double, 2> wp{};
    std::array<double, 6> prim{};
    uint64_t exifIfdOffset = 0;

    if (!reader.entries(dir, [&](const tiff::Entry& entry) {
        if (entry.tag == 274) {
            if (entry.count != 1 || (entry.type != 3 && entry.type != 4)) {
                invalidOrientation = true;
                return false;
            }
            tiff::Payload payload{};
            uint64_t value = 0;
            if (!reader.payload(entry, payload) ||
                !reader.integer(payload.offset, payload.width, value) ||
                value > 8) {
                invalidOrientation = true;
                return false;
            }
            if (value != 0 && !outOrientationSpecified) {
                outOrientation = static_cast<uint32_t>(value);
                outOrientationSpecified = true;
            }
        } else if (entry.tag == 318 && entry.type == tiff::FieldType::kRational && entry.count == 2) {
            tiff::Payload payload{};
            if (reader.payload(entry, payload) &&
                readExifRational(reader, payload.offset, wp[0]) &&
                readExifRational(reader, payload.offset + 8, wp[1])) {
                hasWp = true;
            }
        } else if (entry.tag == 319 && entry.type == tiff::FieldType::kRational && entry.count == 6) {
            tiff::Payload payload{};
            if (reader.payload(entry, payload)) {
                bool allOk = true;
                for (size_t i = 0; i < 6; ++i) {
                    allOk = allOk && readExifRational(reader, payload.offset + i * 8, prim[i]);
                }
                hasPrim = allOk;
            }
        } else if (entry.tag == 34665 && entry.count == 1 &&
                   (entry.type == tiff::FieldType::kLong || entry.type == tiff::FieldType::kIfd)) {
            tiff::Payload payload{};
            if (reader.payload(entry, payload) &&
                reader.integer(payload.offset, payload.width, exifIfdOffset)) {
                hasExifIfd = true;
            }
        }
        return true;
    })) {
        if (invalidOrientation) return RenderStatus::Unsupported;
        return RenderStatus::Unsupported;
    }

    bool hasColorSpace = false, hasGamma = false, hasInteropR03 = false;
    uint32_t colorSpace = 0;
    double gamma = 0.0;
    if (hasExifIfd) {
        tiff::Traversal traversal(8, 4);
        tiff::Directory exifDir{};
        if (traversal.open(reader, ifdOffset, 0, dir) &&
            traversal.open(reader, exifIfdOffset, 1, exifDir)) {
            bool hasInteropIfd = false;
            uint64_t interopOffset = 0;
            reader.entries(exifDir, [&](const tiff::Entry& entry) {
                if (entry.tag == 40961 && entry.count == 1 &&
                    (entry.type == tiff::FieldType::kShort || entry.type == tiff::FieldType::kLong)) {
                    tiff::Payload payload{};
                    uint64_t v = 0;
                    if (reader.payload(entry, payload) && reader.integer(payload.offset, payload.width, v)) {
                        colorSpace = static_cast<uint32_t>(v);
                        hasColorSpace = true;
                    }
                } else if (entry.tag == 42240 && entry.type == tiff::FieldType::kRational && entry.count == 1) {
                    tiff::Payload payload{};
                    if (reader.payload(entry, payload) && readExifRational(reader, payload.offset, gamma)) {
                        hasGamma = true;
                    }
                } else if (entry.tag == 40965 && entry.count == 1 &&
                           (entry.type == tiff::FieldType::kLong || entry.type == tiff::FieldType::kIfd)) {
                    tiff::Payload payload{};
                    if (reader.payload(entry, payload) &&
                        reader.integer(payload.offset, payload.width, interopOffset)) {
                        hasInteropIfd = true;
                    }
                }
                return true;
            });
            tiff::Directory interopDir{};
            if (hasInteropIfd && traversal.open(reader, interopOffset, 2, interopDir)) {
                reader.entries(interopDir, [&](const tiff::Entry& entry) {
                    if (entry.tag == 1 && entry.count >= 3 && entry.count <= 8 &&
                        (entry.type == tiff::FieldType::kAscii || entry.type == tiff::FieldType::kUndefined)) {
                        tiff::Payload payload{};
                        char tagBytes[8]{};
                        if (reader.payload(entry, payload) && payload.size <= sizeof(tagBytes) &&
                            reader.read(payload.offset, tagBytes, payload.size)) {
                            if (tagBytes[0] == 'R' && tagBytes[1] == '0' && tagBytes[2] == '3' &&
                                (payload.size == 3 || tagBytes[3] == '\0')) {
                                hasInteropR03 = true;
                            }
                        }
                    }
                    return true;
                });
            }
        }
    }

    try {
        outFallbackIcc = buildExifColorProfile(
            hasWp, wp, hasPrim, prim, hasGamma, gamma, hasColorSpace, colorSpace, hasInteropR03);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        outFallbackIcc.clear();
    }
    return RenderStatus::Ok;
}

RenderStatus parseExifOrientation(const uint8_t* data, size_t size,
                                  uint32_t& outOrientation, bool& outSpecified) noexcept {
    std::vector<uint8_t> ignoredIcc;
    return parseExifMetadata(data, size, outOrientation, outSpecified, ignoredIcc);
}

RenderStatus validateIccProfileStatus(const uint8_t* iccData, size_t iccSize) noexcept {
    try {
        rawlab::validateRasterIccProfile(iccData, iccSize);
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::Unsupported;
    }
}

RenderStatus convertRgba8ToSrgbStatus(uint8_t* pixels, uint32_t width, uint32_t height,
                                      size_t strideBytes, const uint8_t* iccData, size_t iccSize) noexcept {
    try {
        rawlab::convertRgba8ToSrgb(pixels, width, height, strideBytes, iccData, iccSize);
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::Unsupported;
    }
}

RenderStatus convertRgba16ToSrgbStatus(uint16_t* pixels, size_t pixelCount,
                                       const uint8_t* iccData, size_t iccSize) noexcept {
    try {
        rawlab::convertPng16ToSrgb(pixels, pixelCount, iccData, iccSize, 4);
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::Unsupported;
    }
}

std::vector<uint8_t> buildCicpIccProfile(CicpColorSpace space) {
    static constexpr cmsCIExyY kD65{0.3127, 0.3290, 1.0};
    cmsHPROFILE profile = nullptr;
    if (space == CicpColorSpace::DisplayP3) {
        static constexpr cmsCIExyYTRIPLE kP3{
            {0.680, 0.320, 1.0}, {0.265, 0.690, 1.0}, {0.150, 0.060, 1.0}
        };
        static constexpr cmsFloat64Number kSrgbParams[5] = {
            2.4, 1.0 / 1.055, 0.055 / 1.055, 1.0 / 12.92, 0.04045
        };
        cmsToneCurve* trc = cmsBuildParametricToneCurve(nullptr, 4, kSrgbParams);
        if (trc) {
            cmsToneCurve* curves[3] = {trc, trc, trc};
            profile = cmsCreateRGBProfile(&kD65, &kP3, curves);
            cmsFreeToneCurve(trc);
        }
    } else if (space == CicpColorSpace::Rec709) {
        static constexpr cmsCIExyYTRIPLE k709{
            {0.640, 0.330, 1.0}, {0.300, 0.600, 1.0}, {0.150, 0.060, 1.0}
        };
        std::vector<cmsUInt16Number> table(4096);
        for (size_t i = 0; i < table.size(); ++i) {
            const double x = static_cast<double>(i) / static_cast<double>(table.size() - 1);
            const double y = x < 0.081 ? (x / 4.5) : std::pow((x + 0.099) / 1.099, 1.0 / 0.45);
            table[i] = static_cast<cmsUInt16Number>(std::lround(std::clamp(y, 0.0, 1.0) * 65535.0));
        }
        cmsToneCurve* trc = cmsBuildTabulatedToneCurve16(nullptr, static_cast<cmsUInt32Number>(table.size()), table.data());
        if (trc) {
            cmsToneCurve* curves[3] = {trc, trc, trc};
            profile = cmsCreateRGBProfile(&kD65, &k709, curves);
            cmsFreeToneCurve(trc);
        }
    }
    return serializeCmsProfile(profile);
}

RenderStatus allocatePixelBuffer(uint32_t width, uint32_t height, PixelBufferFormat format,
                                 OwnedPixelBuffer& out) noexcept {
    out.reset();
    const size_t pixelBytes = format == PixelBufferFormat::RGBA16 ? 8u : 4u;
    if (width == 0 || height == 0 ||
        width > std::numeric_limits<uint32_t>::max() / pixelBytes ||
        static_cast<uint64_t>(width) > kMaxDisplayPixels / height) {
        return RenderStatus::Unsupported;
    }
    const size_t stride = static_cast<size_t>(width) * pixelBytes;
    if (height > std::numeric_limits<size_t>::max() / stride) return RenderStatus::Unsupported;
    const size_t total = stride * height;
    void* mem = std::malloc(total);
    if (!mem) return RenderStatus::OutOfMemory;
    out.data = mem;
    out.sizeBytes = total;
    out.width = width;
    out.height = height;
    out.strideBytes = static_cast<uint32_t>(stride);
    out.format = format;
    return RenderStatus::Ok;
}

RenderStatus orientRgba8(const uint8_t* src, uint32_t width, uint32_t height,
                         uint32_t orientation, OwnedPixelBuffer& out) noexcept {
    return orientPixels(src, width, height, orientation, PixelBufferFormat::RGBA8, out);
}

RenderStatus orientRgba16(const uint16_t* src, uint32_t width, uint32_t height,
                          uint32_t orientation, OwnedPixelBuffer& out) noexcept {
    return orientPixels(src, width, height, orientation, PixelBufferFormat::RGBA16, out);
}

RenderStatus downsampleRgba8(const OwnedPixelBuffer& src, uint32_t dstWidth, uint32_t dstHeight,
                             OwnedPixelBuffer& out) noexcept {
    const auto st = allocatePixelBuffer(dstWidth, dstHeight, PixelBufferFormat::RGBA8, out);
    if (st != RenderStatus::Ok) return st;
    const auto* srcPixels = static_cast<const uint8_t*>(src.data);
    auto* dstPixels = static_cast<uint8_t*>(out.data);
    const double scaleX = static_cast<double>(src.width) / static_cast<double>(dstWidth);
    const double scaleY = static_cast<double>(src.height) / static_cast<double>(dstHeight);

    for (uint32_t dy = 0; dy < dstHeight; ++dy) {
        const double sy0 = static_cast<double>(dy) * scaleY;
        const double sy1 = static_cast<double>(dy + 1) * scaleY;
        const uint32_t iy0 = static_cast<uint32_t>(std::floor(sy0));
        const uint32_t iy1 = std::min<uint32_t>(src.height, static_cast<uint32_t>(std::ceil(sy1)));
        uint8_t* dstRow = dstPixels + static_cast<size_t>(dy) * out.strideBytes;
        for (uint32_t dx = 0; dx < dstWidth; ++dx) {
            const double sx0 = static_cast<double>(dx) * scaleX;
            const double sx1 = static_cast<double>(dx + 1) * scaleX;
            const uint32_t ix0 = static_cast<uint32_t>(std::floor(sx0));
            const uint32_t ix1 = std::min<uint32_t>(src.width, static_cast<uint32_t>(std::ceil(sx1)));
            double sumR = 0.0, sumG = 0.0, sumB = 0.0, weightSum = 0.0;
            for (uint32_t sy = iy0; sy < iy1; ++sy) {
                const double wy = std::min(static_cast<double>(sy + 1), sy1) - std::max(static_cast<double>(sy), sy0);
                const uint8_t* sRow = srcPixels + static_cast<size_t>(sy) * src.strideBytes;
                for (uint32_t sx = ix0; sx < ix1; ++sx) {
                    const double wx = std::min(static_cast<double>(sx + 1), sx1) - std::max(static_cast<double>(sx), sx0);
                    const double w = wx * wy;
                    const uint8_t* px = sRow + static_cast<size_t>(sx) * 4u;
                    sumR += w * px[0];
                    sumG += w * px[1];
                    sumB += w * px[2];
                    weightSum += w;
                }
            }
            const double inv = weightSum > 0.0 ? (1.0 / weightSum) : 0.0;
            dstRow[dx * 4u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(sumR * inv), 0l, 255l));
            dstRow[dx * 4u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(sumG * inv), 0l, 255l));
            dstRow[dx * 4u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(sumB * inv), 0l, 255l));
            dstRow[dx * 4u + 3u] = 255u;
        }
    }
    return RenderStatus::Ok;
}

RenderStatus decodeTiffPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out) {
    try {
        constexpr uint64_t kMaxTiff16Budget = kMobileRasterHost ? rawlab::kMaxTiff16Pixels : kMaxDisplayPixels;
        const auto info = rawlab::inspectTiff(path, kMaxDisplayPixels, kMaxTiff16Budget);
        if (!info.iccProfile.empty()) {
            const auto st = validateIccProfileStatus(info.iccProfile.data(), info.iccProfile.size());
            if (st != RenderStatus::Ok) return st;
        }
        const uint32_t orientedW = static_cast<uint32_t>(info.orientedWidth);
        const uint32_t orientedH = static_cast<uint32_t>(info.orientedHeight);

        if (isPreview) {
            uint32_t dstW = orientedW, dstH = orientedH;
            previewTargetSize(orientedW, orientedH, previewEdge, dstW, dstH);
            OwnedPixelBuffer buf;
            const auto st = allocatePixelBuffer(dstW, dstH, PixelBufferFormat::RGBA8, buf);
            if (st != RenderStatus::Ok) return st;
            incrementDisplayImageDecodeCount();
            rawlab::decodeTiffThumbnail8(path, info, static_cast<int>(dstW), static_cast<int>(dstH),
                                         static_cast<uint8_t*>(buf.data), buf.strideBytes,
                                         kMaxDisplayPixels, kMaxTiff16Budget);
            if (!info.iccProfile.empty()) {
                const auto iccSt = convertRgba8ToSrgbStatus(
                    static_cast<uint8_t*>(buf.data), dstW, dstH, buf.strideBytes,
                    info.iccProfile.data(), info.iccProfile.size());
                if (iccSt != RenderStatus::Ok) return iccSt;
            }
            out.buffer = std::move(buf);
            out.orientedSourceWidth = orientedW;
            out.orientedSourceHeight = orientedH;
            return RenderStatus::Ok;
        }

        if (info.bitDepth == 16) {
            incrementDisplayImageDecodeCount();
            auto pixels = rawlab::decodeTiff16(path, info, kMaxDisplayPixels, kMaxTiff16Budget);
            const size_t pixelCount = static_cast<size_t>(orientedW) * orientedH;
            if (!info.iccProfile.empty()) {
                const auto iccSt = convertRgba16ToSrgbStatus(
                    pixels.get(), pixelCount, info.iccProfile.data(), info.iccProfile.size());
                if (iccSt != RenderStatus::Ok) return iccSt;
            }
            out.buffer.reset();
            out.buffer.data = pixels.release();
            out.buffer.sizeBytes = pixelCount * 8u;
            out.buffer.width = orientedW;
            out.buffer.height = orientedH;
            out.buffer.strideBytes = orientedW * 8u;
            out.buffer.format = PixelBufferFormat::RGBA16;
            out.orientedSourceWidth = orientedW;
            out.orientedSourceHeight = orientedH;
            return RenderStatus::Ok;
        }

        OwnedPixelBuffer buf;
        const auto st = allocatePixelBuffer(orientedW, orientedH, PixelBufferFormat::RGBA8, buf);
        if (st != RenderStatus::Ok) return st;
        incrementDisplayImageDecodeCount();
        rawlab::decodeTiff8(path, info, static_cast<uint8_t*>(buf.data), buf.strideBytes,
                            kMaxDisplayPixels, kMaxTiff16Budget);
        if (!info.iccProfile.empty()) {
            const auto iccSt = convertRgba8ToSrgbStatus(
                static_cast<uint8_t*>(buf.data), orientedW, orientedH, buf.strideBytes,
                info.iccProfile.data(), info.iccProfile.size());
            if (iccSt != RenderStatus::Ok) return iccSt;
        }
        out.buffer = std::move(buf);
        out.orientedSourceWidth = orientedW;
        out.orientedSourceHeight = orientedH;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& error) {
        return mapTiffException(error);
    }
}

RenderStatus decodeHeifPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out, bool* gainMap) {
    try {
        incrementDisplayImageDecodeCount();
        auto decoded = sony2fuji::hdr::decodeSDRHEIFFile(path, gainMap);
        const bool sixteenBit = decoded.bitsPerComponent == 16;
        const size_t pixelBytes = sixteenBit ? 8u : 4u;
        if (decoded.width == 0 || decoded.height == 0 ||
            decoded.width > std::numeric_limits<uint32_t>::max() / pixelBytes ||
            static_cast<uint64_t>(decoded.width) > kMaxDisplayPixels / decoded.height) {
            return RenderStatus::Unsupported;
        }
        const size_t pixelCount = static_cast<size_t>(decoded.width) * decoded.height;
        const size_t expectedBytes = pixelCount * pixelBytes;
        if (decoded.pixels.size() != expectedBytes) return RenderStatus::ProcessingError;

        OwnedPixelBuffer full;
        if (sixteenBit && !isPreview) {
            const auto st = allocatePixelBuffer(decoded.width, decoded.height, PixelBufferFormat::RGBA16, full);
            if (st != RenderStatus::Ok) return st;
            std::memcpy(full.data, decoded.pixels.data(), expectedBytes);
        } else {
            const auto st = allocatePixelBuffer(decoded.width, decoded.height, PixelBufferFormat::RGBA8, full);
            if (st != RenderStatus::Ok) return st;
            if (sixteenBit) {
                auto* dst = static_cast<uint8_t*>(full.data);
                const uint8_t* src = decoded.pixels.data();
                for (size_t i = 0; i < pixelCount * 4u; ++i) {
                    const uint32_t v = uint32_t(src[i * 2u]) | (uint32_t(src[i * 2u + 1u]) << 8);
                    dst[i] = static_cast<uint8_t>((v * 255u + 32767u) / 65535u);
                }
            } else {
                std::memcpy(full.data, decoded.pixels.data(), expectedBytes);
            }
        }
        std::vector<uint8_t>().swap(decoded.pixels);

        if (isPreview) {
            uint32_t dstW = decoded.width, dstH = decoded.height;
            previewTargetSize(decoded.width, decoded.height, previewEdge, dstW, dstH);
            if (dstW != decoded.width || dstH != decoded.height) {
                OwnedPixelBuffer scaled;
                const auto scaleSt = downsampleRgba8(full, dstW, dstH, scaled);
                if (scaleSt != RenderStatus::Ok) return scaleSt;
                full = std::move(scaled);
            }
        }
        out.buffer = std::move(full);
        out.orientedSourceWidth = decoded.width;
        out.orientedSourceHeight = decoded.height;
        return RenderStatus::Ok;
    } catch (const sony2fuji::hdr::Error& error) {
        return error.status;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

}

namespace sony2fuji {

uint64_t displayImageDecodeCount() {
    return portable_raster::gDisplayImageDecodeCount.load(std::memory_order_relaxed);
}

void resetDisplayImageDecodeCount() {
    portable_raster::gDisplayImageDecodeCount.store(0, std::memory_order_relaxed);
}

RenderStatus loadDisplayImage(const char* path, OwnedPixelBuffer& output) {
    return portable_raster::loadDisplayPortable(path, false, 0, output, nullptr, nullptr, nullptr);
}

RenderStatus loadDisplayPreview(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth,
                                uint32_t* orientedSourceHeight) {
    return portable_raster::loadDisplayPortable(
        path, true, edge, output, orientedSourceWidth, orientedSourceHeight, nullptr);
}

RenderStatus loadDisplaySdrBase(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth,
                                uint32_t* orientedSourceHeight,
                                bool& hasGainMap) {
    return portable_raster::loadDisplayPortable(
        path, edge > 0, edge, output, orientedSourceWidth, orientedSourceHeight, &hasGainMap);
}

}
