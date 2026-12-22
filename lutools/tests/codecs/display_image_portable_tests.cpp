#include "test_harness.h"
#include "codecs/raster/display_image.h"
#include "codecs/raster/icc_profiles.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <jpeglib.h>
#include <spng.h>
#include <tiffio.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using rawlab::test::checkPass;
using Bytes = std::vector<uint8_t>;

struct TempDir {
    std::filesystem::path path;
    explicit TempDir(const char* prefix) {
        path = std::filesystem::temp_directory_path() /
               (std::string(prefix) + "-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void writeFile(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    RAWLAB_REQUIRE(static_cast<bool>(out), "open fixture file for writing");
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    RAWLAB_REQUIRE(static_cast<bool>(out), "flush fixture file");
}

Bytes buildExifOrientationTiff(uint16_t orientation) {
    Bytes b;
    auto put16 = [&](uint16_t v) {
        b.push_back(static_cast<uint8_t>(v & 0xff));
        b.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    };
    auto put32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xff));
    };
    b.push_back('I'); b.push_back('I');
    put16(42);
    put32(8);
    put16(1);
    put16(274);
    put16(3);
    put32(1);
    put16(orientation);
    put16(0);
    put32(0);
    return b;
}

Bytes encodeJpegBytes(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgb,
                      int quality = 100, J_COLOR_SPACE colorSpace = JCS_RGB,
                      int components = 3, const Bytes* icc = nullptr,
                      uint16_t orientation = 0, bool splitIccIntoTwo = false) {
    jpeg_compress_struct cinfo{};
    jpeg_error_mgr jerr{};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    unsigned char* memBuf = nullptr;
    unsigned long memSize = 0;
    jpeg_mem_dest(&cinfo, &memBuf, &memSize);

    cinfo.image_width = width;
    cinfo.image_height = height;
    cinfo.input_components = components;
    cinfo.in_color_space = colorSpace;
    jpeg_set_defaults(&cinfo);
    if (colorSpace == JCS_RGB && components == 3) {
        jpeg_set_quality(&cinfo, quality, TRUE);
        cinfo.comp_info[0].h_samp_factor = 1;
        cinfo.comp_info[0].v_samp_factor = 1;
    }
    jpeg_start_compress(&cinfo, TRUE);

    if (orientation > 0) {
        Bytes app1 = {'E', 'x', 'i', 'f', 0, 0};
        const auto tiff = buildExifOrientationTiff(orientation);
        app1.insert(app1.end(), tiff.begin(), tiff.end());
        jpeg_write_marker(&cinfo, JPEG_APP0 + 1, app1.data(), static_cast<unsigned int>(app1.size()));
    }
    if (icc && !icc->empty()) {
        if (splitIccIntoTwo && icc->size() >= 2) {
            const size_t half = icc->size() / 2;
            for (int seg = 1; seg <= 2; ++seg) {
                Bytes app2{'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0,
                           static_cast<uint8_t>(seg), 2};
                const size_t start = seg == 1 ? 0 : half;
                const size_t end = seg == 1 ? half : icc->size();
                app2.insert(app2.end(), icc->begin() + static_cast<std::ptrdiff_t>(start),
                            icc->begin() + static_cast<std::ptrdiff_t>(end));
                jpeg_write_marker(&cinfo, JPEG_APP0 + 2, app2.data(), static_cast<unsigned int>(app2.size()));
            }
        } else {
            jpeg_write_icc_profile(&cinfo, icc->data(), static_cast<unsigned int>(icc->size()));
        }
    }

    const size_t rowStride = static_cast<size_t>(width) * static_cast<size_t>(components);
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = const_cast<JSAMPROW>(rgb.data() + static_cast<size_t>(cinfo.next_scanline) * rowStride);
        jpeg_write_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    Bytes result(memBuf, memBuf + memSize);
    std::free(memBuf);
    return result;
}

Bytes encodePngBytes(uint32_t width, uint32_t height, uint8_t bitDepth, uint8_t colorType,
                     const void* pixels, size_t pixelBytes, const Bytes* icc = nullptr) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    RAWLAB_REQUIRE(ctx != nullptr, "allocate spng encoder");
    RAWLAB_REQUIRE(spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1) == 0, "spng encode to buffer");

    spng_ihdr ihdr{};
    ihdr.width = width;
    ihdr.height = height;
    ihdr.bit_depth = bitDepth;
    ihdr.color_type = colorType;
    RAWLAB_REQUIRE(spng_set_ihdr(ctx.get(), &ihdr) == 0, "spng set ihdr");

    Bytes iccCopy;
    if (icc && !icc->empty()) {
        iccCopy = *icc;
        spng_iccp iccp{};
        std::strcpy(iccp.profile_name, "ICC");
        iccp.profile = reinterpret_cast<char*>(iccCopy.data());
        iccp.profile_len = iccCopy.size();
        RAWLAB_REQUIRE(spng_set_iccp(ctx.get(), &iccp) == 0, "spng set iccp");
    }

    const int err = spng_encode_image(ctx.get(), pixels, pixelBytes, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    RAWLAB_REQUIRE(err == 0, std::string("spng encode image: ") + spng_strerror(err));

    size_t outLen = 0;
    int bufErr = 0;
    void* outBuf = spng_get_png_buffer(ctx.get(), &outLen, &bufErr);
    RAWLAB_REQUIRE(bufErr == 0 && outBuf != nullptr && outLen > 0, "spng get png buffer");
    Bytes result(static_cast<uint8_t*>(outBuf), static_cast<uint8_t*>(outBuf) + outLen);
    std::free(outBuf);
    return result;
}

