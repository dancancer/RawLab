#include "codecs/raster/tiff_raster_decoder.h"
#if defined(RAWLAB_TEST_TIFF_LCMS)
#include "codecs/raster/raster_icc_color.h"
#endif
#include "test_harness.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char* prefix) {
        path = std::filesystem::temp_directory_path() /
            (std::string(prefix) + "-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void putInt(Bytes& bytes, size_t offset, uint64_t value, size_t width, bool little) {
    for (size_t i = 0; i < width; ++i) {
        bytes.at(offset + i) = static_cast<uint8_t>(value >> (8 * (little ? i : width - 1 - i)));
    }
}

void writeBytesToFile(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary);
    RAWLAB_REQUIRE(static_cast<bool>(out), "open fixture file for writing");
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    RAWLAB_REQUIRE(static_cast<bool>(out), "flush fixture file");
}

template <class Fn>
void expectRejects(Fn&& fn, const std::string& label, const char* expectedSubstring = nullptr) {
    bool rejected = false;
    std::string message;
    try {
        fn();
    } catch (const std::exception& error) {
        rejected = true;
        message = error.what();
    }
    if (!rejected) {
        RAWLAB_CHECK(false, label + " (did not throw)");
        return;
    }
    if (expectedSubstring) {
        RAWLAB_CHECK(message.find(expectedSubstring) != std::string::npos,
            label + " (got: " + message + ")");
    } else {
        RAWLAB_CHECK(true, label);
    }
}

struct TiffFixtureSpec {
    int width = 2;
    int height = 3;
    int bitDepth = 8;
    int samplesPerPixel = 3;
    uint16_t planarConfig = PLANARCONFIG_CONTIG;
    uint16_t compression = COMPRESSION_NONE;
    uint16_t orientation = 1;
    bool tiled = false;
    uint32_t tileW = 16;
    uint32_t tileH = 16;
    uint32_t rowsPerStrip = 2;
    bool bigEndian = false;
    uint16_t extraSampleType = EXTRASAMPLE_UNASSALPHA;
    bool omitExtraSamplesTag = false;
    uint16_t alpha8 = 255;
    uint16_t alpha16 = 65535;
    int transparentX = -1;
    int transparentY = -1;
};

uint8_t sample8(int idx, int c) {
    return static_cast<uint8_t>((37 + idx * 29 + c * 53) & 0xFF);
}

uint16_t sample16(int idx, int c) {
    return static_cast<uint16_t>((0x1234u + static_cast<uint32_t>(idx) * 0x0713u + static_cast<uint32_t>(c) * 0x2105u) & 0xFFFFu);
}

