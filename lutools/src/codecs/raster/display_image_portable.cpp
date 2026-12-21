#include "codecs/raster/display_image.h"
#include "codecs/raster/display_image_portable_internal.h"
#include "codecs/raster/file_detect.h"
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
                                     uint32_t* orientedSourceHeight) {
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
            status = decodeJpegPortable(path, isPreview, previewEdge, result);
            break;
        case SONY2FUJI_FILE_CONTAINER_PNG:
            status = decodePngPortable(path, isPreview, previewEdge, result);
            break;
        case SONY2FUJI_FILE_CONTAINER_TIFF:
            status = decodeTiffPortable(path, isPreview, previewEdge, result);
            break;
        case SONY2FUJI_FILE_CONTAINER_HEIF:
            status = decodeHeifPortable(path, isPreview, previewEdge, result);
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

RenderStatus parseExifOrientation(const uint8_t* data, size_t size,
                                  uint32_t& outOrientation, bool& outSpecified) noexcept {
    outOrientation = 1;
    outSpecified = false;
    tiff::Reader reader(data, size);
    uint32_t ifdOffset = 0;
    tiff::Directory dir{};
    if (!reader.header(ifdOffset) || !reader.directory(ifdOffset, dir)) {
        return RenderStatus::Unsupported;
    }
    bool foundOrientation = false;
    bool invalidOrientation = false;
    if (!reader.entries(dir, [&](const tiff::Entry& entry) {
        if (entry.tag != 274) return true;
        foundOrientation = true;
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
        if (value != 0) {
            outOrientation = static_cast<uint32_t>(value);
            outSpecified = true;
        }
        return false;
    })) {
        if (invalidOrientation || !foundOrientation) return RenderStatus::Unsupported;
    }
    return RenderStatus::Ok;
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
    if (!profile) return {};
    cmsUInt32Number size = 0;
    bool ok = cmsSaveProfileToMem(profile, nullptr, &size) != 0 && size > 0;
    std::vector<uint8_t> bytes(ok ? size : 0);
    if (ok) ok = cmsSaveProfileToMem(profile, bytes.data(), &size) != 0;
    cmsCloseProfile(profile);
    if (!ok) return {};
    bytes.resize(size);
    return bytes;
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
        const auto info = rawlab::inspectTiff(path, kMaxDisplayPixels, kMaxDisplayPixels);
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
                                         kMaxDisplayPixels, kMaxDisplayPixels);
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
            auto pixels = rawlab::decodeTiff16(path, info, kMaxDisplayPixels, kMaxDisplayPixels);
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
                            kMaxDisplayPixels, kMaxDisplayPixels);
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
                                PortableDecodeResult& out) {
    try {
        incrementDisplayImageDecodeCount();
        auto decoded = sony2fuji::hdr::decodeSDRHEIFFile(path);
        if (decoded.width == 0 || decoded.height == 0 ||
            decoded.width > std::numeric_limits<uint32_t>::max() / 4u ||
            static_cast<uint64_t>(decoded.width) > kMaxDisplayPixels / decoded.height) {
            return RenderStatus::Unsupported;
        }
        const size_t expectedBytes = static_cast<size_t>(decoded.width) * decoded.height * 4u;
        if (decoded.pixels.size() != expectedBytes) return RenderStatus::ProcessingError;

        OwnedPixelBuffer full;
        const auto st = allocatePixelBuffer(decoded.width, decoded.height, PixelBufferFormat::RGBA8, full);
        if (st != RenderStatus::Ok) return st;
        std::memcpy(full.data, decoded.pixels.data(), expectedBytes);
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
    try {
        return portable_raster::loadDisplayPortableImpl(path, false, 0, output, nullptr, nullptr);
    } catch (const std::bad_alloc&) {
        output.reset();
        return RenderStatus::OutOfMemory;
    } catch (...) {
        output.reset();
        return RenderStatus::ProcessingError;
    }
}

RenderStatus loadDisplayPreview(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth,
                                uint32_t* orientedSourceHeight) {
    try {
        return portable_raster::loadDisplayPortableImpl(
            path, true, edge, output, orientedSourceWidth, orientedSourceHeight);
    } catch (const std::bad_alloc&) {
        if (orientedSourceWidth) *orientedSourceWidth = 0;
        if (orientedSourceHeight) *orientedSourceHeight = 0;
        output.reset();
        return RenderStatus::OutOfMemory;
    } catch (...) {
        if (orientedSourceWidth) *orientedSourceWidth = 0;
        if (orientedSourceHeight) *orientedSourceHeight = 0;
        output.reset();
        return RenderStatus::ProcessingError;
    }
}

}