Bytes insertPngChunk(const Bytes& png, const char type[4], const Bytes& payload) {
    RAWLAB_REQUIRE(png.size() >= 33, "png large enough for chunk insertion");
    Bytes chunk;
    auto put32 = [&](uint32_t v) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            chunk.push_back(static_cast<uint8_t>((v >> shift) & 0xff));
        }
    };
    put32(static_cast<uint32_t>(payload.size()));
    chunk.insert(chunk.end(), type, type + 4);
    chunk.insert(chunk.end(), payload.begin(), payload.end());
    const uint32_t crc = static_cast<uint32_t>(crc32(0, chunk.data() + 4, static_cast<uInt>(chunk.size() - 4)));
    put32(crc);

    Bytes result = png;
    result.insert(result.begin() + 33, chunk.begin(), chunk.end());
    return result;
}

void writeTiffFile(const std::filesystem::path& path, uint32_t width, uint32_t height,
                   uint16_t bitDepth, uint16_t samplesPerPixel, uint16_t photometric,
                   uint16_t orientation, const void* pixels, const Bytes* icc = nullptr,
                   const char* software = nullptr) {
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(path.string().c_str(), "wl"), TIFFClose);
    RAWLAB_REQUIRE(tif != nullptr, "open libtiff for writing");
    TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, height);
    TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, bitDepth);
    TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, samplesPerPixel);
    TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, photometric);
    TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, static_cast<uint16_t>(PLANARCONFIG_CONTIG));
    TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, static_cast<uint16_t>(COMPRESSION_NONE));
    TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, orientation);
    TIFFSetField(tif.get(), TIFFTAG_SAMPLEFORMAT, static_cast<uint16_t>(SAMPLEFORMAT_UINT));
    if (photometric == PHOTOMETRIC_RGB && samplesPerPixel == 4) {
        uint16_t extra = EXTRASAMPLE_UNASSALPHA;
        TIFFSetField(tif.get(), TIFFTAG_EXTRASAMPLES, static_cast<uint16_t>(1), &extra);
    }
    if (icc && !icc->empty()) {
        TIFFSetField(tif.get(), TIFFTAG_ICCPROFILE, static_cast<uint32_t>(icc->size()), icc->data());
    }
    if (software && *software) {
        TIFFSetField(tif.get(), TIFFTAG_SOFTWARE, software);
    }
    const size_t rowBytes = static_cast<size_t>(width) * samplesPerPixel * (bitDepth / 8u);
    const auto* base = static_cast<const uint8_t*>(pixels);
    for (uint32_t y = 0; y < height; ++y) {
        std::vector<uint8_t> row(base + static_cast<size_t>(y) * rowBytes,
                                 base + static_cast<size_t>(y + 1) * rowBytes);
        RAWLAB_REQUIRE(TIFFWriteScanline(tif.get(), row.data(), y, 0) == 1, "write tiff scanline");
    }
}