void writeLibTiffFixture(const std::filesystem::path& path, const TiffFixtureSpec& spec) {
    const char* mode = spec.bigEndian ? "wb" : "wl";
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(path.string().c_str(), mode), TIFFClose);
    RAWLAB_REQUIRE(tif != nullptr, "open libtiff writer");
    TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(spec.width));
    TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(spec.height));
    TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, static_cast<uint16_t>(spec.bitDepth));
    TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, static_cast<uint16_t>(spec.samplesPerPixel));
    TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, static_cast<uint16_t>(PHOTOMETRIC_RGB));
    TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, spec.planarConfig);
    TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, spec.compression);
    TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, spec.orientation);
    TIFFSetField(tif.get(), TIFFTAG_SAMPLEFORMAT, static_cast<uint16_t>(SAMPLEFORMAT_UINT));
    if (spec.samplesPerPixel == 4 && !spec.omitExtraSamplesTag) {
        uint16_t extra = spec.extraSampleType;
        TIFFSetField(tif.get(), TIFFTAG_EXTRASAMPLES, static_cast<uint16_t>(1), &extra);
    }

    const size_t bps = spec.bitDepth == 16 ? 2u : 1u;
    if (spec.tiled) {
        TIFFSetField(tif.get(), TIFFTAG_TILEWIDTH, spec.tileW);
        TIFFSetField(tif.get(), TIFFTAG_TILELENGTH, spec.tileH);
        const tmsize_t tileSize = TIFFTileSize(tif.get());
        const tmsize_t tileRowBytes = TIFFTileRowSize(tif.get());
        RAWLAB_REQUIRE(tileSize > 0 && tileRowBytes > 0, "valid tile size for writer");
        if (spec.planarConfig == PLANARCONFIG_CONTIG) {
            std::vector<uint8_t> tile(static_cast<size_t>(tileSize), 0);
            for (uint32_t ty = 0; ty < static_cast<uint32_t>(spec.height); ty += spec.tileH) {
                for (uint32_t tx = 0; tx < static_cast<uint32_t>(spec.width); tx += spec.tileW) {
                    std::fill(tile.begin(), tile.end(), 0);
                    for (uint32_t ry = 0; ry < spec.tileH && ty + ry < static_cast<uint32_t>(spec.height); ++ry) {
                        for (uint32_t rx = 0; rx < spec.tileW && tx + rx < static_cast<uint32_t>(spec.width); ++rx) {
                            const int x = static_cast<int>(tx + rx);
                            const int y = static_cast<int>(ty + ry);
                            const int idx = y * spec.width + x;
                            uint8_t* dst = tile.data() + static_cast<size_t>(ry) * static_cast<size_t>(tileRowBytes) +
                                static_cast<size_t>(rx) * static_cast<size_t>(spec.samplesPerPixel) * bps;
                            const bool makeTransparent = (x == spec.transparentX && y == spec.transparentY);
                            if (spec.bitDepth == 8) {
                                for (int c = 0; c < 3; ++c) dst[c] = sample8(idx, c);
                                if (spec.samplesPerPixel == 4) dst[3] = makeTransparent ? 128 : static_cast<uint8_t>(spec.alpha8);
                            } else {
                                for (int c = 0; c < 3; ++c) {
                                    const uint16_t v = sample16(idx, c);
                                    std::memcpy(dst + c * 2, &v, 2);
                                }
                                if (spec.samplesPerPixel == 4) {
                                    const uint16_t a = makeTransparent ? 32000 : spec.alpha16;
                                    std::memcpy(dst + 6, &a, 2);
                                }
                            }
                        }
                    }
                    const ttile_t t = TIFFComputeTile(tif.get(), tx, ty, 0, 0);
                    RAWLAB_REQUIRE(TIFFWriteEncodedTile(tif.get(), t, tile.data(), tileSize) == tileSize, "write contig tile");
                }
            }
        } else {
            std::vector<uint8_t> tile(static_cast<size_t>(tileSize), 0);
            for (int s = 0; s < spec.samplesPerPixel; ++s) {
                for (uint32_t ty = 0; ty < static_cast<uint32_t>(spec.height); ty += spec.tileH) {
                    for (uint32_t tx = 0; tx < static_cast<uint32_t>(spec.width); tx += spec.tileW) {
                        std::fill(tile.begin(), tile.end(), 0);
                        for (uint32_t ry = 0; ry < spec.tileH && ty + ry < static_cast<uint32_t>(spec.height); ++ry) {
                            for (uint32_t rx = 0; rx < spec.tileW && tx + rx < static_cast<uint32_t>(spec.width); ++rx) {
                                const int x = static_cast<int>(tx + rx);
                                const int y = static_cast<int>(ty + ry);
                                const int idx = y * spec.width + x;
                                const bool makeTransparent = (x == spec.transparentX && y == spec.transparentY);
                                uint8_t* dst = tile.data() + static_cast<size_t>(ry) * static_cast<size_t>(tileRowBytes) +
                                    static_cast<size_t>(rx) * bps;
                                if (spec.bitDepth == 8) {
                                    dst[0] = (s < 3) ? sample8(idx, s) : (makeTransparent ? 128 : static_cast<uint8_t>(spec.alpha8));
                                } else {
                                    const uint16_t v = (s < 3) ? sample16(idx, s) : (makeTransparent ? 32000 : spec.alpha16);
                                    std::memcpy(dst, &v, 2);
                                }
                            }
                        }
                        const ttile_t t = TIFFComputeTile(tif.get(), tx, ty, 0, static_cast<uint16_t>(s));
                        RAWLAB_REQUIRE(TIFFWriteEncodedTile(tif.get(), t, tile.data(), tileSize) == tileSize, "write separate tile");
                    }
                }
            }
        }
        return;
    }

    TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, spec.rowsPerStrip);
    const tmsize_t scanlineBytes = TIFFScanlineSize(tif.get());
    RAWLAB_REQUIRE(scanlineBytes > 0, "valid scanline size for writer");
    std::vector<uint8_t> row(static_cast<size_t>(scanlineBytes), 0);
    if (spec.planarConfig == PLANARCONFIG_CONTIG) {
        for (int y = 0; y < spec.height; ++y) {
            for (int x = 0; x < spec.width; ++x) {
                const int idx = y * spec.width + x;
                const bool makeTransparent = (x == spec.transparentX && y == spec.transparentY);
                uint8_t* dst = row.data() + static_cast<size_t>(x) * static_cast<size_t>(spec.samplesPerPixel) * bps;
                if (spec.bitDepth == 8) {
                    for (int c = 0; c < 3; ++c) dst[c] = sample8(idx, c);
                    if (spec.samplesPerPixel == 4) dst[3] = makeTransparent ? 128 : static_cast<uint8_t>(spec.alpha8);
                } else {
                    for (int c = 0; c < 3; ++c) {
                        const uint16_t v = sample16(idx, c);
                        std::memcpy(dst + c * 2, &v, 2);
                    }
                    if (spec.samplesPerPixel == 4) {
                        const uint16_t a = makeTransparent ? 32000 : spec.alpha16;
                        std::memcpy(dst + 6, &a, 2);
                    }
                }
            }
            RAWLAB_REQUIRE(TIFFWriteScanline(tif.get(), row.data(), static_cast<uint32_t>(y), 0) == 1, "write contig scanline");
        }
    } else {
        for (int s = 0; s < spec.samplesPerPixel; ++s) {
            for (int y = 0; y < spec.height; ++y) {
                for (int x = 0; x < spec.width; ++x) {
                    const int idx = y * spec.width + x;
                    const bool makeTransparent = (x == spec.transparentX && y == spec.transparentY);
                    uint8_t* dst = row.data() + static_cast<size_t>(x) * bps;
                    if (spec.bitDepth == 8) {
                        dst[0] = (s < 3) ? sample8(idx, s) : (makeTransparent ? 128 : static_cast<uint8_t>(spec.alpha8));
                    } else {
                        const uint16_t v = (s < 3) ? sample16(idx, s) : (makeTransparent ? 32000 : spec.alpha16);
                        std::memcpy(dst, &v, 2);
                    }
                }
                RAWLAB_REQUIRE(TIFFWriteScanline(tif.get(), row.data(), static_cast<uint32_t>(y), static_cast<uint16_t>(s)) == 1, "write separate scanline");
            }
        }
    }
}

