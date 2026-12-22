#pragma once

#if __has_include("codecs/raster/tiff_ifd.h")
#include "codecs/raster/tiff_ifd.h"
#else
#include "tiff_ifd.h"
#endif

#if __has_include("sony2fuji/pixel_limits.h")
#include "sony2fuji/pixel_limits.h"
#else
#include "../../../include/sony2fuji/pixel_limits.h"
#endif

#include <tiffio.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace rawlab {

struct Tiff16Deleter {
    void operator()(uint16_t* pixels) const noexcept { std::free(pixels); }
};
using Tiff16Pixels = std::unique_ptr<uint16_t, Tiff16Deleter>;

struct TiffRasterInfo {
    int width = 0;
    int height = 0;
    int orientedWidth = 0;
    int orientedHeight = 0;
    int bitDepth = 0;
    int samplesPerPixel = 0;
    int planarConfig = 1;
    int orientation = 1;
    std::vector<uint8_t> iccProfile;
};

inline constexpr uint64_t kMaxTiffPixels = sony2fuji::kMaxMobileRasterPixels;
inline constexpr uint64_t kMaxTiff16Pixels = 32000000ULL;
inline constexpr const char* kTiff16TooLargeMessage = "16-bit TIFF exceeds the 32 MP decode limit";

namespace tiff_detail {

inline constexpr size_t kMaxMetadataChunkBytes = 32u * 1024u * 1024u;
inline constexpr size_t kMaxIccBytes = 16u * 1024u * 1024u;
inline constexpr size_t kMinIccBytes = 128u;
inline constexpr uint64_t kMaxTileSide = static_cast<uint64_t>(sony2fuji::kMaxTiffSide);
inline constexpr uint64_t kMaxTilePixels = 16ULL * 1024ULL * 1024ULL;
inline constexpr uint64_t kMaxTileBuffersBytes = 256ULL * 1024ULL * 1024ULL;
inline constexpr uint64_t kMaxStripBuffersBytes = 512ULL * 1024ULL * 1024ULL;

struct ValidatedTileLayout {
    uint32_t tileW = 0;
    uint32_t tileH = 0;
    tmsize_t tileSize = 0;
    tmsize_t tileRowBytes = 0;
};

inline ValidatedTileLayout readValidatedTileLayout(
    TIFF* tif, int planes, size_t samplesPerPlane, size_t bytesPerSample) {
    uint32_t tileW = 0, tileH = 0;
    if (!TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tileW) ||
        !TIFFGetField(tif, TIFFTAG_TILELENGTH, &tileH) ||
        tileW == 0 || tileH == 0 ||
        static_cast<uint64_t>(tileW) > kMaxTileSide ||
        static_cast<uint64_t>(tileH) > kMaxTileSide ||
        static_cast<uint64_t>(tileW) * static_cast<uint64_t>(tileH) > kMaxTilePixels) {
        throw std::runtime_error("Invalid TIFF tile dimensions");
    }
    const tmsize_t tileSize = TIFFTileSize(tif);
    const tmsize_t tileRowBytes = TIFFTileRowSize(tif);
    const uint64_t minRowBytes = static_cast<uint64_t>(tileW) * samplesPerPlane * bytesPerSample;
    if (tileSize <= 0 || tileRowBytes <= 0 ||
        static_cast<uint64_t>(tileRowBytes) < minRowBytes ||
        static_cast<uint64_t>(tileSize) > kMaxTileBuffersBytes / static_cast<uint64_t>(planes)) {
        throw std::runtime_error("Invalid TIFF tile size");
    }
    return ValidatedTileLayout{tileW, tileH, tileSize, tileRowBytes};
}

struct ValidatedStripLayout {
    int rowsPerStrip = 0;
    tmsize_t stripSize = 0;
    tmsize_t scanlineBytes = 0;
};

inline ValidatedStripLayout readValidatedStripLayout(
    TIFF* tif, int imageWidth, int imageHeight, int planes, size_t samplesPerPlane, size_t bytesPerSample) {
    uint32_t rawRowsPerStrip = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rawRowsPerStrip);
    const int rowsPerStrip = (rawRowsPerStrip == 0 || rawRowsPerStrip > static_cast<uint32_t>(imageHeight))
        ? imageHeight : static_cast<int>(rawRowsPerStrip);
    const tmsize_t stripSize = TIFFStripSize(tif);
    const tmsize_t scanlineBytes = TIFFScanlineSize(tif);
    const uint64_t minScanlineBytes = static_cast<uint64_t>(imageWidth) * samplesPerPlane * bytesPerSample;
    if (stripSize <= 0 || scanlineBytes <= 0 ||
        static_cast<uint64_t>(scanlineBytes) < minScanlineBytes ||
        static_cast<uint64_t>(stripSize) > kMaxStripBuffersBytes / static_cast<uint64_t>(planes)) {
        throw std::runtime_error("Invalid TIFF strip size");
    }
    return ValidatedStripLayout{rowsPerStrip, stripSize, scanlineBytes};
}