void testOrientations(const std::filesystem::path& dir) {
    const std::vector<uint8_t> patternRgb = {
        255, 0, 0,     0, 255, 0,
        0, 0, 255,     255, 255, 255,
        32, 64, 96,    160, 128, 96,
    };
    std::vector<uint16_t> patternRgb16(6 * 3);
    for (size_t i = 0; i < patternRgb16.size(); ++i) {
        patternRgb16[i] = static_cast<uint16_t>(i * 3331u + 1234u);
    }
    constexpr std::array<std::array<size_t, 6>, 8> kOrder{{
        {0, 1, 2, 3, 4, 5}, {1, 0, 3, 2, 5, 4}, {5, 4, 3, 2, 1, 0}, {4, 5, 2, 3, 0, 1},
        {0, 2, 4, 1, 3, 5}, {4, 2, 0, 5, 3, 1}, {5, 3, 1, 4, 2, 0}, {1, 3, 5, 0, 2, 4},
    }};

    const Bytes basePng8 = encodePngBytes(2, 3, 8, SPNG_COLOR_TYPE_TRUECOLOR, patternRgb.data(), patternRgb.size());
    const Bytes basePng16 = encodePngBytes(2, 3, 16, SPNG_COLOR_TYPE_TRUECOLOR,
                                           patternRgb16.data(), patternRgb16.size() * sizeof(uint16_t));

    for (uint16_t ori = 1; ori <= 8; ++ori) {
        const uint32_t expectedW = ori >= 5 ? 3 : 2;
        const uint32_t expectedH = ori >= 5 ? 2 : 3;

        const auto jpgPath = dir / ("ori-" + std::to_string(ori) + ".jpg");
        writeFile(jpgPath, encodeJpegBytes(2, 3, patternRgb, 100, JCS_RGB, 3, nullptr, ori));
        {
#if !defined(_WIN32)
            sony2fuji::resetDisplayImageDecodeCount();
#endif
            sony2fuji::OwnedPixelBuffer buf;
            const auto st = sony2fuji::loadDisplayImage(jpgPath.string().c_str(), buf);
            checkPass(st == sony2fuji::RenderStatus::Ok && buf.width == expectedW && buf.height == expectedH &&
                          buf.format == sony2fuji::PixelBufferFormat::RGBA8,
                      "JPEG orientation " + std::to_string(ori) + " geometry and RGBA8");
#if !defined(_WIN32)
            checkPass(sony2fuji::displayImageDecodeCount() == 1,
                      "JPEG orientation " + std::to_string(ori) + " single decode count");
#endif
        }

        const auto png8Path = dir / ("ori8-" + std::to_string(ori) + ".png");
        writeFile(png8Path, insertPngChunk(basePng8, "eXIf", buildExifOrientationTiff(ori)));
        {
#if !defined(_WIN32)
            sony2fuji::resetDisplayImageDecodeCount();
#endif
            sony2fuji::OwnedPixelBuffer buf;
            const auto st = sony2fuji::loadDisplayImage(png8Path.string().c_str(), buf);
            bool exact = st == sony2fuji::RenderStatus::Ok && buf.width == expectedW && buf.height == expectedH &&
                         buf.format == sony2fuji::PixelBufferFormat::RGBA8;
            for (size_t i = 0; exact && i < 6; ++i) {
                const auto* px = static_cast<const uint8_t*>(buf.data) + i * 4;
                const size_t srcIdx = kOrder[ori - 1][i];
                exact = px[0] == patternRgb[srcIdx * 3] && px[1] == patternRgb[srcIdx * 3 + 1] &&
                        px[2] == patternRgb[srcIdx * 3 + 2] && px[3] == 255;
            }
            checkPass(exact, "PNG8 orientation " + std::to_string(ori) + " exact pixels");
#if !defined(_WIN32)
            checkPass(sony2fuji::displayImageDecodeCount() == 1,
                      "PNG8 orientation " + std::to_string(ori) + " single decode count");
#endif
        }

        const auto png16Path = dir / ("ori16-" + std::to_string(ori) + ".png");
        writeFile(png16Path, insertPngChunk(basePng16, "eXIf", buildExifOrientationTiff(ori)));
        {
            sony2fuji::OwnedPixelBuffer buf;
            const auto st = sony2fuji::loadDisplayImage(png16Path.string().c_str(), buf);
            bool exact = st == sony2fuji::RenderStatus::Ok && buf.width == expectedW && buf.height == expectedH &&
                         buf.format == sony2fuji::PixelBufferFormat::RGBA16;
            for (size_t i = 0; exact && i < 6; ++i) {
                const auto* px = static_cast<const uint16_t*>(buf.data) + i * 4;
                const size_t srcIdx = kOrder[ori - 1][i];
                exact = px[0] == patternRgb16[srcIdx * 3] && px[1] == patternRgb16[srcIdx * 3 + 1] &&
                        px[2] == patternRgb16[srcIdx * 3 + 2] && px[3] == 65535;
            }
            checkPass(exact, "PNG16 orientation " + std::to_string(ori) + " exact 16-bit pixels");
        }

        const auto tif8Path = dir / ("ori8-" + std::to_string(ori) + ".tif");
        writeTiffFile(tif8Path, 2, 3, 8, 3, PHOTOMETRIC_RGB, ori, patternRgb.data());
        {
            sony2fuji::OwnedPixelBuffer buf;
            const auto st = sony2fuji::loadDisplayImage(tif8Path.string().c_str(), buf);
            bool exact = st == sony2fuji::RenderStatus::Ok && buf.width == expectedW && buf.height == expectedH &&
                         buf.format == sony2fuji::PixelBufferFormat::RGBA8;
            for (size_t i = 0; exact && i < 6; ++i) {
                const auto* px = static_cast<const uint8_t*>(buf.data) + i * 4;
                const size_t srcIdx = kOrder[ori - 1][i];
                exact = px[0] == patternRgb[srcIdx * 3] && px[1] == patternRgb[srcIdx * 3 + 1] &&
                        px[2] == patternRgb[srcIdx * 3 + 2] && px[3] == 255;
            }
            checkPass(exact, "TIFF8 orientation " + std::to_string(ori) + " exact pixels");
        }

        const auto tif16Path = dir / ("ori16-" + std::to_string(ori) + ".tif");
        writeTiffFile(tif16Path, 2, 3, 16, 3, PHOTOMETRIC_RGB, ori, patternRgb16.data());
        {
            sony2fuji::OwnedPixelBuffer buf;
            const auto st = sony2fuji::loadDisplayImage(tif16Path.string().c_str(), buf);
            bool exact = st == sony2fuji::RenderStatus::Ok && buf.width == expectedW && buf.height == expectedH &&
                         buf.format == sony2fuji::PixelBufferFormat::RGBA16;
            for (size_t i = 0; exact && i < 6; ++i) {
                const auto* px = static_cast<const uint16_t*>(buf.data) + i * 4;
                const size_t srcIdx = kOrder[ori - 1][i];
                exact = px[0] == patternRgb16[srcIdx * 3] && px[1] == patternRgb16[srcIdx * 3 + 1] &&
                        px[2] == patternRgb16[srcIdx * 3 + 2] && px[3] == 65535;
            }
            checkPass(exact, "TIFF16 orientation " + std::to_string(ori) + " exact 16-bit pixels");
        }
    }
}