void testDecodeMatrixAndOrientations(const std::filesystem::path& dir) {
    constexpr std::array<std::array<int, 6>, 8> kOrder{{
        {0, 1, 2, 3, 4, 5}, {1, 0, 3, 2, 5, 4}, {5, 4, 3, 2, 1, 0}, {4, 5, 2, 3, 0, 1},
        {0, 2, 4, 1, 3, 5}, {4, 2, 0, 5, 3, 1}, {5, 3, 1, 4, 2, 0}, {1, 3, 5, 0, 2, 4},
    }};

    RAWLAB_CHECK(TIFFIsCODECConfigured(COMPRESSION_PACKBITS) != 0, "PackBits codec is configured in libtiff");
    const std::vector<uint16_t> compressions = {
        COMPRESSION_NONE, COMPRESSION_LZW, COMPRESSION_ADOBE_DEFLATE, COMPRESSION_PACKBITS
    };

    const auto file = dir / "matrix.tif";
    for (int bitDepth : {8, 16}) {
        for (bool bigEndian : {false, true}) {
            for (uint16_t planar : {uint16_t(PLANARCONFIG_CONTIG), uint16_t(PLANARCONFIG_SEPARATE)}) {
                for (bool tiled : {false, true}) {
                    for (int spp : {3, 4}) {
                        const uint16_t comp = compressions[(bitDepth + int(bigEndian) + planar + int(tiled) + spp) % compressions.size()];
                        for (uint16_t orientation = 1; orientation <= 8; ++orientation) {
                            TiffFixtureSpec spec{};
                            spec.width = 2;
                            spec.height = 3;
                            spec.bitDepth = bitDepth;
                            spec.samplesPerPixel = spp;
                            spec.planarConfig = planar;
                            spec.compression = comp;
                            spec.orientation = orientation;
                            spec.tiled = tiled;
                            spec.tileW = 16;
                            spec.tileH = 16;
                            spec.rowsPerStrip = 1;
                            spec.bigEndian = bigEndian;
                            writeLibTiffFixture(file, spec);

                            const auto info = rawlab::inspectTiff(file.string().c_str());
                            const int ow = orientation >= 5 ? 3 : 2;
                            const int oh = orientation >= 5 ? 2 : 3;
                            RAWLAB_REQUIRE(info.width == 2 && info.height == 3 &&
                                info.orientedWidth == ow && info.orientedHeight == oh &&
                                info.bitDepth == bitDepth && info.samplesPerPixel == spp &&
                                info.planarConfig == planar && info.orientation == orientation,
                                "inspectTiff matches written geometry and layout");

                            if (bitDepth == 8) {
                                const size_t stride = static_cast<size_t>(ow) * 4u + 12u;
                                std::vector<uint8_t> out(static_cast<size_t>(oh) * stride, 0xAA);
                                rawlab::decodeTiff8(file.string().c_str(), info, out.data(), stride);
                                bool ok = true;
                                for (int dy = 0; dy < oh; ++dy) {
                                    for (int dx = 0; dx < ow; ++dx) {
                                        const int srcIdx = kOrder[orientation - 1][dy * ow + dx];
                                        const uint8_t* px = out.data() + static_cast<size_t>(dy) * stride + static_cast<size_t>(dx) * 4u;
                                        ok = ok && px[0] == sample8(srcIdx, 0) &&
                                            px[1] == sample8(srcIdx, 1) &&
                                            px[2] == sample8(srcIdx, 2) &&
                                            px[3] == 255;
                                    }
                                    for (size_t pad = static_cast<size_t>(ow) * 4u; pad < stride; ++pad) {
                                        ok = ok && out[static_cast<size_t>(dy) * stride + pad] == 0xAA;
                                    }
                                }
                                RAWLAB_REQUIRE(ok, "decodeTiff8 exact oriented pixels and preserved stride padding");
                            } else {
                                auto out = rawlab::decodeTiff16(file.string().c_str(), info);
                                bool ok = true;
                                for (int i = 0; i < 6; ++i) {
                                    const int srcIdx = kOrder[orientation - 1][i];
                                    const uint16_t* px = out.get() + i * 4;
                                    ok = ok && px[0] == sample16(srcIdx, 0) &&
                                        px[1] == sample16(srcIdx, 1) &&
                                        px[2] == sample16(srcIdx, 2) &&
                                        px[3] == 65535;
                                }
                                RAWLAB_REQUIRE(ok, "decodeTiff16 exact oriented 16-bit pixels");
                            }

                            std::vector<uint8_t> thumb(static_cast<size_t>(ow * oh * 4), 0);
                            rawlab::decodeTiffThumbnail8(file.string().c_str(), info, ow, oh, thumb.data(), static_cast<size_t>(ow) * 4u);
                            bool thumbOk = true;
                            for (int i = 0; i < 6; ++i) {
                                const int srcIdx = kOrder[orientation - 1][i];
                                const uint8_t* px = thumb.data() + i * 4;
                                if (bitDepth == 8) {
                                    thumbOk = thumbOk && px[0] == sample8(srcIdx, 0) &&
                                        px[1] == sample8(srcIdx, 1) && px[2] == sample8(srcIdx, 2) && px[3] == 255;
                                } else {
                                    const auto to8 = [](uint16_t v) {
                                        return static_cast<uint8_t>((static_cast<uint32_t>(v) * 255u + 32767u) / 65535u);
                                    };
                                    thumbOk = thumbOk && px[0] == to8(sample16(srcIdx, 0)) &&
                                        px[1] == to8(sample16(srcIdx, 1)) && px[2] == to8(sample16(srcIdx, 2)) && px[3] == 255;
                                }
                            }
                            RAWLAB_REQUIRE(thumbOk, "decodeTiffThumbnail8 exact oriented pixels");
                        }
                    }
                }
            }
        }
    }

    for (int bitDepth : {8, 16}) {
        TiffFixtureSpec edgeSpec{};
        edgeSpec.width = 19;
        edgeSpec.height = 13;
        edgeSpec.bitDepth = bitDepth;
        edgeSpec.samplesPerPixel = 4;
        edgeSpec.tiled = true;
        edgeSpec.tileW = 16;
        edgeSpec.tileH = 16;
        edgeSpec.orientation = 6;
        writeLibTiffFixture(file, edgeSpec);
        const auto info = rawlab::inspectTiff(file.string().c_str());
        RAWLAB_CHECK(info.orientedWidth == 13 && info.orientedHeight == 19, "non-aligned RGBA tiled dimensions");
        if (bitDepth == 8) {
            std::vector<uint8_t> full(13 * 19 * 4, 0);
            rawlab::decodeTiff8(file.string().c_str(), info, full.data(), 13 * 4);
            RAWLAB_CHECK(full[3] == 255 && full[(13 * 19 - 1) * 4 + 3] == 255,
                "edge tile zero-padding does not false-trigger transparency on RGBA8");
        } else {
            auto full16 = rawlab::decodeTiff16(file.string().c_str(), info);
            RAWLAB_CHECK(full16.get()[3] == 65535 && full16.get()[(13 * 19 - 1) * 4 + 3] == 65535,
                "edge tile zero-padding does not false-trigger transparency on RGBA16");
        }
        std::vector<uint8_t> downsampled(5 * 7 * 4, 0);
        rawlab::decodeTiffThumbnail8(file.string().c_str(), info, 5, 7, downsampled.data(), 5 * 4);
        RAWLAB_CHECK(downsampled[3] == 255 && downsampled[(5 * 7 - 1) * 4 + 3] == 255,
            "downsampled thumbnail succeeds on non-aligned oriented tiled RGBA TIFF");
    }
}