inline std::unique_ptr<TIFF, decltype(&TIFFClose)> openLibTiff(const char* path) {
    std::unique_ptr<TIFFOpenOptions, decltype(&TIFFOpenOptionsFree)> options(
        TIFFOpenOptionsAlloc(), TIFFOpenOptionsFree);
    if (!options) throw std::bad_alloc();
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(options.get(), 256 * 1024 * 1024);
    const auto ignoreDiagnostic = [](TIFF*, void*, const char*, const char*, va_list) { return 1; };
    TIFFOpenOptionsSetErrorHandlerExtR(options.get(), ignoreDiagnostic, nullptr);
    TIFFOpenOptionsSetWarningHandlerExtR(options.get(), ignoreDiagnostic, nullptr);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(
        TIFFOpenExt(path, "rm", options.get()), TIFFClose);
    if (!tif) throw std::runtime_error("Unable to open TIFF");
    return tif;
}

inline bool containsInsensitive(const uint8_t* data, size_t size, const char* needle) noexcept {
    const size_t len = std::strlen(needle);
    if (len == 0 || size < len) return false;
    for (size_t i = 0; i + len <= size; ++i) {
        bool match = true;
        for (size_t j = 0; j < len; ++j) {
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

inline bool hasGainMapMarker(const uint8_t* data, size_t size) noexcept {
    return containsInsensitive(data, size, "gainmap") ||
        containsInsensitive(data, size, "hdrgm") ||
        containsInsensitive(data, size, "hdrgainmap");
}

inline sony2fuji::tiff::Payload entryPayload(
    const sony2fuji::tiff::Reader& reader, const sony2fuji::tiff::Entry& entry) {
    if (entry.type == 0 || entry.type > 13)
        throw std::runtime_error("Unsupported TIFF field type");
    sony2fuji::tiff::Payload payload{};
    if (!reader.payload(entry, payload))
        throw std::runtime_error("Invalid TIFF field payload");
    return payload;
}

inline std::vector<uint8_t> readBytes(
    const sony2fuji::tiff::Reader& reader, const sony2fuji::tiff::Payload& payload, size_t limit) {
    if (payload.size > limit) throw std::runtime_error("TIFF metadata exceeds limit");
    std::vector<uint8_t> out(payload.size);
    if (!out.empty() && !reader.read(payload.offset, out.data(), out.size()))
        throw std::runtime_error("Truncated TIFF metadata");
    return out;
}

inline std::vector<uint32_t> readUnsignedValues(
    const sony2fuji::tiff::Reader& reader, const sony2fuji::tiff::Entry& entry,
    const sony2fuji::tiff::Payload& payload, bool allowIfdType = false) {
    if (entry.type != 3 && entry.type != 4 && !(allowIfdType && entry.type == 13))
        throw std::runtime_error("Unsupported TIFF numeric field type");
    if (payload.size > 4096)
        throw std::runtime_error("TIFF numeric field is too large");
    std::vector<uint32_t> values;
    values.reserve(entry.count);
    for (uint32_t i = 0; i < entry.count; ++i) {
        uint64_t value = 0;
        if (!reader.integer(payload.offset + static_cast<size_t>(i) * payload.width, payload.width, value))
            throw std::runtime_error("Truncated TIFF numeric field");
        values.push_back(static_cast<uint32_t>(value));
    }
    return values;
}

inline bool entryHasNoPageMarker(
    const sony2fuji::tiff::Reader& reader, const sony2fuji::tiff::Entry& entry,
    const sony2fuji::tiff::Payload& payload) {
    if (entry.tag == 297) return false;
    if (entry.tag != 254 && entry.tag != 255) return true;
    if (entry.count != 1 || entry.type != (entry.tag == 254 ? 4 : 3)) return false;
    const auto values = readUnsignedValues(reader, entry, payload);
    return entry.tag == 254 ? (values[0] & 2u) == 0u : values[0] != 3u;
}

inline void mapOrientedCoords(
    int x, int y, int width, int height, int orientation, int& dx, int& dy) noexcept {
    dx = x;
    dy = y;
    switch (orientation) {
        case 2: dx = width - 1 - x; break;
        case 3: dx = width - 1 - x; dy = height - 1 - y; break;
        case 4: dy = height - 1 - y; break;
        case 5: dx = y; dy = x; break;
        case 6: dx = height - 1 - y; dy = x; break;
        case 7: dx = height - 1 - y; dy = width - 1 - x; break;
        case 8: dx = y; dy = width - 1 - x; break;
        default: break;
    }
}

inline void unmapOrientedCoords(
    int ox, int oy, int width, int height, int orientation, int& sx, int& sy) noexcept {
    sx = ox;
    sy = oy;
    switch (orientation) {
        case 2: sx = width - 1 - ox; break;
        case 3: sx = width - 1 - ox; sy = height - 1 - oy; break;
        case 4: sy = height - 1 - oy; break;
        case 5: sx = oy; sy = ox; break;
        case 6: sx = oy; sy = height - 1 - ox; break;
        case 7: sx = width - 1 - oy; sy = height - 1 - ox; break;
        case 8: sx = width - 1 - oy; sy = ox; break;
        default: break;
    }
}

inline uint16_t readHostU16(const uint8_t* ptr) noexcept {
    uint16_t value = 0;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

inline void extractPixel8(
    const std::array<std::vector<uint8_t>, 4>& bufs, int planes, int samplesPerPixel,
    size_t rowBytes, int row, int col, uint8_t& r, uint8_t& g, uint8_t& b) {
    uint8_t a = 255;
    if (planes == 1) {
        const uint8_t* px = bufs[0].data() + static_cast<size_t>(row) * rowBytes + static_cast<size_t>(col) * static_cast<size_t>(samplesPerPixel);
        r = px[0]; g = px[1]; b = px[2];
        if (samplesPerPixel == 4) a = px[3];
    } else {
        const size_t idx = static_cast<size_t>(row) * rowBytes + static_cast<size_t>(col);
        r = bufs[0][idx]; g = bufs[1][idx]; b = bufs[2][idx];
        if (samplesPerPixel == 4) a = bufs[3][idx];
    }
    if (samplesPerPixel == 4 && a != 255) throw std::runtime_error("Transparent TIFF is not supported");
}

inline void extractPixel16(
    const std::array<std::vector<uint8_t>, 4>& bufs, int planes, int samplesPerPixel,
    size_t rowBytes, int row, int col, uint16_t& r, uint16_t& g, uint16_t& b) {
    uint16_t a = 65535;
    if (planes == 1) {
        const uint8_t* px = bufs[0].data() + static_cast<size_t>(row) * rowBytes + static_cast<size_t>(col) * static_cast<size_t>(samplesPerPixel) * 2u;
        r = readHostU16(px); g = readHostU16(px + 2); b = readHostU16(px + 4);
        if (samplesPerPixel == 4) a = readHostU16(px + 6);
    } else {
        const size_t off = static_cast<size_t>(row) * rowBytes + static_cast<size_t>(col) * 2u;
        r = readHostU16(bufs[0].data() + off); g = readHostU16(bufs[1].data() + off); b = readHostU16(bufs[2].data() + off);
        if (samplesPerPixel == 4) a = readHostU16(bufs[3].data() + off);
    }
    if (samplesPerPixel == 4 && a != 65535) throw std::runtime_error("Transparent TIFF is not supported");
}

inline void validateInfoForDecode(const TiffRasterInfo& info, int expectedBitDepth, uint64_t maxPixels = kMaxTiffPixels, uint64_t max16Pixels = kMaxTiff16Pixels) {
    if (info.width <= 0 || info.height <= 0 ||
        info.orientedWidth <= 0 || info.orientedHeight <= 0 ||
        uint64_t(info.width) * uint64_t(info.height) > maxPixels ||
        (expectedBitDepth != 0 && info.bitDepth != expectedBitDepth) ||
        (info.bitDepth != 8 && info.bitDepth != 16) ||
        (info.bitDepth == 16 && uint64_t(info.width) * uint64_t(info.height) > max16Pixels) ||
        (info.samplesPerPixel != 3 && info.samplesPerPixel != 4) ||
        (info.planarConfig != 1 && info.planarConfig != 2) ||
        info.orientation < 1 || info.orientation > 8) {
        throw std::invalid_argument("Invalid TIFF raster info");
    }
    const int expectedOw = info.orientation >= 5 ? info.height : info.width;
    const int expectedOh = info.orientation >= 5 ? info.width : info.height;
    if (info.orientedWidth != expectedOw || info.orientedHeight != expectedOh)
        throw std::invalid_argument("Mismatched oriented TIFF dimensions");
}

inline void verifyRowOpaque(
    const std::array<std::vector<uint8_t>, 4>& bufs, int planes, int samplesPerPixel,
    int bitDepth, size_t rowBytes, int row, int validWidth) {
    if (samplesPerPixel != 4) return;
    if (bitDepth == 8) {
        for (int c = 0; c < validWidth; ++c) {
            const uint8_t a = planes == 1
                ? bufs[0][static_cast<size_t>(row) * rowBytes + static_cast<size_t>(c) * 4u + 3u]
                : bufs[3][static_cast<size_t>(row) * rowBytes + static_cast<size_t>(c)];
            if (a != 255) throw std::runtime_error("Transparent TIFF is not supported");
        }
    } else {
        for (int c = 0; c < validWidth; ++c) {
            const uint8_t* ptr = planes == 1
                ? (bufs[0].data() + static_cast<size_t>(row) * rowBytes + static_cast<size_t>(c) * 8u + 6u)
                : (bufs[3].data() + static_cast<size_t>(row) * rowBytes + static_cast<size_t>(c) * 2u);
            if (readHostU16(ptr) != 65535)
                throw std::runtime_error("Transparent TIFF is not supported");
        }
    }
}

template <class PixelWriter>
inline void decodeFull(const char* path, const TiffRasterInfo& info, size_t bytesPerSample, PixelWriter&& writePixel) {
    auto tif = openLibTiff(path);
    const int planes = info.planarConfig == PLANARCONFIG_SEPARATE ? info.samplesPerPixel : 1;
    const size_t samplesPerPlane = info.planarConfig == PLANARCONFIG_SEPARATE ? 1u : static_cast<size_t>(info.samplesPerPixel);
    std::array<std::vector<uint8_t>, 4> bufs;

    if (TIFFIsTiled(tif.get())) {
        const auto tile = readValidatedTileLayout(tif.get(), planes, samplesPerPlane, bytesPerSample);
        for (int p = 0; p < planes; ++p) bufs[p].resize(static_cast<size_t>(tile.tileSize));
        for (uint64_t ty = 0; ty < static_cast<uint64_t>(info.height); ty += tile.tileH) {
            const int validH = static_cast<int>(
                std::min<uint64_t>(tile.tileH, static_cast<uint64_t>(info.height) - ty));
            for (uint64_t tx = 0; tx < static_cast<uint64_t>(info.width); tx += tile.tileW) {
                const int validW = static_cast<int>(
                    std::min<uint64_t>(tile.tileW, static_cast<uint64_t>(info.width) - tx));
                for (int p = 0; p < planes; ++p) {
                    const ttile_t tileIdx = TIFFComputeTile(
                        tif.get(), static_cast<uint32_t>(tx), static_cast<uint32_t>(ty), 0, static_cast<uint16_t>(p));
                    if (TIFFReadEncodedTile(tif.get(), tileIdx, bufs[p].data(), tile.tileSize) < tile.tileSize)
                        throw std::runtime_error("Truncated TIFF tile");
                }
                for (int ry = 0; ry < validH; ++ry) {
                    const int y = static_cast<int>(ty) + ry;
                    for (int rx = 0; rx < validW; ++rx) {
                        int dx = 0, dy = 0;
                        mapOrientedCoords(static_cast<int>(tx) + rx, y, info.width, info.height, info.orientation, dx, dy);
                        writePixel(bufs, planes, static_cast<size_t>(tile.tileRowBytes), ry, rx, dx, dy);
                    }
                }
            }
        }
        return;
    }

    const auto strip = readValidatedStripLayout(
        tif.get(), info.width, info.height, planes, samplesPerPlane, bytesPerSample);
    for (int p = 0; p < planes; ++p) bufs[p].resize(static_cast<size_t>(strip.stripSize));

    for (int y0 = 0; y0 < info.height; y0 += strip.rowsPerStrip) {
        const int rowsInStrip = std::min<int>(strip.rowsPerStrip, info.height - y0);
        const size_t expectedBytes = static_cast<size_t>(rowsInStrip) * static_cast<size_t>(strip.scanlineBytes);
        for (int p = 0; p < planes; ++p) {
            const tstrip_t stripIdx = TIFFComputeStrip(tif.get(), static_cast<uint32_t>(y0), static_cast<uint16_t>(p));
            if (TIFFReadEncodedStrip(tif.get(), stripIdx, bufs[p].data(), strip.stripSize) < static_cast<tmsize_t>(expectedBytes))
                throw std::runtime_error("Truncated TIFF strip");
        }
        for (int r = 0; r < rowsInStrip; ++r) {
            const int y = y0 + r;
            for (int x = 0; x < info.width; ++x) {
                int dx = 0, dy = 0;
                mapOrientedCoords(x, y, info.width, info.height, info.orientation, dx, dy);
                writePixel(bufs, planes, static_cast<size_t>(strip.scanlineBytes), r, x, dx, dy);
            }
        }
    }
}

}

inline TiffRasterInfo inspectTiff(const char* path, uint64_t maxPixels = kMaxTiffPixels, uint64_t max16Pixels = kMaxTiff16Pixels) {
    if (!path || !*path) throw std::invalid_argument("Missing TIFF path");
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Unable to open TIFF");
    file.seekg(0, std::ios::end);
    const auto endPos = file.tellg();
    if (endPos <= 0) throw std::runtime_error("Truncated TIFF");
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    if (fileSize > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
        throw std::runtime_error("TIFF file is too large");
    file.seekg(0, std::ios::beg);

    sony2fuji::tiff::Reader reader(file, static_cast<size_t>(fileSize));
    uint32_t ifdOffset = 0;
    if (!reader.header(ifdOffset)) {
        if (reader.magic() == 43) throw std::runtime_error("BigTIFF is not supported");
        throw std::runtime_error("Invalid TIFF header");
    }

    sony2fuji::tiff::Traversal traversal;
    sony2fuji::tiff::Directory dir{};
    if (!traversal.open(reader, ifdOffset, 0, dir) || dir.count == 0)
        throw std::runtime_error("Invalid TIFF directory");

    TiffRasterInfo info{};
    bool hasWidth = false, hasHeight = false, hasPhotometric = false, hasOrientation = false;
    bool hasExtraSamples = false, hasSampleFormat = false, hasExifIfd = false, sigmaWriter = false;
    bool noPageMarker = true, nonIccColorMetadata = false;
    uint64_t width = 0, height = 0;
    uint32_t samplesPerPixel = 1, exifIfdOffset = 0;
    size_t metadataBytes = 0;
    std::vector<uint32_t> bitsPerSample, extraSamples, sampleFormats;

    if (!reader.entries(dir, [&](const sony2fuji::tiff::Entry& entry) {
        if (entry.tag == 50706) throw std::runtime_error("DNG requires RAW development");
        const auto payload = tiff_detail::entryPayload(reader, entry);
        if (!tiff_detail::entryHasNoPageMarker(reader, entry, payload)) {
            noPageMarker = false;
            return true;
        }
        switch (entry.tag) {
            case 256:
            case 257: {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values.size() != 1 || values[0] == 0 || values[0] > static_cast<uint32_t>(std::numeric_limits<int>::max()))
                    throw std::runtime_error("Invalid TIFF dimensions");
                if (entry.tag == 256) { hasWidth = true; width = values[0]; }
                else { hasHeight = true; height = values[0]; }
                break;
            }
            case 258: {
                bitsPerSample = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (bitsPerSample.empty() || (bitsPerSample[0] != 8 && bitsPerSample[0] != 16))
                    throw std::runtime_error("TIFF must be 8-bit or 16-bit RGB");
                for (const uint32_t v : bitsPerSample)
                    if (v != bitsPerSample[0]) throw std::runtime_error("TIFF must be 8-bit or 16-bit RGB");
                break;
            }
            case 262: {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values.size() != 1 || values[0] != 2) throw std::runtime_error("TIFF must be RGB");
                hasPhotometric = true;
                break;
            }
            case 270:
            case 700: {
                if (payload.size > tiff_detail::kMaxMetadataChunkBytes - metadataBytes)
                    throw std::runtime_error("TIFF metadata exceeds limit");
                metadataBytes += payload.size;
                const auto data = tiff_detail::readBytes(reader, payload, tiff_detail::kMaxMetadataChunkBytes);
                if (tiff_detail::hasGainMapMarker(data.data(), data.size()))
                    throw std::runtime_error("HDR gain maps are not supported");
                break;
            }
            case 274: {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values.size() != 1 || values[0] < 1 || values[0] > 8)
                    throw std::runtime_error("Unsupported TIFF orientation");
                info.orientation = static_cast<int>(values[0]);
                hasOrientation = true;
                break;
            }
            case 277: {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values.size() != 1) throw std::runtime_error("Invalid TIFF samples per pixel");
                samplesPerPixel = values[0];
                break;
            }
            case 284: {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values.size() != 1 || (values[0] != 1 && values[0] != 2))
                    throw std::runtime_error("Unsupported TIFF planar configuration");
                info.planarConfig = static_cast<int>(values[0]);
                break;
            }
            case 305: {
                if (entry.type == 2 && payload.size <= tiff_detail::kMaxMetadataChunkBytes - metadataBytes) {
                    metadataBytes += payload.size;
                    const auto sw = tiff_detail::readBytes(reader, payload, tiff_detail::kMaxMetadataChunkBytes);
                    sigmaWriter = sw.size() >= 16 && std::memcmp(sw.data(), "SIGMA Photo Pro ", 16) == 0;
                }
                break;
            }
            case 338: {
                hasExtraSamples = true;
                extraSamples = tiff_detail::readUnsignedValues(reader, entry, payload);
                break;
            }
            case 339: {
                hasSampleFormat = true;
                sampleFormats = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (sampleFormats.empty()) throw std::runtime_error("Unsupported TIFF sample format");
                for (const uint32_t v : sampleFormats)
                    if (v != 1) throw std::runtime_error("Unsupported TIFF sample format");
                break;
            }
            case 34665: {
                if ((entry.type == 4 || entry.type == 13) && entry.count == 1) {
                    exifIfdOffset = tiff_detail::readUnsignedValues(reader, entry, payload, true)[0];
                    hasExifIfd = true;
                }
                break;
            }
            case 34675: {
                if ((entry.type != 7 && entry.type != 1) || payload.size < tiff_detail::kMinIccBytes ||
                    payload.size > tiff_detail::kMaxIccBytes || payload.size > tiff_detail::kMaxMetadataChunkBytes - metadataBytes) {
                    throw std::runtime_error("Invalid TIFF ICC profile");
                }
                metadataBytes += payload.size;
                info.iccProfile = tiff_detail::readBytes(reader, payload, tiff_detail::kMaxIccBytes);
                break;
            }
            case 301: case 318: case 319: case 529: case 531: case 532:
                nonIccColorMetadata = true;
                break;
            default:
                break;
        }
        return true;
    })) {
        throw std::runtime_error("Invalid TIFF directory entries");
    }

    if (!noPageMarker) throw std::runtime_error("Multi-page TIFF is not supported");
    if (!hasWidth || !hasHeight) throw std::runtime_error("Missing TIFF dimensions");
    const uint64_t totalPixels = width * height;
    if (totalPixels > maxPixels) throw std::runtime_error("Image is too large");
    if (!hasPhotometric) throw std::runtime_error("TIFF must be RGB");
    if (samplesPerPixel != 3 && samplesPerPixel != 4) throw std::runtime_error("TIFF must be RGB or RGBA");
    if (bitsPerSample.empty() || (bitsPerSample.size() != 1 && bitsPerSample.size() != samplesPerPixel))
        throw std::runtime_error("TIFF must be 8-bit or 16-bit RGB");
    info.bitDepth = static_cast<int>(bitsPerSample[0]);
    if (info.bitDepth == 16 && totalPixels > max16Pixels) throw std::runtime_error(kTiff16TooLargeMessage);
    if (samplesPerPixel == 3 && hasExtraSamples) throw std::runtime_error("Unsupported TIFF extra samples");
    if (samplesPerPixel == 4 && hasExtraSamples && (extraSamples.size() != 1 || extraSamples[0] > 2))
        throw std::runtime_error("Unsupported TIFF extra samples");
    if (hasSampleFormat && sampleFormats.size() != 1 && sampleFormats.size() != samplesPerPixel)
        throw std::runtime_error("Unsupported TIFF sample format");
    if (nonIccColorMetadata && info.iccProfile.empty())
        throw std::runtime_error("Image color space is not supported");

    if (!hasOrientation && hasExifIfd && exifIfdOffset != 0) {
        sony2fuji::tiff::Directory exifDir{};
        if (traversal.open(reader, exifIfdOffset, 1, exifDir)) {
            reader.entries(exifDir, [&](const sony2fuji::tiff::Entry& entry) {
                if (entry.tag == 274 && (entry.type == 3 || entry.type == 4) && entry.count == 1) {
                    sony2fuji::tiff::Payload payload{};
                    uint64_t val = 0;
                    if (reader.payload(entry, payload) &&
                        reader.integer(payload.offset, payload.width, val) &&
                        val >= 1 && val <= 8) {
                        info.orientation = static_cast<int>(val);
                    }
                }
                return true;
            });
        }
    }

    uint32_t nextIfd = dir.next;
    size_t secondaryCount = 0;
    while (nextIfd != 0) {
        if (++secondaryCount > 8)
            throw std::runtime_error("Multi-page TIFF is not supported");
        sony2fuji::tiff::Directory subDir{};
        if (!traversal.open(reader, nextIfd, 0, subDir) || subDir.count == 0)
            throw std::runtime_error("Multi-page TIFF is not supported");
        bool subNoPageMarker = true;
        bool reducedImage = false;
        uint64_t subWidth = 0;
        uint64_t subHeight = 0;
        bool subDepth8 = false;
        if (!reader.entries(subDir, [&](const sony2fuji::tiff::Entry& entry) {
            const auto payload = tiff_detail::entryPayload(reader, entry);
            if (!tiff_detail::entryHasNoPageMarker(reader, entry, payload)) {
                subNoPageMarker = false;
                return false;
            }
            if (entry.tag == 254 && entry.type == 4 && entry.count == 1) {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if ((values[0] & 1u) != 0u) reducedImage = true;
            } else if (entry.tag == 255 && entry.type == 3 && entry.count == 1) {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (values[0] == 2u) reducedImage = true;
            } else if ((entry.tag == 256 || entry.tag == 257) &&
                       (entry.type == 3 || entry.type == 4) && entry.count == 1) {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (entry.tag == 256) subWidth = values[0];
                else subHeight = values[0];
            } else if (entry.tag == 258 && (entry.type == 3 || entry.type == 4) && entry.count >= 1) {
                const auto values = tiff_detail::readUnsignedValues(reader, entry, payload);
                if (!values.empty() && std::all_of(values.begin(), values.end(),
                        [](uint32_t v) { return v == 8; })) {
                    subDepth8 = true;
                }
            }
            return true;
        }) || !subNoPageMarker) {
            throw std::runtime_error("Multi-page TIFF is not supported");
        }
        if (!reducedImage) {
            const auto aspectDiff = static_cast<int64_t>(width * subHeight) -
                static_cast<int64_t>(height * subWidth);
            const bool isSigmaPreview = secondaryCount == 1 && subDir.next == 0 &&
                info.bitDepth == 16 && sigmaWriter && subDepth8 &&
                subWidth > 0 && subHeight > 0 && subWidth < width && subHeight < height &&
                std::max(subWidth, subHeight) == 160 &&
                std::abs(aspectDiff) <= static_cast<int64_t>(std::max(width, height));
            if (!isSigmaPreview)
                throw std::runtime_error("Multi-page TIFF is not supported");
        }
        nextIfd = subDir.next;
    }

    info.width = static_cast<int>(width);
    info.height = static_cast<int>(height);
    info.samplesPerPixel = static_cast<int>(samplesPerPixel);
    info.orientedWidth = info.orientation >= 5 ? info.height : info.width;
    info.orientedHeight = info.orientation >= 5 ? info.width : info.height;

    auto tif = tiff_detail::openLibTiff(path);
    uint16_t compression = COMPRESSION_NONE;
    TIFFGetFieldDefaulted(tif.get(), TIFFTAG_COMPRESSION, &compression);
    if (!TIFFIsCODECConfigured(compression))
        throw std::runtime_error("Unsupported TIFF compression");
    uint32_t lw = 0, lh = 0;
    if (!TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &lw) ||
        !TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &lh) ||
        lw != static_cast<uint32_t>(info.width) ||
        lh != static_cast<uint32_t>(info.height)) {
        throw std::runtime_error("Invalid TIFF dimensions");
    }
    const int planes = info.planarConfig == PLANARCONFIG_SEPARATE ? info.samplesPerPixel : 1;
    const size_t samplesPerPlane = info.planarConfig == PLANARCONFIG_SEPARATE ? 1u : static_cast<size_t>(info.samplesPerPixel);
    const size_t bytesPerSample = info.bitDepth == 16 ? 2u : 1u;
    if (TIFFIsTiled(tif.get())) {
        (void)tiff_detail::readValidatedTileLayout(tif.get(), planes, samplesPerPlane, bytesPerSample);
    } else {
        (void)tiff_detail::readValidatedStripLayout(
            tif.get(), info.width, info.height, planes, samplesPerPlane, bytesPerSample);
    }

    return info;
}