void testIccAndCicpColorConversion(const std::filesystem::path& dir) {
    const Bytes p3Icc = sony2fuji::iccProfileBytes(sony2fuji::ExportColorSpace::DisplayP3);
    const Bytes adobeIcc = sony2fuji::iccProfileBytes(sony2fuji::ExportColorSpace::AdobeRGB);
    RAWLAB_REQUIRE(!p3Icc.empty() && !adobeIcc.empty(), "build Display P3 and AdobeRGB ICC profiles");

    const std::vector<uint8_t> solidP3 = {204, 51, 26, 204, 51, 26, 204, 51, 26, 204, 51, 26};
    const std::vector<uint8_t> solidAdobe = {40, 200, 50, 40, 200, 50, 40, 200, 50, 40, 200, 50};

    const auto p3Jpg = dir / "p3-split-icc.jpg";
    writeFile(p3Jpg, encodeJpegBytes(2, 2, solidP3, 100, JCS_RGB, 3, &p3Icc, 1, true));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(p3Jpg.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr && px[0] > 215 && px[3] == 255,
                  "JPEG multi-segment Display P3 ICC converts accurately to sRGB");
    }

    const auto adobePng8 = dir / "adobe-rgb8.png";
    writeFile(adobePng8, encodePngBytes(2, 2, 8, SPNG_COLOR_TYPE_TRUECOLOR, solidAdobe.data(), solidAdobe.size(), &adobeIcc));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(adobePng8.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr && px[0] < 10 && px[1] >= 198 && px[3] == 255,
                  "PNG8 AdobeRGB ICC converts accurately to sRGB");
    }

    const std::vector<uint16_t> solidP3_16 = {52428, 13107, 6682, 52428, 13107, 6682};
    const auto p3Png16 = dir / "p3-16.png";
    writeFile(p3Png16, encodePngBytes(2, 1, 16, SPNG_COLOR_TYPE_TRUECOLOR,
                                      solidP3_16.data(), solidP3_16.size() * sizeof(uint16_t), &p3Icc));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(p3Png16.string().c_str(), buf);
        const auto* px = static_cast<const uint16_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && buf.format == sony2fuji::PixelBufferFormat::RGBA16 &&
                      px != nullptr && px[0] > 55000 && px[3] == 65535,
                  "PNG16 Display P3 ICC converts accurately to 16-bit sRGB");
    }

    const auto p3Tif16 = dir / "p3-16.tif";
    writeTiffFile(p3Tif16, 2, 1, 16, 3, PHOTOMETRIC_RGB, 1, solidP3_16.data(), &p3Icc);
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(p3Tif16.string().c_str(), buf);
        const auto* px = static_cast<const uint16_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && buf.format == sony2fuji::PixelBufferFormat::RGBA16 &&
                      px != nullptr && px[0] > 55000 && px[3] == 65535,
                  "TIFF16 Display P3 ICC converts accurately to 16-bit sRGB");
    }

    const Bytes baseSdrPng = encodePngBytes(2, 2, 8, SPNG_COLOR_TYPE_TRUECOLOR, solidP3.data(), solidP3.size());
    const auto cicpSrgb = dir / "cicp-srgb.png";
    writeFile(cicpSrgb, insertPngChunk(baseSdrPng, "cICP", {1, 13, 0, 1}));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(cicpSrgb.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr &&
                      px[0] == 204 && px[1] == 51 && px[2] == 26 && px[3] == 255,
                  "PNG8 cICP sRGB decodes bit-exact");
    }

#if !defined(_WIN32)
    const auto cicpP3 = dir / "cicp-p3.png";
    writeFile(cicpP3, insertPngChunk(baseSdrPng, "cICP", {12, 13, 0, 1}));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(cicpP3.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr && px[0] > 215 && px[3] == 255,
                  "PNG8 cICP Display P3 converts to sRGB without iCCP");
    }

    const auto cicp709 = dir / "cicp-709.png";
    writeFile(cicp709, insertPngChunk(baseSdrPng, "cICP", {1, 1, 0, 1}));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(cicp709.string().c_str(), buf);
        checkPass(st == sony2fuji::RenderStatus::Ok && buf.width == 2 && buf.height == 2,
                  "PNG8 cICP Rec.709 converts to sRGB without iCCP");
    }
#endif

    for (const auto& hdrChunk : std::vector<std::pair<const char*, Bytes>>{
             {"cICP", {9, 16, 0, 1}},
             {"cICP", {9, 18, 0, 1}},
             {"cICP", {1, 13, 0}},
             {"mDCv", Bytes(24, 0)},
             {"cLLi", Bytes(8, 0)},
             {"acTL", Bytes(8, 0)}}) {
        const auto badPath = dir / (std::string("reject-") + hdrChunk.first + "-" +
                                    std::to_string(hdrChunk.second.front()) + ".png");
        writeFile(badPath, insertPngChunk(baseSdrPng, hdrChunk.first, hdrChunk.second));
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(badPath.string().c_str(), buf);
        checkPass(st == sony2fuji::RenderStatus::Unsupported && buf.data == nullptr,
                  std::string("PNG rejects ") + hdrChunk.first);
    }
}

void testRejectionsAndSpecialContainers(const std::filesystem::path& dir) {
    const std::vector<uint8_t> transRgba8 = {255, 0, 0, 255, 0, 255, 0, 128};
    const auto transPng8 = dir / "trans8.png";
    writeFile(transPng8, encodePngBytes(2, 1, 8, SPNG_COLOR_TYPE_TRUECOLOR_ALPHA, transRgba8.data(), transRgba8.size()));
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(transPng8.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported &&
                      buf.data == nullptr,
                  "Transparent PNG8 is rejected");
    }

    const std::vector<uint16_t> transRgba16Host = {65535, 0, 0, 65535, 0, 65535, 0, 65534};
    const auto transPng16 = dir / "trans16.png";
    writeFile(transPng16, encodePngBytes(2, 1, 16, SPNG_COLOR_TYPE_TRUECOLOR_ALPHA,
                                         transRgba16Host.data(), transRgba16Host.size() * sizeof(uint16_t)));
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(transPng16.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported &&
                      buf.data == nullptr,
                  "Transparent PNG16 is rejected");
    }

    const std::vector<uint8_t> grayBytes = {64, 192};
    const auto grayPng = dir / "gray8.png";
    writeFile(grayPng, encodePngBytes(2, 1, 8, SPNG_COLOR_TYPE_GRAYSCALE, grayBytes.data(), grayBytes.size()));
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(grayPng.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported,
                  "Grayscale PNG8 is rejected");
    }