void testEofIfd0AndExifOrientation(const std::filesystem::path& dir) {
    constexpr uint32_t kW = 180;
    constexpr uint32_t kH = 160;
    const size_t pixelBytes = static_cast<size_t>(kW) * kH * 3u;
    RAWLAB_REQUIRE(pixelBytes > 65536u, "pixel payload exceeds 64 KB stream prefix");

    for (uint16_t exifFieldType : {uint16_t(4), uint16_t(13)}) {
        const size_t bpsOffset = 8u + pixelBytes;
        const size_t exifIfdOffset = bpsOffset + 6u;
        const size_t exifSize = 2u + 12u + 4u;
        const size_t ifd0Offset = exifIfdOffset + exifSize;
        const size_t entryCount = 9u;
        const size_t totalBytes = ifd0Offset + 2u + entryCount * 12u + 4u;

        Bytes tiff(totalBytes, 0);
        tiff[0] = 'I';
        tiff[1] = 'I';
        putInt(tiff, 2, 42, 2, true);
        putInt(tiff, 4, ifd0Offset, 4, true);

        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                const size_t p = 8u + (static_cast<size_t>(y) * kW + x) * 3u;
                tiff[p + 0] = static_cast<uint8_t>((x * 3u + 11u) & 0xFFu);
                tiff[p + 1] = static_cast<uint8_t>((y * 5u + 23u) & 0xFFu);
                tiff[p + 2] = static_cast<uint8_t>(((x + y) * 7u + 41u) & 0xFFu);
            }
        }
        putInt(tiff, bpsOffset + 0, 8, 2, true);
        putInt(tiff, bpsOffset + 2, 8, 2, true);
        putInt(tiff, bpsOffset + 4, 8, 2, true);

        putInt(tiff, exifIfdOffset, 1, 2, true);
        putInt(tiff, exifIfdOffset + 2, 274, 2, true);
        putInt(tiff, exifIfdOffset + 4, 3, 2, true);
        putInt(tiff, exifIfdOffset + 6, 1, 4, true);
        putInt(tiff, exifIfdOffset + 10, 6, 2, true);
        putInt(tiff, exifIfdOffset + 14, 0, 4, true);

        putInt(tiff, ifd0Offset, entryCount, 2, true);
        size_t pos = ifd0Offset + 2u;
        auto addEntry = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t value) {
            putInt(tiff, pos + 0, tag, 2, true);
            putInt(tiff, pos + 2, type, 2, true);
            putInt(tiff, pos + 4, count, 4, true);
            if (type == 3 && count == 1) {
                putInt(tiff, pos + 8, value, 2, true);
            } else {
                putInt(tiff, pos + 8, value, 4, true);
            }
            pos += 12u;
        };
        addEntry(256, 4, 1, kW);
        addEntry(257, 4, 1, kH);
        addEntry(258, 3, 3, static_cast<uint32_t>(bpsOffset));
        addEntry(259, 3, 1, 1);
        addEntry(262, 3, 1, 2);
        addEntry(273, 4, 1, 8);
        addEntry(277, 3, 1, 3);
        addEntry(279, 4, 1, static_cast<uint32_t>(pixelBytes));
        addEntry(34665, exifFieldType, 1, static_cast<uint32_t>(exifIfdOffset));
        putInt(tiff, pos, 0, 4, true);

        const auto path = dir / "scanner-eof-ifd0.tif";
        writeBytesToFile(path, tiff);
        const auto info = rawlab::inspectTiff(path.string().c_str());
        RAWLAB_CHECK(info.width == int(kW) && info.height == int(kH) &&
            info.orientation == 6 && info.orientedWidth == int(kH) && info.orientedHeight == int(kW),
            "EOF IFD0 (>64 KB) + ExifIFD orientation 6 inspected");

        std::vector<uint8_t> decoded(static_cast<size_t>(info.orientedWidth) * info.orientedHeight * 4u, 0);
        rawlab::decodeTiff8(path.string().c_str(), info, decoded.data(), static_cast<size_t>(info.orientedWidth) * 4u);
        const uint8_t* topRight = decoded.data() + static_cast<size_t>(info.orientedWidth - 1) * 4u;
        RAWLAB_CHECK(topRight[0] == 11 && topRight[1] == 23 && topRight[2] == 41 && topRight[3] == 255,
            "EOF IFD0 decoded pixel (0,0) rotated to (H-1, 0) for orientation 6");

        std::vector<uint8_t> thumb(32 * 36 * 4, 0);
        rawlab::decodeTiffThumbnail8(path.string().c_str(), info, 32, 36, thumb.data(), 32 * 4);
        RAWLAB_CHECK(thumb[3] == 255 && (thumb[0] | thumb[1] | thumb[2]) != 0,
            "EOF IFD0 bounded thumbnail decoded");
    }
}