inline void decodeTiff8(
    const char* path, const TiffRasterInfo& info, uint8_t* dstRgba8, size_t dstStrideBytes, uint64_t maxPixels = kMaxTiffPixels, uint64_t max16Pixels = kMaxTiff16Pixels) {
    if (!path || !*path || !dstRgba8)
        throw std::invalid_argument("Invalid TIFF decode destination");
    tiff_detail::validateInfoForDecode(info, 8, maxPixels, max16Pixels);
    if (dstStrideBytes < static_cast<size_t>(info.orientedWidth) * 4u)
        throw std::invalid_argument("Invalid TIFF destination stride");
    tiff_detail::decodeFull(path, info, 1u,
        [&](const std::array<std::vector<uint8_t>, 4>& bufs, int planes, size_t rowBytes, int r, int c, int dx, int dy) {
            uint8_t cr = 0, cg = 0, cb = 0;
            tiff_detail::extractPixel8(bufs, planes, info.samplesPerPixel, rowBytes, r, c, cr, cg, cb);
            uint8_t* out = dstRgba8 + static_cast<size_t>(dy) * dstStrideBytes + static_cast<size_t>(dx) * 4u;
            out[0] = cr;
            out[1] = cg;
            out[2] = cb;
            out[3] = 255;
        });
}