#if defined(TEST_FIXTURE_DIR)
    {
        const auto realGainMap = std::filesystem::path(TEST_FIXTURE_DIR) / "hdr" / "apple-legacy-macos26.jpg";
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(realGainMap.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported &&
                      buf.data == nullptr,
                  "Real HDR gain-map JPEG fixture is rejected");
    }
#endif

    const std::vector<uint8_t> rgb2x1 = {100, 120, 140, 80, 90, 100};
#if !defined(__APPLE__)
    const Bytes plainPng = encodePngBytes(2, 1, 8, SPNG_COLOR_TYPE_TRUECOLOR, rgb2x1.data(), rgb2x1.size());
    static constexpr char kXmpText[] = "XML:com.adobe.xmp\0\0\0\0\0<x:xmpmeta xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\"/>";
    const auto gainPng = dir / "gainmap-itxt.png";
    writeFile(gainPng, insertPngChunk(plainPng, "iTXt", Bytes(kXmpText, kXmpText + sizeof(kXmpText) - 1)));
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(gainPng.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported,
                  "Gain-map PNG iTXt is rejected");
    }
#endif

    const Bytes plainJpg = encodeJpegBytes(2, 1, rgb2x1, 95);
    const std::string xmpPayload = std::string("http://ns.adobe.com/xap/1.0/\0", 29) +
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\"/>"
        "</rdf:RDF></x:xmpmeta>";
    const uint16_t segLen = static_cast<uint16_t>(xmpPayload.size() + 2);
    Bytes app1 = {0xff, 0xe1, static_cast<uint8_t>(segLen >> 8), static_cast<uint8_t>(segLen & 0xff)};
    app1.insert(app1.end(), xmpPayload.begin(), xmpPayload.end());

    Bytes orphanJpg = plainJpg;
    orphanJpg.insert(orphanJpg.begin() + 2, app1.begin(), app1.end());
    const auto orphanJpgPath = dir / "orphan-xmp.jpg";
    writeFile(orphanJpgPath, orphanJpg);
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(orphanJpgPath.string().c_str(), buf) == sony2fuji::RenderStatus::Ok &&
                      buf.width == 2 && buf.height == 1,
                  "Single-stream JPEG with orphan hdrgm XMP decodes as SDR");
    }

#if !defined(__APPLE__)
    Bytes dualGainJpg = orphanJpg;
    dualGainJpg.insert(dualGainJpg.end(), plainJpg.begin(), plainJpg.end());
    const auto dualGainJpgPath = dir / "dual-gainmap.jpg";
    writeFile(dualGainJpgPath, dualGainJpg);
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(dualGainJpgPath.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported &&
                      buf.data == nullptr,
                  "Dual-stream gain-map JPEG is rejected");
    }
#endif

    const std::vector<uint8_t> cmykBytes = {0, 32, 64, 16};
    const auto cmykTif = dir / "cmyk.tif";
    writeTiffFile(cmykTif, 1, 1, 8, 4, PHOTOMETRIC_SEPARATED, 1, cmykBytes.data());
    {
        sony2fuji::OwnedPixelBuffer buf;
        checkPass(sony2fuji::loadDisplayImage(cmykTif.string().c_str(), buf) == sony2fuji::RenderStatus::Unsupported &&
                      buf.data == nullptr,
                  "CMYK TIFF is rejected");
    }

    const auto sigmaPath = dir / "sigma-pair.tif";
    {
        std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(sigmaPath.string().c_str(), "wl"), TIFFClose);
        RAWLAB_REQUIRE(tif != nullptr, "open Sigma TIFF");
        TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 300u);
        TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 200u);
        TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, uint16_t(16));
        TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
        TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
        TIFFSetField(tif.get(), TIFFTAG_SOFTWARE, "SIGMA Photo Pro 6.9.0");
        std::vector<uint16_t> row16(300 * 3, 25000);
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
        RAWLAB_REQUIRE(TIFFWriteDirectory(tif.get()) == 1, "write Sigma IFD1");
    }
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(sigmaPath.string().c_str(), buf);
        checkPass(st == sony2fuji::RenderStatus::Ok && buf.width == 300 && buf.height == 200 &&
                      buf.format == sony2fuji::PixelBufferFormat::RGBA16,
                  "Sigma Photo Pro 16-bit TIFF pair imports primary RGBA16 image");
    }

    {
        sony2fuji::OwnedPixelBuffer stale;
        stale.data = std::malloc(4);
        stale.sizeBytes = 4;
        stale.width = 1;
        stale.height = 1;
        stale.strideBytes = 4;
        stale.format = sony2fuji::PixelBufferFormat::RGBA8;
        uint32_t sw = 99, sh = 88;
        checkPass(sony2fuji::loadDisplayPreview(orphanJpgPath.string().c_str(), 0, stale, &sw, &sh) ==
                          sony2fuji::RenderStatus::InvalidArgument &&
                      stale.data == nullptr && sw == 0 && sh == 0,
                  "loadDisplayPreview edge=0 returns InvalidArgument and clears stale outputs");
        checkPass(sony2fuji::loadDisplayImage("", stale) == sony2fuji::RenderStatus::InvalidArgument &&
                      stale.data == nullptr,
                  "Empty path returns InvalidArgument");
        checkPass(sony2fuji::loadDisplayImage((dir / "missing.jpg").string().c_str(), stale) ==
                      sony2fuji::RenderStatus::IoError,
                  "Missing file returns IoError");
    }
}