void testMultiIfdAndRejectionContracts(const std::filesystem::path& dir) {
    {
        const auto reducedPath = dir / "with-reduced-ifd.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(reducedPath.string().c_str(), "wl"), TIFFClose);
        RAWLAB_REQUIRE(tif != nullptr, "open reduced-IFD fixture");
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 8u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 6u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        std::vector<uint8_t> row(8 * 3, 200);
        for (uint32_t y = 0; y < 6; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
        RAWLAB_REQUIRE(TIFFWriteDirectory(tif.get()) == 1, "write IFD0");

        TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE, uint32_t(FILETYPE_REDUCEDIMAGE));
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 3u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        std::vector<uint8_t> subRow(4 * 3, 50);
        for (uint32_t y = 0; y < 3; ++y) TIFFWriteScanline(tif.get(), subRow.data(), y, 0);
        RAWLAB_REQUIRE(TIFFWriteDirectory(tif.get()) == 1, "write reduced IFD1");
        tif.reset();

        const auto info = rawlab::inspectTiff(reducedPath.string().c_str());
        RAWLAB_CHECK(info.width == 8 && info.height == 6, "reduced-resolution secondary IFD is accepted");
    }

    {
        const auto sigmaPath = dir / "sigma-preview.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(sigmaPath.string().c_str(), "wl"), TIFFClose);
        RAWLAB_REQUIRE(tif != nullptr, "open Sigma preview fixture");
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 300u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 200u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(16));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        TIFFSetField(tif.get(), TIFFTAG_SOFTWARE, "SIGMA Photo Pro 6.9.0");
        std::vector<uint16_t> row16(300 * 3, 30000);
        for (uint32_t y = 0; y < 200; ++y) TIFFWriteScanline(tif.get(), row16.data(), y, 0);
        RAWLAB_REQUIRE(TIFFWriteDirectory(tif.get()) == 1, "write Sigma IFD0");

        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 160u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 106u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        std::vector<uint8_t> row8(160 * 3, 127);
        for (uint32_t y = 0; y < 106; ++y) TIFFWriteScanline(tif.get(), row8.data(), y, 0);
        RAWLAB_REQUIRE(TIFFWriteDirectory(tif.get()) == 1, "write Sigma preview IFD1");
        tif.reset();

        const auto info = rawlab::inspectTiff(sigmaPath.string().c_str());
        RAWLAB_CHECK(info.width == 300 && info.height == 200 && info.bitDepth == 16,
            "Sigma Photo Pro 16-bit TIFF with unflagged 160px 8-bit preview IFD is accepted");
    }

    {
        const auto multiPagePath = dir / "multipage.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(multiPagePath.string().c_str(), "wl"), TIFFClose);
        for (int page = 0; page < 2; ++page) {
            TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 8u);
            TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 6u);
            TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
            TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
            TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
            TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
            std::vector<uint8_t> row(8 * 3, 100);
            for (uint32_t y = 0; y < 6; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
            TIFFWriteDirectory(tif.get());
        }
        tif.reset();
        expectRejects([&] { rawlab::inspectTiff(multiPagePath.string().c_str()); },
            "reject true multi-page TIFF", "Multi-page TIFF is not supported");
    }

    {
        const auto pageTagPath = dir / "pagetag.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(pageTagPath.string().c_str(), "wl"), TIFFClose);
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        TIFFSetField(tif.get(), TIFFTAG_PAGENUMBER, uint16_t(0), uint16_t(2));
        std::vector<uint8_t> row(4 * 3, 100);
        for (uint32_t y = 0; y < 4; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
        tif.reset();
        expectRejects([&] { rawlab::inspectTiff(pageTagPath.string().c_str()); },
            "reject TIFF with PageNumber marker", "Multi-page TIFF is not supported");
    }

    {
        const auto bigTiffPath = dir / "bigtiff.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(bigTiffPath.string().c_str(), "w8"), TIFFClose);
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 2u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 2u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        std::vector<uint8_t> row(2 * 3, 80);
        for (uint32_t y = 0; y < 2; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
        tif.reset();
        expectRejects([&] { rawlab::inspectTiff(bigTiffPath.string().c_str()); },
            "reject BigTIFF", "BigTIFF is not supported");
    }

    {
        const auto dngPath = dir / "disguised-dng.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(dngPath.string().c_str(), "wl"), TIFFClose);
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        const uint8_t dngVer[4] = {1, 4, 0, 0};
        TIFFSetField(tif.get(), TIFFTAG_DNGVERSION, dngVer);
        std::vector<uint8_t> row(4 * 3, 90);
        for (uint32_t y = 0; y < 4; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
        tif.reset();
        expectRejects([&] { rawlab::inspectTiff(dngPath.string().c_str()); },
            "reject DNGVersion in raster TIFF decoder", "DNG requires RAW development");
    }

    {
        const auto hdrPath = dir / "gainmap.tif";
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(hdrPath.string().c_str(), "wl"), TIFFClose);
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 4u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        const char xmp[] = "<x:xmpmeta xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\"/>";
        TIFFSetField(tif.get(), TIFFTAG_XMLPACKET, static_cast<uint32_t>(sizeof(xmp) - 1), xmp);
        std::vector<uint8_t> row(4 * 3, 90);
        for (uint32_t y = 0; y < 4; ++y) TIFFWriteScanline(tif.get(), row.data(), y, 0);
        tif.reset();
        expectRejects([&] { rawlab::inspectTiff(hdrPath.string().c_str()); },
            "reject gain-map XMP in TIFF", "HDR gain maps are not supported");
    }

    {
        auto buildMinimalHeaderTiff = [&](uint32_t w, uint32_t h, uint16_t bps, bool addChromaticities) {
            const size_t entryCount = addChromaticities ? 6u : 5u;
            Bytes b(8u + 2u + entryCount * 12u + 4u + 16u + 48u, 0);
            b[0] = b[1] = 'I';
            putInt(b, 2, 42, 2, true);
            putInt(b, 4, 8, 4, true);
            putInt(b, 8, entryCount, 2, true);
            const size_t bpsOff = 8u + 2u + entryCount * 12u + 4u;
            putInt(b, bpsOff + 0, bps, 2, true);
            putInt(b, bpsOff + 2, bps, 2, true);
            putInt(b, bpsOff + 4, bps, 2, true);
            const size_t wpOff = bpsOff + 8u;
            putInt(b, wpOff + 0, 3127, 4, true);
            putInt(b, wpOff + 4, 10000, 4, true);
            putInt(b, wpOff + 8, 3290, 4, true);
            putInt(b, wpOff + 12, 10000, 4, true);
            size_t p = 10u;
            auto putE = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
                putInt(b, p, tag, 2, true);
                putInt(b, p + 2, type, 2, true);
                putInt(b, p + 4, count, 4, true);
                putInt(b, p + 8, val, (type == 3 && count == 1) ? 2 : 4, true);
                p += 12u;
            };
            putE(256, 4, 1, w);
            putE(257, 4, 1, h);
            putE(258, 3, 3, static_cast<uint32_t>(bpsOff));
            putE(262, 3, 1, 2);
            putE(277, 3, 1, 3);
            if (addChromaticities) putE(318, 5, 2, static_cast<uint32_t>(wpOff));
            return b;
        };

        const auto over128Mp = dir / "over-128mp.tif";
        writeBytesToFile(over128Mp, buildMinimalHeaderTiff(16001, 8000, 8, false));
        expectRejects([&] { rawlab::inspectTiff(over128Mp.string().c_str()); },
            "reject >128 MP TIFF", "Image is too large");

        const auto over32Mp16 = dir / "over-32mp-16bit.tif";
        writeBytesToFile(over32Mp16, buildMinimalHeaderTiff(8001, 4000, 16, false));
        expectRejects([&] { rawlab::inspectTiff(over32Mp16.string().c_str()); },
            "reject >32 MP 16-bit TIFF with exact message", rawlab::kTiff16TooLargeMessage);

        const auto nonIccColor = dir / "whitepoint-without-icc.tif";
        writeBytesToFile(nonIccColor, buildMinimalHeaderTiff(10, 10, 8, true));
        expectRejects([&] { rawlab::inspectTiff(nonIccColor.string().c_str()); },
            "reject non-ICC WhitePoint tag without ICC profile", "Image color space is not supported");

        auto buildTiledBombTiff = [&](uint32_t tileW, uint32_t tileH, uint16_t bps) {
            constexpr size_t kEntryCount = 10u;
            Bytes b(8u + 2u + kEntryCount * 12u + 4u + 16u, 0);
            b[0] = b[1] = 'I';
            putInt(b, 2, 42, 2, true);
            putInt(b, 4, 8, 4, true);
            putInt(b, 8, kEntryCount, 2, true);
            const size_t bpsOff = 8u + 2u + kEntryCount * 12u + 4u;
            putInt(b, bpsOff + 0, bps, 2, true);
            putInt(b, bpsOff + 2, bps, 2, true);
            putInt(b, bpsOff + 4, bps, 2, true);
            const uint32_t dataOff = static_cast<uint32_t>(bpsOff + 8u);
            size_t p = 10u;
            auto putE = [&](uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
                putInt(b, p, tag, 2, true);
                putInt(b, p + 2, type, 2, true);
                putInt(b, p + 4, count, 4, true);
                putInt(b, p + 8, val, (type == 3 && count == 1) ? 2 : 4, true);
                p += 12u;
            };
            putE(256, 4, 1, 1);
            putE(257, 4, 1, 1);
            putE(258, 3, 3, static_cast<uint32_t>(bpsOff));
            putE(259, 3, 1, 1);
            putE(262, 3, 1, 2);
            putE(277, 3, 1, 3);
            putE(322, 4, 1, tileW);
            putE(323, 4, 1, tileH);
            putE(324, 4, 1, dataOff);
            putE(325, 4, 1, 6);
            return b;
        };

        for (const auto& bomb : {
            std::pair<uint32_t, uint32_t>{32768u, 32768u},
            std::pair<uint32_t, uint32_t>{0x80000000u, 16u},
        }) {
            const auto bomb8 = dir / ("tile-bomb-8-" + std::to_string(bomb.first) + ".tif");
            writeBytesToFile(bomb8, buildTiledBombTiff(bomb.first, bomb.second, 8));
            expectRejects([&] { rawlab::inspectTiff(bomb8.string().c_str()); },
                "reject oversized tiled TIFF in inspectTiff", "Invalid TIFF tile");
            rawlab::TiffRasterInfo forged8{};
            forged8.width = forged8.height = forged8.orientedWidth = forged8.orientedHeight = 1;
            forged8.bitDepth = 8;
            forged8.samplesPerPixel = 3;
            std::array<uint8_t, 4> dst{};
            expectRejects([&] { rawlab::decodeTiff8(bomb8.string().c_str(), forged8, dst.data(), 4); },
                "reject oversized tiled TIFF in decodeTiff8", "Invalid TIFF tile");
            expectRejects([&] { rawlab::decodeTiffThumbnail8(bomb8.string().c_str(), forged8, 1, 1, dst.data(), 4); },
                "reject oversized tiled TIFF in decodeTiffThumbnail8", "Invalid TIFF tile");

            const auto bomb16 = dir / ("tile-bomb-16-" + std::to_string(bomb.first) + ".tif");
            writeBytesToFile(bomb16, buildTiledBombTiff(bomb.first, bomb.second, 16));
            rawlab::TiffRasterInfo forged16 = forged8;
            forged16.bitDepth = 16;
            expectRejects([&] { rawlab::decodeTiff16(bomb16.string().c_str(), forged16); },
                "reject oversized tiled TIFF in decodeTiff16", "Invalid TIFF tile");
        }
    }

    for (int bitDepth : {8, 16}) {
        const auto transPath = dir / "transparent.tif";
        TiffFixtureSpec spec{};
        spec.width = 4;
        spec.height = 4;
        spec.bitDepth = bitDepth;
        spec.samplesPerPixel = 4;
        spec.transparentX = 2;
        spec.transparentY = 1;
        writeLibTiffFixture(transPath, spec);
        const auto info = rawlab::inspectTiff(transPath.string().c_str());
        if (bitDepth == 8) {
            std::vector<uint8_t> out(4 * 4 * 4, 0);
            expectRejects([&] { rawlab::decodeTiff8(transPath.string().c_str(), info, out.data(), 16); },
                "reject transparent RGBA8 TIFF", "Transparent TIFF is not supported");
        } else {
            expectRejects([&] { rawlab::decodeTiff16(transPath.string().c_str(), info); },
                "reject transparent RGBA16 TIFF", "Transparent TIFF is not supported");
        }
        std::vector<uint8_t> thumb(4 * 4 * 4, 0);
        expectRejects([&] { rawlab::decodeTiffThumbnail8(transPath.string().c_str(), info, 4, 4, thumb.data(), 16); },
            "reject transparent RGBA TIFF in thumbnail decode", "Transparent TIFF is not supported");
    }
}