inline void decodeTiffThumbnail8(
    const char* path, const TiffRasterInfo& info, int dstWidth, int dstHeight,
    uint8_t* dstRgba8, size_t dstStrideBytes, uint64_t maxPixels = kMaxTiffPixels, uint64_t max16Pixels = kMaxTiff16Pixels) {
    if (!path || !*path || !dstRgba8 || dstWidth <= 0 || dstHeight <= 0)
        throw std::invalid_argument("Invalid TIFF thumbnail arguments");
    tiff_detail::validateInfoForDecode(info, 0, maxPixels, max16Pixels);
    if (dstStrideBytes < static_cast<size_t>(dstWidth) * 4u)
        throw std::invalid_argument("Invalid TIFF thumbnail stride");

    auto tif = tiff_detail::openLibTiff(path);
    const int planes = info.planarConfig == PLANARCONFIG_SEPARATE ? info.samplesPerPixel : 1;
    const size_t bytesPerSample = info.bitDepth == 16 ? 2u : 1u;
    const size_t samplesPerPlane = info.planarConfig == PLANARCONFIG_SEPARATE
        ? 1u : static_cast<size_t>(info.samplesPerPixel);
    std::array<std::vector<uint8_t>, 4> bufs;

    const auto sampleCoord = [](int dstIdx, int dstCount, int srcCount) -> int {
        const uint64_t num = (static_cast<uint64_t>(dstIdx) * 2u + 1u) * static_cast<uint64_t>(srcCount);
        const uint64_t den = static_cast<uint64_t>(dstCount) * 2u;
        return static_cast<int>(std::min<uint64_t>(static_cast<uint64_t>(srcCount - 1), num / den));
    };

    const bool transposed = info.orientation >= 5;
    const int yAxisDstCount = transposed ? dstWidth : dstHeight;
    const int xAxisDstCount = transposed ? dstHeight : dstWidth;

    std::vector<std::pair<int, int>> rowTargets;
    rowTargets.reserve(static_cast<size_t>(yAxisDstCount));
    for (int i = 0; i < yAxisDstCount; ++i) {
        const int ox = transposed ? sampleCoord(i, dstWidth, info.orientedWidth) : 0;
        const int oy = transposed ? 0 : sampleCoord(i, dstHeight, info.orientedHeight);
        int sx = 0, sy = 0;
        tiff_detail::unmapOrientedCoords(ox, oy, info.width, info.height, info.orientation, sx, sy);
        rowTargets.emplace_back(sy, i);
    }
    std::sort(rowTargets.begin(), rowTargets.end());

    std::vector<std::pair<int, int>> colTargets;
    colTargets.reserve(static_cast<size_t>(xAxisDstCount));
    for (int j = 0; j < xAxisDstCount; ++j) {
        const int ox = transposed ? 0 : sampleCoord(j, dstWidth, info.orientedWidth);
        const int oy = transposed ? sampleCoord(j, dstHeight, info.orientedHeight) : 0;
        int sx = 0, sy = 0;
        tiff_detail::unmapOrientedCoords(ox, oy, info.width, info.height, info.orientation, sx, sy);
        colTargets.emplace_back(sx, j);
    }
    std::sort(colTargets.begin(), colTargets.end());

    const auto writeSampleFromBuf = [&](size_t rowBytes, int bufRow, int bufCol, int dstX, int dstY) {
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        if (info.bitDepth == 8) {
            tiff_detail::extractPixel8(bufs, planes, info.samplesPerPixel, rowBytes, bufRow, bufCol, r8, g8, b8);
        } else {
            uint16_t r16 = 0, g16 = 0, b16 = 0;
            tiff_detail::extractPixel16(bufs, planes, info.samplesPerPixel, rowBytes, bufRow, bufCol, r16, g16, b16);
            r8 = static_cast<uint8_t>((static_cast<uint32_t>(r16) * 255u + 32767u) / 65535u);
            g8 = static_cast<uint8_t>((static_cast<uint32_t>(g16) * 255u + 32767u) / 65535u);
            b8 = static_cast<uint8_t>((static_cast<uint32_t>(b16) * 255u + 32767u) / 65535u);
        }
        uint8_t* out = dstRgba8 + static_cast<size_t>(dstY) * dstStrideBytes + static_cast<size_t>(dstX) * 4u;
        out[0] = r8;
        out[1] = g8;
        out[2] = b8;
        out[3] = 255;
    };

    if (TIFFIsTiled(tif.get())) {
        const auto tile = tiff_detail::readValidatedTileLayout(tif.get(), planes, samplesPerPlane, bytesPerSample);
        for (int p = 0; p < planes; ++p) bufs[p].resize(static_cast<size_t>(tile.tileSize));

        size_t rBegin = 0;
        while (rBegin < rowTargets.size()) {
            const uint64_t ty = (static_cast<uint64_t>(rowTargets[rBegin].first) / tile.tileH) * tile.tileH;
            const int tyEnd = static_cast<int>(
                std::min<uint64_t>(static_cast<uint64_t>(info.height), ty + tile.tileH));
            size_t rEnd = rBegin;
            while (rEnd < rowTargets.size() && rowTargets[rEnd].first < tyEnd) ++rEnd;

            size_t cBegin = 0;
            while (cBegin < colTargets.size()) {
                const uint64_t tx = (static_cast<uint64_t>(colTargets[cBegin].first) / tile.tileW) * tile.tileW;
                const int txEnd = static_cast<int>(
                    std::min<uint64_t>(static_cast<uint64_t>(info.width), tx + tile.tileW));
                const int validW = txEnd - static_cast<int>(tx);
                size_t cEnd = cBegin;
                while (cEnd < colTargets.size() && colTargets[cEnd].first < txEnd) ++cEnd;

                for (int p = 0; p < planes; ++p) {
                    const ttile_t tileIdx = TIFFComputeTile(
                        tif.get(), static_cast<uint32_t>(tx), static_cast<uint32_t>(ty), 0, static_cast<uint16_t>(p));
                    if (TIFFReadEncodedTile(tif.get(), tileIdx, bufs[p].data(), tile.tileSize) < tile.tileSize)
                        throw std::runtime_error("Truncated TIFF tile");
                }
                int lastCheckedSy = -1;
                for (size_t ri = rBegin; ri < rEnd; ++ri) {
                    const int sy = rowTargets[ri].first;
                    const int ry = sy - static_cast<int>(ty);
                    if (sy != lastCheckedSy) {
                        tiff_detail::verifyRowOpaque(
                            bufs, planes, info.samplesPerPixel, info.bitDepth,
                            static_cast<size_t>(tile.tileRowBytes), ry, validW);
                        lastCheckedSy = sy;
                    }
                    for (size_t ci = cBegin; ci < cEnd; ++ci) {
                        const int rx = colTargets[ci].first - static_cast<int>(tx);
                        const int dstX = transposed ? rowTargets[ri].second : colTargets[ci].second;
                        const int dstY = transposed ? colTargets[ci].second : rowTargets[ri].second;
                        writeSampleFromBuf(static_cast<size_t>(tile.tileRowBytes), ry, rx, dstX, dstY);
                    }
                }
                cBegin = cEnd;
            }
            rBegin = rEnd;
        }
        return;
    }

    const auto strip = tiff_detail::readValidatedStripLayout(
        tif.get(), info.width, info.height, planes, samplesPerPlane, bytesPerSample);
    const int rowsPerStrip = strip.rowsPerStrip;
    const tmsize_t stripSize = strip.stripSize;
    const tmsize_t scanlineBytes = strip.scanlineBytes;
    for (int p = 0; p < planes; ++p) bufs[p].resize(static_cast<size_t>(stripSize));

    size_t rBegin = 0;
    while (rBegin < rowTargets.size()) {
        const int stripIdx = rowTargets[rBegin].first / rowsPerStrip;
        const int y0 = stripIdx * rowsPerStrip;
        const int rowsInStrip = std::min<int>(rowsPerStrip, info.height - y0);
        const int yEnd = y0 + rowsInStrip;
        size_t rEnd = rBegin;
        while (rEnd < rowTargets.size() && rowTargets[rEnd].first < yEnd) ++rEnd;

        const size_t expectedBytes = static_cast<size_t>(rowsInStrip) * static_cast<size_t>(scanlineBytes);
        for (int p = 0; p < planes; ++p) {
            const tstrip_t strip = TIFFComputeStrip(
                tif.get(), static_cast<uint32_t>(y0), static_cast<uint16_t>(p));
            if (TIFFReadEncodedStrip(tif.get(), strip, bufs[p].data(), stripSize) <
                static_cast<tmsize_t>(expectedBytes)) {
                throw std::runtime_error("Truncated TIFF strip");
            }
        }
        int lastCheckedSy = -1;
        for (size_t ri = rBegin; ri < rEnd; ++ri) {
            const int sy = rowTargets[ri].first;
            const int r = sy - y0;
            if (sy != lastCheckedSy) {
                tiff_detail::verifyRowOpaque(
                    bufs, planes, info.samplesPerPixel, info.bitDepth,
                    static_cast<size_t>(scanlineBytes), r, info.width);
                lastCheckedSy = sy;
            }
            for (const auto& col : colTargets) {
                const int dstX = transposed ? rowTargets[ri].second : col.second;
                const int dstY = transposed ? col.second : rowTargets[ri].second;
                writeSampleFromBuf(static_cast<size_t>(scanlineBytes), r, col.first, dstX, dstY);
            }
        }
        rBegin = rEnd;
    }
}