void testPreviewDownscaleAndDecodeCount(const std::filesystem::path& dir) {
    std::vector<uint8_t> img640x480(640 * 480 * 3);
    for (uint32_t y = 0; y < 480; ++y) {
        for (uint32_t x = 0; x < 640; ++x) {
            const size_t idx = (static_cast<size_t>(y) * 640 + x) * 3;
            img640x480[idx + 0] = static_cast<uint8_t>((x * 255) / 639);
            img640x480[idx + 1] = static_cast<uint8_t>((y * 255) / 479);
            img640x480[idx + 2] = 128;
        }
    }
    const auto largeJpg = dir / "large-ori6.jpg";
    writeFile(largeJpg, encodeJpegBytes(640, 480, img640x480, 95, JCS_RGB, 3, nullptr, 6));
    {
#if !defined(_WIN32)
        sony2fuji::resetDisplayImageDecodeCount();
#endif
        sony2fuji::OwnedPixelBuffer prev;
        uint32_t srcW = 0, srcH = 0;
        const auto st = sony2fuji::loadDisplayPreview(largeJpg.string().c_str(), 160, prev, &srcW, &srcH);
        checkPass(st == sony2fuji::RenderStatus::Ok &&
                      prev.format == sony2fuji::PixelBufferFormat::RGBA8 &&
                      srcW == 480 && srcH == 640 &&
                      prev.width == 120 && prev.height == 160,
                  "loadDisplayPreview 640x480 ori=6 JPEG produces 120x160 RGBA8 with 480x640 source dims");
#if !defined(_WIN32)
        checkPass(sony2fuji::displayImageDecodeCount() == 1,
                  "loadDisplayPreview large JPEG performs exactly 1 decode");
#endif
    }

    std::vector<uint8_t> png16Data(32 * 16 * 6, 0x80);
    const auto png16Path = dir / "prev16.png";
    writeFile(png16Path, encodePngBytes(32, 16, 16, SPNG_COLOR_TYPE_TRUECOLOR, png16Data.data(), png16Data.size()));
    {
#if !defined(_WIN32)
        sony2fuji::resetDisplayImageDecodeCount();
#endif
        sony2fuji::OwnedPixelBuffer prev;
        uint32_t srcW = 0, srcH = 0;
        const auto st = sony2fuji::loadDisplayPreview(png16Path.string().c_str(), 16, prev, &srcW, &srcH);
        checkPass(st == sony2fuji::RenderStatus::Ok &&
                      prev.format == sony2fuji::PixelBufferFormat::RGBA8 &&
                      srcW == 32 && srcH == 16 &&
                      prev.width == 16 && prev.height == 8,
                  "loadDisplayPreview 16-bit PNG returns downscaled RGBA8");
#if !defined(_WIN32)
        checkPass(sony2fuji::displayImageDecodeCount() == 1,
                  "loadDisplayPreview 16-bit PNG performs exactly 1 decode");
#endif
    }

    if (const char* heicEnv = std::getenv("RAWLAB_TEST_SDR_HEIC"); heicEnv && *heicEnv) {
#if !defined(_WIN32)
        sony2fuji::resetDisplayImageDecodeCount();
#endif
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(heicEnv, buf);
        checkPass(st == sony2fuji::RenderStatus::Ok && buf.width > 0 && buf.height > 0 &&
                      buf.format == sony2fuji::PixelBufferFormat::RGBA8,
                  "External SDR HEIC decodes cleanly via loadDisplayImage");
#if !defined(_WIN32)
        checkPass(sony2fuji::displayImageDecodeCount() == 1,
                  "External SDR HEIC performs exactly 1 decode");
#endif
    }
}

void writeConstantCompressedTiff(const std::filesystem::path& path, uint32_t width, uint32_t height,
                                 uint16_t bitDepth, uint16_t compression, const void* rowData) {
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(TIFFOpen(path.string().c_str(), "wl"), TIFFClose);
    RAWLAB_REQUIRE(tif != nullptr, "open large libtiff for writing");
    TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, width);
    TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, height);
    TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, bitDepth);
    TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, uint16_t(3));
    TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, uint16_t(PHOTOMETRIC_RGB));
    TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, uint16_t(PLANARCONFIG_CONTIG));
    TIFFSetField(tif.get(), TIFFTAG_COMPRESSION, compression);
    if (compression == COMPRESSION_ADOBE_DEFLATE) {
        TIFFSetField(tif.get(), TIFFTAG_ZIPQUALITY, 1);
    }
    TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, uint32_t(64));
    TIFFSetField(tif.get(), TIFFTAG_ORIENTATION, uint16_t(1));
    TIFFSetField(tif.get(), TIFFTAG_SAMPLEFORMAT, uint16_t(SAMPLEFORMAT_UINT));
    const size_t rowBytes = static_cast<size_t>(width) * 3u * (bitDepth / 8u);
    std::vector<uint8_t> row(rowBytes);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(row.data(), rowData, rowBytes);
        RAWLAB_REQUIRE(TIFFWriteScanline(tif.get(), row.data(), y, 0) == 1, "write large tiff scanline");
    }
}