#if defined(RAWLAB_TEST_TIFF_LCMS)
Bytes saveCmsProfile(cmsHPROFILE profile) {
    cmsUInt32Number size = 0;
    RAWLAB_REQUIRE(cmsSaveProfileToMem(profile, nullptr, &size) != 0 && size > 0, "measure lcms profile");
    Bytes bytes(size);
    RAWLAB_REQUIRE(cmsSaveProfileToMem(profile, bytes.data(), &size) != 0, "serialize lcms profile");
    bytes.resize(size);
    return bytes;
}

void testRgba8IccValidationAndConversion(const std::filesystem::path& dir) {
    const cmsCIExyY d65{0.3127, 0.3290, 1.0};
    const cmsCIExyYTRIPLE p3Primaries{{0.680, 0.320, 1.0}, {0.265, 0.690, 1.0}, {0.150, 0.060, 1.0}};
    cmsToneCurve* curve = cmsBuildGamma(nullptr, 2.2);
    RAWLAB_REQUIRE(curve != nullptr, "build gamma 2.2 tone curve");
    cmsToneCurve* curves[3] = {curve, curve, curve};
    rawlab::detail::ScopedCmsProfile p3Profile(cmsCreateRGBProfile(&d65, &p3Primaries, curves));
    cmsFreeToneCurve(curve);
    const Bytes p3Icc = saveCmsProfile(p3Profile.get());

    rawlab::validateRasterIccProfile(p3Icc.data(), p3Icc.size());

    const auto iccTiff = dir / "p3-rgba8.tif";
    {
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(iccTiff.string().c_str(), "wl"), TIFFClose);
        RAWLAB_REQUIRE(tif != nullptr, "open P3 TIFF writer");
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 2u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 2u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(8));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        TIFFSetField(tif.get(), TIFFTAG_ICCPROFILE, static_cast<uint32_t>(p3Icc.size()), p3Icc.data());
        const std::array<uint8_t, 6> row0{200, 60, 40, 40, 200, 70};
        const std::array<uint8_t, 6> row1{50, 80, 210, 128, 128, 128};
        TIFFWriteScanline(tif.get(), const_cast<uint8_t*>(row0.data()), 0, 0);
        TIFFWriteScanline(tif.get(), const_cast<uint8_t*>(row1.data()), 1, 0);
    }

    const auto info = rawlab::inspectTiff(iccTiff.string().c_str());
    RAWLAB_REQUIRE(info.iccProfile == p3Icc, "inspectTiff extracts embedded ICC profile bytes");

    constexpr size_t kStride = 16;
    std::vector<uint8_t> pixels(2 * kStride, 0x77);
    rawlab::decodeTiff8(iccTiff.string().c_str(), info, pixels.data(), kStride);
    const auto beforeConvert = pixels;
    rawlab::convertRgba8ToSrgb(pixels.data(), 2, 2, kStride, info.iccProfile.data(), info.iccProfile.size());

    rawlab::detail::ScopedCmsProfile dstSrgb(cmsCreate_sRGBProfile());
    rawlab::detail::ScopedCmsTransform refTx(cmsCreateTransform(
        p3Profile.get(), TYPE_RGBA_8, dstSrgb.get(), TYPE_RGBA_8,
        INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE | cmsFLAGS_COPY_ALPHA));
    std::array<uint8_t, 8> expectedRow0{};
    cmsDoTransform(refTx.get(), beforeConvert.data(), expectedRow0.data(), 2);
    RAWLAB_CHECK(std::memcmp(pixels.data(), expectedRow0.data(), 8) == 0 &&
        pixels[3] == 255 && pixels[7] == 255 && pixels[8] == 0x77,
        "convertRgba8ToSrgb matches reference transform and preserves alpha and row stride padding");

    cmsToneCurve* grayGamma = cmsBuildGamma(nullptr, 2.2);
    rawlab::detail::ScopedCmsProfile grayProfile(cmsCreateGrayProfile(cmsD50_xyY(), grayGamma));
    cmsFreeToneCurve(grayGamma);
    const Bytes grayIcc = saveCmsProfile(grayProfile.get());
    expectRejects([&] { rawlab::validateRasterIccProfile(grayIcc.data(), grayIcc.size()); },
        "reject grayscale ICC profile", "Image color space is not supported");

    rawlab::detail::ScopedCmsProfile hdrProfile(cmsCreate_sRGBProfile());
    const uint8_t pqCicp[12] = {'c', 'i', 'c', 'p', 0, 0, 0, 0, 9, 16, 0, 1};
    RAWLAB_REQUIRE(cmsWriteRawTag(hdrProfile.get(), static_cast<cmsTagSignature>(0x63696370u), pqCicp, sizeof(pqCicp)) != 0,
        "write PQ cicp tag");
    const Bytes hdrIcc = saveCmsProfile(hdrProfile.get());
    expectRejects([&] { rawlab::validateRasterIccProfile(hdrIcc.data(), hdrIcc.size()); },
        "reject PQ HDR ICC profile", "Image color space is not supported");
}
#endif