inline Tiff16Pixels decodeTiff16(const char* path, const TiffRasterInfo& info, uint64_t maxPixels = kMaxTiffPixels, uint64_t max16Pixels = kMaxTiff16Pixels) {
    if (!path || !*path) throw std::invalid_argument("Missing TIFF path");
    tiff_detail::validateInfoForDecode(info, 16, maxPixels, max16Pixels);
    const size_t pixelCount = static_cast<size_t>(info.width) * static_cast<size_t>(info.height);
    Tiff16Pixels pixels(static_cast<uint16_t*>(std::malloc(pixelCount * 8u)));
    if (!pixels) throw std::bad_alloc();
    tiff_detail::decodeFull(path, info, 2u,
        [&](const std::array<std::vector<uint8_t>, 4>& bufs, int planes, size_t rowBytes, int r, int c, int dx, int dy) {
            uint16_t cr = 0, cg = 0, cb = 0;
            tiff_detail::extractPixel16(bufs, planes, info.samplesPerPixel, rowBytes, r, c, cr, cg, cb);
            uint16_t* out = pixels.get() +
                (static_cast<size_t>(dy) * static_cast<size_t>(info.orientedWidth) + static_cast<size_t>(dx)) * 4u;
            out[0] = cr;
            out[1] = cg;
            out[2] = cb;
            out[3] = 65535;
        });
    return pixels;
}

}