void testLargeDesktopTiffLimits(const std::filesystem::path& dir) {
    const auto largeTif16 = dir / "desktop-33mp-16bit.tif";
    std::vector<uint16_t> row16(6000u * 3u);
    for (size_t x = 0; x < 6000u; ++x) {
        row16[x * 3u + 0u] = 50000u;
        row16[x * 3u + 1u] = 30000u;
        row16[x * 3u + 2u] = 10000u;
    }
    writeConstantCompressedTiff(largeTif16, 6000u, 5500u, 16u, COMPRESSION_ADOBE_DEFLATE, row16.data());
    {
        sony2fuji::OwnedPixelBuffer prev;
        uint32_t srcW = 0, srcH = 0;
        const auto st = sony2fuji::loadDisplayPreview(largeTif16.string().c_str(), 256u, prev, &srcW, &srcH);
        const auto* px = static_cast<const uint8_t*>(prev.data);
        const bool colorOk = px != nullptr &&
                             std::abs(int(px[0]) - 195) <= 2 &&
                             std::abs(int(px[1]) - 117) <= 2 &&
                             std::abs(int(px[2]) - 39) <= 2 &&
                             px[3] == 255;
        checkPass(st == sony2fuji::RenderStatus::Ok &&
                      prev.format == sony2fuji::PixelBufferFormat::RGBA8 &&
                      srcW == 6000u && srcH == 5500u &&
                      prev.width == 256u && prev.height == 235u && colorOk,
                  "Desktop 33 MP 16-bit TIFF decodes preview within kMaxDisplayPixels");
    }

#if !defined(__APPLE__) && !defined(_WIN32)
    const auto largeTif8 = dir / "desktop-129mp-8bit.tif";
    std::vector<uint8_t> row8(16000u * 3u, 0x80u);
    writeConstantCompressedTiff(largeTif8, 16000u, 8064u, 8u, COMPRESSION_PACKBITS, row8.data());
    {
        sony2fuji::OwnedPixelBuffer prev;
        uint32_t srcW = 0, srcH = 0;
        const auto st = sony2fuji::loadDisplayPreview(largeTif8.string().c_str(), 256u, prev, &srcW, &srcH);
        const auto* px = static_cast<const uint8_t*>(prev.data);
        checkPass(st == sony2fuji::RenderStatus::Ok &&
                      prev.format == sony2fuji::PixelBufferFormat::RGBA8 &&
                      srcW == 16000u && srcH == 8064u &&
                      prev.width == 256u && prev.height == 129u &&
                      px != nullptr && px[0] == 0x80u && px[1] == 0x80u && px[2] == 0x80u && px[3] == 255u,
                  "Desktop 129 MP 8-bit TIFF decodes preview within kMaxDisplayPixels");
    }
#endif
}

Bytes buildDcfAdobeExifTiff(bool includeColorimetricTags, uint16_t colorSpace, bool includeR03) {
    Bytes t{'I', 'I', 42, 0, 8, 0, 0, 0};
    auto put16 = [](Bytes& dst, uint16_t v) {
        dst.push_back(static_cast<uint8_t>(v & 0xff));
        dst.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    };
    auto put32 = [](Bytes& dst, uint32_t v) {
        for (int i = 0; i < 4; ++i) dst.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xff));
    };
    auto putEntry = [&](Bytes& dst, uint16_t tag, uint16_t type, uint32_t count, uint32_t val) {
        put16(dst, tag);
        put16(dst, type);
        put32(dst, count);
        put32(dst, val);
    };

    const uint16_t n0 = static_cast<uint16_t>(2 + (includeColorimetricTags ? 2 : 0));
    const uint32_t ifd0End = 8u + 2u + uint32_t(n0) * 12u + 4u;
    Bytes extra0;
    uint32_t wpOff = 0, primOff = 0;
    if (includeColorimetricTags) {
        wpOff = ifd0End;
        for (uint32_t v : {313u, 1000u, 329u, 1000u}) put32(extra0, v);
        primOff = ifd0End + static_cast<uint32_t>(extra0.size());
        for (uint32_t v : {64u, 100u, 33u, 100u, 21u, 100u, 71u, 100u, 15u, 100u, 6u, 100u}) put32(extra0, v);
    }
    const uint32_t exifOff = ifd0End + static_cast<uint32_t>(extra0.size());

    put16(t, n0);
    putEntry(t, 0x0112, 3, 1, 1);
    if (includeColorimetricTags) {
        putEntry(t, 0x013e, 5, 2, wpOff);
        putEntry(t, 0x013f, 5, 6, primOff);
    }
    putEntry(t, 0x8769, 4, 1, exifOff);
    put32(t, 0);
    t.insert(t.end(), extra0.begin(), extra0.end());

    const uint16_t ne = static_cast<uint16_t>(1 + (includeR03 ? 1 : 0) + (includeColorimetricTags ? 1 : 0));
    const uint32_t exifEnd = exifOff + 2u + uint32_t(ne) * 12u + 4u;
    Bytes extraE;
    uint32_t gammaOff = 0;
    if (includeColorimetricTags) {
        gammaOff = exifEnd;
        put32(extraE, 22u);
        put32(extraE, 10u);
    }
    const uint32_t interopOff = exifEnd + static_cast<uint32_t>(extraE.size());

    put16(t, ne);
    putEntry(t, 0xa001, 3, 1, colorSpace);
    if (includeR03) putEntry(t, 0xa005, 4, 1, interopOff);
    if (includeColorimetricTags) putEntry(t, 0xa500, 5, 1, gammaOff);
    put32(t, 0);
    t.insert(t.end(), extraE.begin(), extraE.end());

    if (includeR03) {
        put16(t, 1);
        const uint32_t r03 = uint32_t('R') | (uint32_t('0') << 8) | (uint32_t('3') << 16);
        putEntry(t, 0x0001, 2, 4, r03);
        put32(t, 0);
    }
    return t;
}