void verifyExternalTiff(const char* externalPath) {
    const auto info = rawlab::inspectTiff(externalPath);
    RAWLAB_REQUIRE(info.width > 0 && info.height > 0 &&
        info.orientedWidth > 0 && info.orientedHeight > 0 &&
        (info.bitDepth == 8 || info.bitDepth == 16),
        "external TIFF inspectTiff succeeded");

#if defined(RAWLAB_TEST_TIFF_LCMS)
    if (!info.iccProfile.empty()) {
        rawlab::validateRasterIccProfile(info.iccProfile.data(), info.iccProfile.size());
    }
#endif

    uint64_t nonZeroPixels = 0;
    uint64_t sumR = 0, sumG = 0, sumB = 0;
    const size_t totalPixels = static_cast<size_t>(info.orientedWidth) * static_cast<size_t>(info.orientedHeight);
    if (info.bitDepth == 8) {
        const size_t stride = static_cast<size_t>(info.orientedWidth) * 4u;
        std::vector<uint8_t> rgba(totalPixels * 4u, 0);
        rawlab::decodeTiff8(externalPath, info, rgba.data(), stride);
#if defined(RAWLAB_TEST_TIFF_LCMS)
        if (!info.iccProfile.empty()) {
            rawlab::convertRgba8ToSrgb(
                rgba.data(), static_cast<size_t>(info.orientedWidth), static_cast<size_t>(info.orientedHeight),
                stride, info.iccProfile.data(), info.iccProfile.size());
        }
#endif
        bool allOpaque = true;
        for (size_t i = 0; i < totalPixels; ++i) {
            const uint8_t r = rgba[i * 4u + 0u];
            const uint8_t g = rgba[i * 4u + 1u];
            const uint8_t b = rgba[i * 4u + 2u];
            allOpaque = allOpaque && (rgba[i * 4u + 3u] == 255);
            if ((r | g | b) != 0) ++nonZeroPixels;
            sumR += r;
            sumG += g;
            sumB += b;
        }
        RAWLAB_CHECK(allOpaque && nonZeroPixels > 0, "external 8-bit TIFF decoded opaque non-zero RGB pixels");
    } else {
        auto rgba16 = rawlab::decodeTiff16(externalPath, info);
#if defined(RAWLAB_TEST_TIFF_LCMS)
        if (!info.iccProfile.empty()) {
            rawlab::convertPng16ToSrgb(rgba16.get(), totalPixels, info.iccProfile.data(), info.iccProfile.size());
        }
#endif
        bool allOpaque = true;
        for (size_t i = 0; i < totalPixels; ++i) {
            const uint16_t r = rgba16.get()[i * 4u + 0u];
            const uint16_t g = rgba16.get()[i * 4u + 1u];
            const uint16_t b = rgba16.get()[i * 4u + 2u];
            allOpaque = allOpaque && (rgba16.get()[i * 4u + 3u] == 65535);
            if ((r | g | b) != 0) ++nonZeroPixels;
            sumR += r;
            sumG += g;
            sumB += b;
        }
        RAWLAB_CHECK(allOpaque && nonZeroPixels > 0, "external 16-bit TIFF decoded opaque non-zero RGB pixels");
    }

    const int maxEdge = 256;
    const int ow = info.orientedWidth;
    const int oh = info.orientedHeight;
    int tw = ow, th = oh;
    if (std::max(ow, oh) > maxEdge) {
        if (ow >= oh) {
            tw = maxEdge;
            th = std::max(1, static_cast<int>((uint64_t(oh) * maxEdge + ow / 2) / ow));
        } else {
            th = maxEdge;
            tw = std::max(1, static_cast<int>((uint64_t(ow) * maxEdge + oh / 2) / oh));
        }
    }
    std::vector<uint8_t> thumb(static_cast<size_t>(tw * th * 4), 0);
    rawlab::decodeTiffThumbnail8(externalPath, info, tw, th, thumb.data(), static_cast<size_t>(tw) * 4u);
#if defined(RAWLAB_TEST_TIFF_LCMS)
    if (!info.iccProfile.empty()) {
        rawlab::convertRgba8ToSrgb(
            thumb.data(), static_cast<size_t>(tw), static_cast<size_t>(th),
            static_cast<size_t>(tw) * 4u, info.iccProfile.data(), info.iccProfile.size());
    }
#endif
    size_t thumbNonZero = 0;
    for (int i = 0; i < tw * th; ++i) {
        if ((thumb[i * 4] | thumb[i * 4 + 1] | thumb[i * 4 + 2]) != 0) ++thumbNonZero;
    }
    RAWLAB_CHECK(thumbNonZero > 0, "external TIFF thumbnail decoded non-zero RGB pixels");

    std::cout << "EXTERNAL_TIFF_OK path=" << externalPath
              << " size=" << info.width << "x" << info.height
              << " oriented=" << info.orientedWidth << "x" << info.orientedHeight
              << " bits=" << info.bitDepth
              << " spp=" << info.samplesPerPixel
              << " planar=" << info.planarConfig
              << " orientation=" << info.orientation
              << " iccBytes=" << info.iccProfile.size()
              << " nonZeroPixels=" << nonZeroPixels << "/" << totalPixels
              << " meanRgb=" << (sumR / totalPixels) << "," << (sumG / totalPixels) << "," << (sumB / totalPixels)
              << " thumb=" << tw << "x" << th << " thumbNonZero=" << thumbNonZero << "\n";
}

}

int main(int argc, char** argv) {
    try {
        TempDir dir("rawlab-tiff-raster-tests");
        testDecodeMatrixAndOrientations(dir.path);
        testEofIfd0AndExifOrientation(dir.path);
        testMultiIfdAndRejectionContracts(dir.path);
#if defined(RAWLAB_TEST_TIFF_LCMS)
        testRgba8IccValidationAndConversion(dir.path);
#endif
        if (argc > 1 && argv[1] && *argv[1]) {
            verifyExternalTiff(argv[1]);
        }
        return ::rawlab::test::exitCode();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