Bytes spliceExifApp1(const Bytes& jpeg, const Bytes& tiffPayload) {
    RAWLAB_REQUIRE(jpeg.size() >= 4 && jpeg[0] == 0xff && jpeg[1] == 0xd8, "valid JPEG SOI");
    size_t bodyStart = 2;
    if (jpeg.size() >= 6 && jpeg[2] == 0xff && jpeg[3] == 0xe0) {
        const uint16_t app0Len = static_cast<uint16_t>((uint16_t(jpeg[4]) << 8) | jpeg[5]);
        if (4u + app0Len <= jpeg.size()) bodyStart = 4u + app0Len;
    }
    const uint16_t segLen = static_cast<uint16_t>(2u + 6u + tiffPayload.size());
    Bytes out{0xff, 0xd8, 0xff, 0xe1, static_cast<uint8_t>(segLen >> 8), static_cast<uint8_t>(segLen & 0xff),
              'E', 'x', 'i', 'f', 0, 0};
    out.insert(out.end(), tiffPayload.begin(), tiffPayload.end());
    out.insert(out.end(), jpeg.begin() + static_cast<std::ptrdiff_t>(bodyStart), jpeg.end());
    return out;
}

void testExifColorimetricAndDcfR03AdobeRgb(const std::filesystem::path& dir) {
#if !defined(_WIN32)
    std::vector<uint8_t> rgb(8u * 8u * 3u);
    for (size_t i = 0; i < 64; ++i) {
        rgb[i * 3 + 0] = 150;
        rgb[i * 3 + 1] = 200;
        rgb[i * 3 + 2] = 100;
    }
    const Bytes plainJpeg = encodeJpegBytes(8, 8, rgb, 100, JCS_RGB, 3);

    // 1. CIPA DC-008 camera Adobe RGB JPEG (WhitePoint + PrimaryChromaticities + Gamma + R03, no ICC APP2)
    const auto dcfFullPath = dir / "dcf-adobe-full.jpg";
    writeFile(dcfFullPath, spliceExifApp1(plainJpeg, buildDcfAdobeExifTiff(true, 65535, true)));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(dcfFullPath.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr &&
                      std::abs(int(px[0]) - 123) <= 3 &&
                      std::abs(int(px[1]) - 201) <= 3 &&
                      std::abs(int(px[2]) - 92) <= 3 &&
                      px[3] == 255,
                  "Camera Exif colorimetric + DCF R03 JPEG without APP2 ICC converts Adobe RGB to sRGB");
    }

    // 2. Embedded sRGB ICC APP2 takes precedence over Exif Adobe RGB tags
    const Bytes srgbIcc = sony2fuji::iccProfileBytes(sony2fuji::ExportColorSpace::sRGB);
    const Bytes iccJpeg = encodeJpegBytes(8, 8, rgb, 100, JCS_RGB, 3, &srgbIcc);
    const auto iccWinsPath = dir / "dcf-adobe-overridden-by-srgb-icc.jpg";
    writeFile(iccWinsPath, spliceExifApp1(iccJpeg, buildDcfAdobeExifTiff(true, 65535, true)));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(iccWinsPath.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr &&
                      std::abs(int(px[0]) - 150) <= 3 &&
                      std::abs(int(px[1]) - 200) <= 3 &&
                      std::abs(int(px[2]) - 100) <= 3,
                  "Embedded APP2 sRGB ICC profile overrides Exif Adobe RGB fallback tags");
    }

#if !defined(__APPLE__)
    // 3. DCF R03-only Exif JPEG (ColorSpace=65535 + InteropIndex=R03 without WhitePoint/PrimaryChromaticities)
    const auto r03OnlyPath = dir / "dcf-r03-only.jpg";
    writeFile(r03OnlyPath, spliceExifApp1(plainJpeg, buildDcfAdobeExifTiff(false, 65535, true)));
    {
        sony2fuji::OwnedPixelBuffer buf;
        const auto st = sony2fuji::loadDisplayImage(r03OnlyPath.string().c_str(), buf);
        const auto* px = static_cast<const uint8_t*>(buf.data);
        checkPass(st == sony2fuji::RenderStatus::Ok && px != nullptr &&
                      std::abs(int(px[0]) - 123) <= 3 &&
                      std::abs(int(px[1]) - 201) <= 3 &&
                      std::abs(int(px[2]) - 92) <= 3,
                  "Portable decoder honors DCF R03 Adobe RGB tag even without WhitePoint/PrimaryChromaticities");
    }
#endif
#else
    (void)dir;
#endif
}

}

int main() {
    TempDir dir("rawlab-display-portable");
    testOrientations(dir.path);
    testIccAndCicpColorConversion(dir.path);
    testExifColorimetricAndDcfR03AdobeRgb(dir.path);
    testRejectionsAndSpecialContainers(dir.path);
    testPreviewDownscaleAndDecodeCount(dir.path);
    testLargeDesktopTiffLimits(dir.path);
    if (rawlab::test::failureCount() == 0) {
        std::cout << "PASS display_image_portable_tests\n";
    }
    return rawlab::test::exitCode();
}
