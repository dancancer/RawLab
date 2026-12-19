#include "test_harness.h"

#include "domain/effects/chroma_denoise.h"
#include "domain/recipe/edit_recipe_params.h"
#include "codecs/raster/icc_profiles.h"
#include "domain/color/photo_gamut.h"
#include "domain/color/photo_lut_contract.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline.h"
#include "codecs/raster/tiff_ifd.h"
#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/common.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/raw_processor.h"

#ifdef __APPLE__
#include <objc/message.h>
#endif

#include <jpeglib.h>
#include <spng.h>
#include <tiffio.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using rawlab::test::require;
using namespace sony2fuji;

struct TempDir {
    fs::path path;
    TempDir() {
        const auto base = fs::temp_directory_path() / "rawlab_wide_gamut_tests";
        fs::create_directories(base);
        path = base / ("run_" + std::to_string(std::rand()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<uint8_t> readFileBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    require(in.good(), "failed to read file: " + p.string(), __FILE__, __LINE__);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {});
}

uint32_t readBE32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::set<std::string> readPngChunkTypes(const std::vector<uint8_t>& png) {
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    require(png.size() >= 8 && std::memcmp(png.data(), kSig, 8) == 0, "invalid PNG signature", __FILE__, __LINE__);
    std::set<std::string> chunks;
    size_t pos = 8;
    while (pos + 12 <= png.size()) {
        const uint32_t len = readBE32(png.data() + pos);
        const std::string type(reinterpret_cast<const char*>(png.data() + pos + 4), 4);
        chunks.insert(type);
        pos += 12u + size_t(len);
        if (type == "IEND") break;
    }
    return chunks;
}

struct DecodedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<RGB> encoded; // [0, 1] in file's native TRC
    std::vector<uint8_t> icc;
};

DecodedImage decodeJpegRaw(const fs::path& path) {
    const auto bytes = readFileBytes(path);
    jpeg_decompress_struct cinfo{};
    jpeg_error_mgr jerr{};
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, bytes.data(), static_cast<unsigned long>(bytes.size()));
    jpeg_save_markers(&cinfo, JPEG_APP0 + 2, 0xFFFF);
    require(jpeg_read_header(&cinfo, TRUE) == JPEG_HEADER_OK, "jpeg_read_header failed", __FILE__, __LINE__);

    uint8_t* iccPtr = nullptr;
    unsigned int iccLen = 0;
    if (jpeg_read_icc_profile(&cinfo, &iccPtr, &iccLen)) {
        // freed below
    }
    cinfo.out_color_space = JCS_RGB;
    require(jpeg_start_decompress(&cinfo), "jpeg_start_decompress failed", __FILE__, __LINE__);

    DecodedImage out;
    out.width = cinfo.output_width;
    out.height = cinfo.output_height;
    if (iccPtr && iccLen > 0) {
        out.icc.assign(iccPtr, iccPtr + iccLen);
        std::free(iccPtr);
    }
    out.encoded.resize(size_t(out.width) * out.height);
    std::vector<uint8_t> rowBuf(size_t(out.width) * cinfo.output_components);
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW ptr = rowBuf.data();
        jpeg_read_scanlines(&cinfo, &ptr, 1);
        const uint32_t y = cinfo.output_scanline - 1;
        for (uint32_t x = 0; x < out.width; ++x) {
            out.encoded[size_t(y) * out.width + x] = RGB(
                rowBuf[size_t(x) * 3 + 0] / 255.0f,
                rowBuf[size_t(x) * 3 + 1] / 255.0f,
                rowBuf[size_t(x) * 3 + 2] / 255.0f);
        }
    }
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    return out;
}

DecodedImage decodePng16Raw(const fs::path& path) {
    const auto bytes = readFileBytes(path);
    spng_ctx* ctx = spng_ctx_new(0);
    require(ctx != nullptr, "spng_ctx_new failed", __FILE__, __LINE__);
    require(spng_set_png_buffer(ctx, bytes.data(), bytes.size()) == 0, "spng_set_png_buffer failed", __FILE__, __LINE__);

    spng_ihdr ihdr{};
    require(spng_get_ihdr(ctx, &ihdr) == 0, "spng_get_ihdr failed", __FILE__, __LINE__);
    spng_iccp iccp{};
    DecodedImage out;
    if (spng_get_iccp(ctx, &iccp) == 0 && iccp.profile && iccp.profile_len > 0) {
        const auto* raw = reinterpret_cast<const uint8_t*>(iccp.profile);
        out.icc.assign(raw, raw + iccp.profile_len);
    }
    out.width = ihdr.width;
    out.height = ihdr.height;
    size_t imgSize = 0;
    require(spng_decoded_image_size(ctx, SPNG_FMT_RGBA16, &imgSize) == 0, "spng_decoded_image_size failed", __FILE__, __LINE__);
    std::vector<uint16_t> raw16(imgSize / sizeof(uint16_t));
    require(spng_decode_image(ctx, raw16.data(), imgSize, SPNG_FMT_RGBA16, 0) == 0, "spng_decode_image failed", __FILE__, __LINE__);
    spng_ctx_free(ctx);

    out.encoded.resize(size_t(out.width) * out.height);
    for (size_t i = 0; i < out.encoded.size(); ++i) {
        out.encoded[i] = RGB(
            raw16[i * 4 + 0] / 65535.0f,
            raw16[i * 4 + 1] / 65535.0f,
            raw16[i * 4 + 2] / 65535.0f);
    }
    return out;
}

struct TiffDecoded : DecodedImage {
    uint16_t exifColorSpace = 0;
};

TiffDecoded decodeTiff16Raw(const fs::path& path) {
    TiffDecoded out;
    const auto bytes = readFileBytes(path);
    sony2fuji::tiff::Reader reader(bytes.data(), bytes.size());
    uint64_t off0 = 0;
    require(reader.header(off0, false, 42), "tiff header", __FILE__, __LINE__);
    sony2fuji::tiff::Directory dir0;
    require(reader.directory(off0, dir0), "tiff dir0", __FILE__, __LINE__);
    uint64_t exifIfdOff = 0;
    reader.entries(dir0, [&](const sony2fuji::tiff::Entry& e) -> bool {
        if (e.tag == 0x8769u) exifIfdOff = e.value;
        return true;
    });
    if (exifIfdOff != 0) {
        sony2fuji::tiff::Directory exifDir;
        if (reader.directory(exifIfdOff, exifDir)) {
            reader.entries(exifDir, [&](const sony2fuji::tiff::Entry& e) -> bool {
                if (e.tag == 0xA001u) out.exifColorSpace = static_cast<uint16_t>(e.value);
                return true;
            });
        }
    }

    TIFF* tif = TIFFOpen(path.string().c_str(), "r");
    require(tif != nullptr, "TIFFOpen failed", __FILE__, __LINE__);
    uint32_t w = 0, h = 0;
    uint16_t bps = 0, spp = 0;
    require(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w) == 1 &&
            TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h) == 1 &&
            TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps) == 1 &&
            TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp) == 1,
            "TIFF dimensions/format tags missing", __FILE__, __LINE__);
    require(bps == 16 && spp == 3, "TIFF must be 16-bit RGB", __FILE__, __LINE__);
    uint32_t iccLen = 0;
    void* iccPtr = nullptr;
    if (TIFFGetField(tif, TIFFTAG_ICCPROFILE, &iccLen, &iccPtr) == 1 && iccPtr && iccLen > 0) {
        const auto* raw = static_cast<const uint8_t*>(iccPtr);
        out.icc.assign(raw, raw + iccLen);
    }
    out.width = w;
    out.height = h;
    out.encoded.resize(size_t(w) * h);
    std::vector<uint16_t> scanline(size_t(w) * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        require(TIFFReadScanline(tif, scanline.data(), y) >= 0, "TIFFReadScanline failed", __FILE__, __LINE__);
        for (uint32_t x = 0; x < w; ++x) {
            out.encoded[size_t(y) * w + x] = RGB(
                scanline[size_t(x) * 3 + 0] / 65535.0f,
                scanline[size_t(x) * 3 + 1] / 65535.0f,
                scanline[size_t(x) * 3 + 2] / 65535.0f);
        }
    }
    TIFFClose(tif);
    return out;
}

RGB decodedEncodedToLinearSrgb(const RGB& enc, ExportColorSpace cs) {
    const TargetGamut tg = targetGamutFromExportColorSpace(cs);
    const RGB linTgt(
        decodeTargetTrc(enc.r, tg),
        decodeTargetTrc(enc.g, tg),
        decodeTargetTrc(enc.b, tg));
    return applyGamutMat3(linTgt, targetToSrgbMatrix(tg));
}

struct LabColor {
    double L = 0, a = 0, b = 0;
};

LabColor linearSrgbToLab(const RGB& srgbLin) {
    const double r = srgbLin.r;
    const double g = srgbLin.g;
    const double b = srgbLin.b;
    const double X = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.950470;
    const double Y = (0.2126729 * r + 0.7151522 * g + 0.0721750 * b) / 1.000000;
    const double Z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.088830;
    auto f = [](double t) {
        constexpr double eps = 216.0 / 24389.0;
        constexpr double kappa = 24389.0 / 27.0;
        return t > eps ? std::cbrt(t) : (kappa * t + 16.0) / 116.0;
    };
    const double fx = f(X), fy = f(Y), fz = f(Z);
    return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

double ciede2000(const LabColor& c1, const LabColor& c2) {
    constexpr double kPi = 3.14159265358979323846;
    const double C1 = std::hypot(c1.a, c1.b);
    const double C2 = std::hypot(c2.a, c2.b);
    const double Cbar = 0.5 * (C1 + C2);
    const double Cbar7 = std::pow(Cbar, 7.0);
    const double G = 0.5 * (1.0 - std::sqrt(Cbar7 / (Cbar7 + std::pow(25.0, 7.0))));
    const double a1p = (1.0 + G) * c1.a;
    const double a2p = (1.0 + G) * c2.a;
    const double C1p = std::hypot(a1p, c1.b);
    const double C2p = std::hypot(a2p, c2.b);
    auto hp = [&](double b, double ap) {
        if (b == 0.0 && ap == 0.0) return 0.0;
        double h = std::atan2(b, ap) * 180.0 / kPi;
        return h < 0.0 ? h + 360.0 : h;
    };
    const double h1p = hp(c1.b, a1p);
    const double h2p = hp(c2.b, a2p);
    const double dLp = c2.L - c1.L;
    const double dCp = C2p - C1p;
    double dhp = 0.0;
    if (C1p * C2p > 0.0) {
        double dh = h2p - h1p;
        if (dh > 180.0) dh -= 360.0;
        else if (dh < -180.0) dh += 360.0;
        dhp = dh;
    }
    const double dHp = 2.0 * std::sqrt(C1p * C2p) * std::sin((dhp * kPi / 180.0) * 0.5);
    const double Lbp = 0.5 * (c1.L + c2.L);
    const double Cbp = 0.5 * (C1p + C2p);
    double hbp = h1p + h2p;
    if (C1p * C2p > 0.0) {
        if (std::abs(h1p - h2p) <= 180.0) hbp = 0.5 * (h1p + h2p);
        else hbp = (h1p + h2p < 360.0) ? 0.5 * (h1p + h2p + 360.0) : 0.5 * (h1p + h2p - 360.0);
    }
    const double T = 1.0 - 0.17 * std::cos((hbp - 30.0) * kPi / 180.0)
        + 0.24 * std::cos((2.0 * hbp) * kPi / 180.0)
        + 0.32 * std::cos((3.0 * hbp + 6.0) * kPi / 180.0)
        - 0.20 * std::cos((4.0 * hbp - 63.0) * kPi / 180.0);
    const double dTheta = 30.0 * std::exp(-std::pow((hbp - 275.0) / 25.0, 2.0));
    const double Cbp7 = std::pow(Cbp, 7.0);
    const double Rc = 2.0 * std::sqrt(Cbp7 / (Cbp7 + std::pow(25.0, 7.0)));
    const double L50 = (Lbp - 50.0) * (Lbp - 50.0);
    const double Sl = 1.0 + (0.015 * L50) / std::sqrt(20.0 + L50);
    const double Sc = 1.0 + 0.045 * Cbp;
    const double Sh = 1.0 + 0.015 * Cbp * T;
    const double Rt = -std::sin(2.0 * dTheta * kPi / 180.0) * Rc;
    return std::sqrt(
        (dLp / Sl) * (dLp / Sl) +
        (dCp / Sc) * (dCp / Sc) +
        (dHp / Sh) * (dHp / Sh) +
        Rt * (dCp / Sc) * (dHp / Sh));
}

void packRgba16(const std::vector<RGB>& src, std::vector<uint8_t>& outBytes) {
    outBytes.resize(src.size() * 8u);
    for (size_t i = 0; i < src.size(); ++i) {
        const float vals[3] = {src[i].r, src[i].g, src[i].b};
        for (int c = 0; c < 3; ++c) {
            const uint16_t u = static_cast<uint16_t>(std::lround(std::clamp(vals[c], 0.0f, 1.0f) * 65535.0));
            outBytes[i * 8 + c * 2 + 0] = static_cast<uint8_t>(u & 0xFFu);
            outBytes[i * 8 + c * 2 + 1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
        }
        outBytes[i * 8 + 6] = 0xFF;
        outBytes[i * 8 + 7] = 0xFF;
    }
}

void packRgb8(const std::vector<RGB>& src, std::vector<uint8_t>& outBytes) {
    outBytes.resize(src.size() * 3u);
    for (size_t i = 0; i < src.size(); ++i) {
        outBytes[i * 3 + 0] = static_cast<uint8_t>(std::lround(std::clamp(src[i].r, 0.0f, 1.0f) * 255.0));
        outBytes[i * 3 + 1] = static_cast<uint8_t>(std::lround(std::clamp(src[i].g, 0.0f, 1.0f) * 255.0));
        outBytes[i * 3 + 2] = static_cast<uint8_t>(std::lround(std::clamp(src[i].b, 0.0f, 1.0f) * 255.0));
    }
}

void testZeroDeltaSrgbLock(const TempDir& dir) {
    const int W = 32, H = 32;
    std::vector<uint8_t> rgb8(size_t(W) * H * 3u);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t idx = (size_t(y) * W + x) * 3u;
            rgb8[idx + 0] = static_cast<uint8_t>((x * 8) & 0xFF);
            rgb8[idx + 1] = static_cast<uint8_t>((y * 8) & 0xFF);
            rgb8[idx + 2] = static_cast<uint8_t>(((x + y) * 4) & 0xFF);
        }
    }

    for (ProcessingVersion pv : {ProcessingVersion::Legacy, ProcessingVersion::C5V2, ProcessingVersion::BasicV3}) {
        // Explicit CPU reference via ImageData + sRGB stage chain vs Pipeline::process(ExportColorSpace::sRGB)
        Pipeline pipeA, pipeB;
        pipeA.setGpuConfig(GpuMode::Off);
        pipeB.setGpuConfig(GpuMode::Off);
        require(pipeB.setProcessingVersion(pv) == RenderStatus::Ok, "setProcessingVersion", __FILE__, __LINE__);

        CanonicalEditState st;
        st.schemaVersion = 24;
        st.processingVersion = pv;
        st.rasterInput = true;
        st.exposureMode = RawExposureMode::Sensor;
        st.contrast = 1.15f;
        st.saturation = 1.2f;
        st.sCurve = 0.25f;
        st.outputSharpening = OutputSharpening::Standard;
        st.exportColorSpace = ExportColorSpace::sRGB;
        require(pipeA.applyEditState(st) == RenderStatus::Ok, "applyEditState v1-v3", __FILE__, __LINE__);

        auto makeReq = [&](RenderOutputTarget target, RenderOutputFormat fmt, const fs::path& p) {
            RenderParams rp = st.toRenderParams();
            rp.inputType = RenderInputType::Buffer;
            rp.inputPixelFormat = PixelBufferFormat::RGB8;
            rp.inputPixels = rgb8.data();
            rp.inputWidth = W;
            rp.inputHeight = H;
            rp.inputColorSpace = ColorSpace::sRGB;
            rp.inputIsLinear = false;
            rp.outputTarget = target;
            rp.outputFormat = fmt;
            rp.outputPath = p.string();
            rp.intent = RenderIntent::Final;
            return rp;
        };

        // Buffer RGB8 exactness
        OwnedPixelBuffer bufA{}, bufB{};
        RenderParams rpBufA = makeReq(RenderOutputTarget::Buffer, RenderOutputFormat::RGB8, {});
        require(pipeA.process(rpBufA, &bufA) == RenderStatus::Ok, "pipeA buffer v1-v3 failed", __FILE__, __LINE__);

        // Without applyEditState (pure legacy RenderParams default sRGB)
        RenderParams rpBufB;
        rpBufB.processingVersion = pv;
        rpBufB.inputType = RenderInputType::Buffer;
        rpBufB.inputPixelFormat = PixelBufferFormat::RGB8;
        rpBufB.inputPixels = rgb8.data();
        rpBufB.inputWidth = W;
        rpBufB.inputHeight = H;
        rpBufB.inputColorSpace = ColorSpace::sRGB;
        rpBufB.inputIsLinear = false;
        rpBufB.contrast = 1.15f;
        rpBufB.saturation = 1.2f;
        rpBufB.toneCurve = 0.25f;
        rpBufB.outputSharpening = OutputSharpening::Standard;
        rpBufB.outputTarget = RenderOutputTarget::Buffer;
        rpBufB.outputFormat = RenderOutputFormat::RGB8;
        rpBufB.intent = RenderIntent::Final;
        require(pipeB.process(rpBufB, &bufB) == RenderStatus::Ok, "pipeB buffer v1-v3 failed", __FILE__, __LINE__);
        require(bufA.sizeBytes == bufB.sizeBytes &&
                std::memcmp(bufA.data, bufB.data, bufA.sizeBytes) == 0,
                "v1-v3 sRGB buffer zero-delta lock failed", __FILE__, __LINE__);

        // JPEG, PNG, TIFF zero-delta byte check vs independent Pipeline without EditState (for JPEG/PNG)
        for (const auto& [ext, fmt] : std::vector<std::pair<std::string, RenderOutputFormat>>{
                 {".jpg", RenderOutputFormat::JPEG},
                 {".png", RenderOutputFormat::PNG},
                 {".tif", RenderOutputFormat::TIFF},
             }) {
            const fs::path pA = dir.path / ("zd_a_v" + std::to_string(static_cast<int>(pv)) + ext);
            const fs::path pB = dir.path / ("zd_b_v" + std::to_string(static_cast<int>(pv)) + ext);
            RenderParams rpA = makeReq(RenderOutputTarget::File, fmt, pA);
            RenderParams rpB = rpBufB;
            rpB.outputTarget = RenderOutputTarget::File;
            rpB.outputFormat = fmt;
            rpB.outputPath = pB.u8string();
            require(pipeA.process(rpA, nullptr) == RenderStatus::Ok, "zero-delta file A failed", __FILE__, __LINE__);
            require(pipeB.process(rpB, nullptr) == RenderStatus::Ok, "zero-delta file B failed", __FILE__, __LINE__);
            require(readFileBytes(pA) == readFileBytes(pB),
                    "v1-v3 sRGB output file must have 0-byte delta vs baseline for " + ext, __FILE__, __LINE__);
        }
    }
    std::cout << "PASS testZeroDeltaSrgbLock (v1-v3 JPEG/PNG/TIFF/RGB8)\n";
}

void testOutOfSrgbRetentionAcrossFormats(const TempDir& dir) {
    // Construct 16x16 ProPhoto linear input with patches strictly inside P3\sRGB, Adobe\sRGB, and ProPhoto\(P3 U Adobe)
    const int W = 16, H = 16;
    const std::vector<RGB> patches = {
        {0.55f, 0.12f, 0.08f}, // P3 saturated red (out of sRGB, in P3)
        {0.08f, 0.55f, 0.08f}, // Adobe/P3 saturated green
        {0.05f, 0.35f, 0.45f}, // Adobe saturated cyan-green
        {0.02f, 0.50f, 0.02f}, // ProPhoto deep emerald
        {0.55f, 0.03f, 0.40f}, // ProPhoto saturated magenta
        {0.02f, 0.25f, 0.65f}, // ProPhoto deep cyan-blue
        {0.30f, 0.30f, 0.30f}, // Neutral gray
    };
    std::vector<RGB> srcProPhoto(size_t(W) * H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t idx = size_t(y) * W + x;
            srcProPhoto[idx] = patches[(y / 4 + x / 4) % patches.size()];
        }
    }
    std::vector<uint8_t> rgb8;
    packRgb8(srcProPhoto, rgb8);

    for (ExportColorSpace cs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3,
                                ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        CanonicalEditState st;
        st.schemaVersion = 24;
        st.processingVersion = ProcessingVersion::FrontEndV4;
        st.exposureMode = RawExposureMode::Sensor;
        st.contrast = 1.05f;
        st.saturation = 1.0f;
        st.outputSharpening = OutputSharpening::Off;
        st.exportColorSpace = cs;
        require(pipe.applyEditState(st) == RenderStatus::Ok, "applyEditState wide gamut", __FILE__, __LINE__);

        auto runFmt = [&](RenderOutputFormat fmt, const fs::path& outPath) {
            RenderParams rp = st.toRenderParams();
            rp.inputType = RenderInputType::Buffer;
            rp.inputPixelFormat = PixelBufferFormat::RGB8;
            rp.inputPixels = rgb8.data();
            rp.inputWidth = W;
            rp.inputHeight = H;
            rp.inputColorSpace = ColorSpace::ProPhotoRGB;
            rp.inputIsLinear = true;
            rp.outputTarget = RenderOutputTarget::File;
            rp.outputFormat = fmt;
            rp.outputPath = outPath.u8string();
            rp.jpegQuality = 98;
            rp.intent = RenderIntent::Final;
            require(pipe.process(rp, nullptr) == RenderStatus::Ok, "wide-gamut export failed", __FILE__, __LINE__);
        };

        const std::string tag = exportColorSpaceName(cs);
        const fs::path jpgPath = dir.path / ("ret_" + tag + ".jpg");
        const fs::path pngPath = dir.path / ("ret_" + tag + ".png");
        const fs::path tifPath = dir.path / ("ret_" + tag + ".tif");
        runFmt(RenderOutputFormat::JPEG, jpgPath);
        runFmt(RenderOutputFormat::PNG, pngPath);
        runFmt(RenderOutputFormat::TIFF, tifPath);

        const auto expectedIcc = iccProfileBytes(cs);
        const DecodedImage jpgDec = decodeJpegRaw(jpgPath);
        const DecodedImage pngDec = decodePng16Raw(pngPath);
        const TiffDecoded tifDec = decodeTiff16Raw(tifPath);
        const auto pngChunks = readPngChunkTypes(readFileBytes(pngPath));

        require(jpgDec.icc == expectedIcc, "JPEG APP2 ICC mismatch for " + tag, __FILE__, __LINE__);
        if (cs != ExportColorSpace::sRGB) {
            require(pngDec.icc == expectedIcc, "PNG iCCP mismatch for " + tag, __FILE__, __LINE__);
            require(pngChunks.count("iCCP") == 1 && pngChunks.count("sRGB") == 0,
                    "Non-sRGB PNG must write iCCP and omit sRGB chunk", __FILE__, __LINE__);
        } else {
            require(pngChunks.count("sRGB") == 1 && pngChunks.count("iCCP") == 0,
                    "sRGB PNG must write sRGB chunk and omit iCCP", __FILE__, __LINE__);
        }
        require(tifDec.icc == expectedIcc, "TIFF Tag 34675 ICC mismatch for " + tag, __FILE__, __LINE__);
        require(tifDec.exifColorSpace == (cs == ExportColorSpace::sRGB ? 1u : 65535u),
                "TIFF ExifIFD:ColorSpace mismatch for " + tag, __FILE__, __LINE__);

        // Verify out-of-sRGB retention: decoded linear sRGB MUST contain negative channels on wide-gamut exports,
        // while sRGB export stays >= 0.0f.
        auto minLinearSrgbChannel = [&](const DecodedImage& d) {
            float m = 1.0f;
            for (const RGB& px : d.encoded) {
                const RGB sLin = decodedEncodedToLinearSrgb(px, cs);
                m = std::min({m, sLin.r, sLin.g, sLin.b});
            }
            return m;
        };
        const float minTif = minLinearSrgbChannel(tifDec);
        const float minPng = minLinearSrgbChannel(pngDec);
        const float minJpg = minLinearSrgbChannel(jpgDec);
        if (cs == ExportColorSpace::sRGB) {
            require(minTif >= -1e-4f && minPng >= -1e-4f, "sRGB export must stay within [0,1] linear sRGB", __FILE__, __LINE__);
        } else {
            require(minTif < -0.05f && minPng < -0.05f && minJpg < -0.04f,
                    "Wide-gamut " + tag + " must retain strictly out-of-sRGB pixels (minTif=" + std::to_string(minTif) + ")",
                    __FILE__, __LINE__);
        }
    }
    std::cout << "PASS testOutOfSrgbRetentionAcrossFormats (JPEG/PNG/TIFF + ICC/EXIF)\n";
}

void testBt709InGamutTolerances(const TempDir& dir) {
    // 24 ColorChecker + 8 SkinTones encoded inside BT.709 / sRGB linear
    const std::vector<RGB> inGamut = {
        // ColorChecker-24 approx sRGB
        {0.45f, 0.32f, 0.27f}, {0.76f, 0.59f, 0.51f}, {0.38f, 0.48f, 0.62f}, {0.34f, 0.42f, 0.26f},
        {0.52f, 0.50f, 0.69f}, {0.40f, 0.74f, 0.67f}, {0.84f, 0.49f, 0.17f}, {0.31f, 0.36f, 0.65f},
        {0.76f, 0.35f, 0.39f}, {0.37f, 0.24f, 0.42f}, {0.62f, 0.73f, 0.25f}, {0.88f, 0.64f, 0.18f},
        {0.22f, 0.25f, 0.59f}, {0.28f, 0.58f, 0.29f}, {0.69f, 0.20f, 0.24f}, {0.91f, 0.78f, 0.12f},
        {0.73f, 0.33f, 0.58f}, {0.03f, 0.52f, 0.65f}, {0.95f, 0.95f, 0.94f}, {0.78f, 0.78f, 0.78f},
        {0.63f, 0.63f, 0.63f}, {0.48f, 0.48f, 0.48f}, {0.33f, 0.33f, 0.33f}, {0.20f, 0.20f, 0.20f},
        // SkinTones-8
        {0.85f, 0.71f, 0.63f}, {0.80f, 0.64f, 0.54f}, {0.74f, 0.56f, 0.45f}, {0.66f, 0.48f, 0.37f},
        {0.57f, 0.40f, 0.30f}, {0.47f, 0.32f, 0.23f}, {0.38f, 0.25f, 0.18f}, {0.29f, 0.18f, 0.13f},
    };
    const int W = 8, H = 4; // 32 patches
    std::vector<uint8_t> rgba16;
    packRgba16(inGamut, rgba16);

    auto exportPatches = [&](ExportColorSpace cs) {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        CanonicalEditState st;
        st.schemaVersion = 24;
        st.processingVersion = ProcessingVersion::FrontEndV4;
        st.rasterInput = true;
        st.exposureMode = RawExposureMode::Sensor;
        st.exportColorSpace = cs;
        require(pipe.applyEditState(st) == RenderStatus::Ok, "bt709 tolerance state failed", __FILE__, __LINE__);

        const fs::path p = dir.path / ("bt709_" + std::string(exportColorSpaceName(cs)) + ".tif");
        RenderParams rp = st.toRenderParams();
        rp.inputType = RenderInputType::DisplayBuffer;
        rp.inputPixelFormat = PixelBufferFormat::RGBA16;
        rp.inputPixels = rgba16.data();
        rp.inputWidth = W;
        rp.inputHeight = H;
        rp.inputColorSpace = ColorSpace::sRGB;
        rp.inputIsLinear = false;
        rp.outputTarget = RenderOutputTarget::File;
        rp.outputFormat = RenderOutputFormat::TIFF;
        rp.outputPath = p.u8string();
        rp.intent = RenderIntent::Final;
        require(pipe.process(rp, nullptr) == RenderStatus::Ok, "bt709 export failed", __FILE__, __LINE__);
        return decodeTiff16Raw(p);
    };

    const auto srgbRef = exportPatches(ExportColorSpace::sRGB);
    const struct Bound {
        ExportColorSpace cs;
        double maxMeanDe;
        double maxPeakDe;
        double maxAbsChannel;
    } bounds[3] = {
        {ExportColorSpace::DisplayP3, 0.60, 2.00, 0.03},
        {ExportColorSpace::AdobeRGB, 0.80, 2.50, 0.04},
        {ExportColorSpace::ProPhotoRGB, 1.50, 3.50, 0.06},
    };
    for (const auto& b : bounds) {
        const auto dec = exportPatches(b.cs);
        double sumDe = 0.0, peakDe = 0.0, peakAbs = 0.0;
        for (size_t i = 0; i < 32; ++i) {
            const RGB rLin = decodedEncodedToLinearSrgb(srgbRef.encoded[i], ExportColorSpace::sRGB);
            const RGB tLin = decodedEncodedToLinearSrgb(dec.encoded[i], b.cs);
            const double de = ciede2000(linearSrgbToLab(rLin), linearSrgbToLab(tLin));
            sumDe += de;
            peakDe = std::max(peakDe, de);
            const RGB rSrgb(GammaConverter::applySRGBGamma(rLin.r), GammaConverter::applySRGBGamma(rLin.g), GammaConverter::applySRGBGamma(rLin.b));
            const RGB tSrgb(GammaConverter::applySRGBGamma(std::max(0.0f, tLin.r)), GammaConverter::applySRGBGamma(std::max(0.0f, tLin.g)), GammaConverter::applySRGBGamma(std::max(0.0f, tLin.b)));
            peakAbs = std::max({peakAbs, std::abs(double(rSrgb.r) - tSrgb.r), std::abs(double(rSrgb.g) - tSrgb.g), std::abs(double(rSrgb.b) - tSrgb.b)});
        }
        const double meanDe = sumDe / 32.0;
        std::cout << "BT.709-in-gamut " << exportColorSpaceName(b.cs)
                  << " meanDE2000=" << meanDe << " maxDE2000=" << peakDe
                  << " max|d|=" << peakAbs << "\n";
        require(meanDe <= b.maxMeanDe && peakDe <= b.maxPeakDe && peakAbs <= b.maxAbsChannel,
                std::string("BT.709 tolerance exceeded for ") + exportColorSpaceName(b.cs), __FILE__, __LINE__);
    }
    std::cout << "PASS testBt709InGamutTolerances\n";
}

void testAppendixAndCpuVsMetalParity(const TempDir& dir) {
    // 1. #21 Unbounded + wide-gamut Chroma Denoise CPU & Metal
    if (chromaDenoiseAvailable()) {
        ImageData img(128, 128);
        std::mt19937 rng(42);
        std::normal_distribution<float> noise(0.0f, 0.03f);
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                const float baseR = (x < 64) ? -0.15f : 1.25f;
                const float baseG = 0.45f;
                const float baseB = 0.30f;
                img.at(x, y) = {baseR + noise(rng), baseG + noise(rng), baseB + noise(rng)};
            }
        }
        ImageData cpuOut = img;
        ChromaDenoiseDiagnostics diag{};
        require(applyChromaDenoiseWorking(cpuOut, 1, &diag, GpuMode::Off, ExportColorSpace::ProPhotoRGB) == ErrorCode::Success,
                "chroma denoise ProPhotoRGB unbounded failed", __FILE__, __LINE__);
        float minR = 10.0f, maxR = -10.0f;
        for (const auto& px : cpuOut.pixels) {
            minR = std::min(minR, px.r);
            maxR = std::max(maxR, px.r);
        }
        require(minR < -0.05f && maxR > 1.15f,
                "#21 chroma_denoise must preserve <0 and >1 without premature [0,1] clamp", __FILE__, __LINE__);
    }

    // 2. #13 Luminosity curve & #26 Output sharpening use target luma
    auto makeCurveCfg = [](std::initializer_list<ToneCurvePoint> pts) {
        ToneCurveConfig cfg;
        cfg.mode = ToneCurveMode::Custom;
        cfg.count = static_cast<uint32_t>(pts.size());
        size_t idx = 0;
        for (const auto& pt : pts) cfg.points[idx++] = pt;
        return cfg;
    };
    // 2. Real DcpLook::apply(..., TargetGamut) & ContractLUTEvaluator wide-gamut retention
    {
        auto pushU32 = [](std::vector<uint8_t>& b, uint32_t v) {
            for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
        };
        auto pushF32 = [&](std::vector<uint8_t>& b, float v) {
            uint32_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            pushU32(b, bits);
        };
        auto pushF64 = [&](std::vector<uint8_t>& b, double v) {
            uint64_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
        };

        std::vector<uint8_t> rlook{'R', 'L', 'O', 'O', 'K', 'D', 'C', 'P'};
        for (uint32_t v : {1u, 0u, 0u, 2u, 2u, 2u, 4097u, 2u}) pushU32(rlook, v);
        // Identity input matrix
        for (int i = 0; i < 9; ++i) pushF64(rlook, (i % 4 == 0) ? 1.0 : 0.0);
        // Output matrix producing saturated cyan out-of-sRGB linear sRGB from [0,1] sensor RGB
        const std::array<double, 9> outMat = {1.25, -0.25, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
        for (double v : outMat) pushF64(rlook, v);
        pushF64(rlook, 1.0); // exposure
        for (int i = 0; i < 8; ++i) {
            pushF32(rlook, 0.0f);
            pushF32(rlook, 1.0f);
            pushF32(rlook, 1.0f);
        }
        for (int i = 0; i <= 4096; ++i) pushF64(rlook, static_cast<double>(i) / 4096.0);
        rlook.push_back('{');
        rlook.push_back('}');

        const fs::path rlookPath = dir.path / "wide_gamut_test.rlook";
        {
            std::ofstream out(rlookPath, std::ios::binary);
            out.write(reinterpret_cast<const char*>(rlook.data()), static_cast<std::streamsize>(rlook.size()));
        }
        const auto dcp = DcpLook::loadCached(rlookPath.u8string());
        require(dcp != nullptr, "failed to load test .rlook fixture", __FILE__, __LINE__);

        auto dispWorkingToLinearSrgb = [](const RGB& disp, TargetGamut tg) {
            const RGB linTgt(decodeSrgbWorkingTrc(disp.r), decodeSrgbWorkingTrc(disp.g), decodeSrgbWorkingTrc(disp.b));
            return (tg == TargetGamut::sRGB) ? linTgt : applyGamutMat3(linTgt, targetToSrgbMatrix(tg));
        };

        const RGB camCyan(0.10f, 0.85f, 0.70f); // output matrix yields linear sRGB (-0.1125, 0.85, 0.70)
        const RGB dcpSrgb = dispWorkingToLinearSrgb(dcp->apply(camCyan, TargetGamut::sRGB), TargetGamut::sRGB);
        const RGB dcpP3 = dispWorkingToLinearSrgb(dcp->apply(camCyan, TargetGamut::DisplayP3), TargetGamut::DisplayP3);
        const RGB dcpPro = dispWorkingToLinearSrgb(dcp->apply(camCyan, TargetGamut::ProPhotoRGB), TargetGamut::ProPhotoRGB);
        require(dcpSrgb.r >= -1e-5f, "DcpLook sRGB must clip out-of-sRGB cyan", __FILE__, __LINE__);
        require(dcpP3.r < -0.05f && dcpPro.r < -0.05f,
                "DcpLook DisplayP3/ProPhotoRGB must retain out-of-sRGB cyan excursion", __FILE__, __LINE__);

        const std::string contractCube =
            "#RawLabColorContract:{\"version\":1,\"input\":{\"space\":\"linear-srgb\",\"reference\":\"scene\",\"range\":\"full\"},"
            "\"output\":{\"space\":\"linear-srgb\",\"reference\":\"scene\",\"range\":\"full\"},"
            "\"interpolation\":\"linear\",\"base_rendering\":\"none\"}\n"
            "DOMAIN_MIN -0.5 -0.5 -0.5\n"
            "DOMAIN_MAX 1.5 1.5 1.5\n"
            "LUT_3D_SIZE 2\n"
            "-0.5 -0.5 -0.5\n"
            "1.5 -0.5 -0.5\n"
            "-0.5 1.5 -0.5\n"
            "1.5 1.5 -0.5\n"
            "-0.5 -0.5 1.5\n"
            "1.5 -0.5 1.5\n"
            "-0.5 1.5 1.5\n"
            "1.5 1.5 1.5\n";
        auto lut = std::make_shared<LUT3D>();
        require(lut->loadFromData(contractCube) == ErrorCode::Success && lut->hasColorContract(),
                "failed to parse contract .cube fixture", __FILE__, __LINE__);

        const RGB sceneCyan(-0.08f, 0.45f, 0.50f);
        const RGB lutSrgb = dispWorkingToLinearSrgb(ContractLUTEvaluator(lut, true, TargetGamut::sRGB).apply(sceneCyan), TargetGamut::sRGB);
        const RGB lutP3 = dispWorkingToLinearSrgb(ContractLUTEvaluator(lut, true, TargetGamut::DisplayP3).apply(sceneCyan), TargetGamut::DisplayP3);
        const RGB lutPro = dispWorkingToLinearSrgb(ContractLUTEvaluator(lut, true, TargetGamut::ProPhotoRGB).apply(sceneCyan), TargetGamut::ProPhotoRGB);
        require(lutSrgb.r >= -1e-5f, "ContractLUTEvaluator sRGB must clip negative linear sRGB", __FILE__, __LINE__);
        require(lutP3.r < -0.05f && lutPro.r < -0.05f,
                "ContractLUTEvaluator DisplayP3/ProPhotoRGB must retain out-of-sRGB excursion (srgb.r=" +
                std::to_string(lutSrgb.r) + " p3.r=" + std::to_string(lutP3.r) + " pro.r=" + std::to_string(lutPro.r) + ")",
                __FILE__, __LINE__);
    }

    // 3. CPU vs Metal GPU parity across all 4 color spaces with Tone + LumCurve + Chroma + OutputSharpen
    const fs::path dngPath = fs::path(TEST_FIXTURE_DIR) / "linear-uncompressed.dng";
    require(fs::exists(dngPath), "missing linear-uncompressed.dng fixture", __FILE__, __LINE__);

    for (ExportColorSpace cs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3,
                                ExportColorSpace::AdobeRGB, ExportColorSpace::ProPhotoRGB}) {
        CanonicalEditState st;
        st.schemaVersion = 24;
        st.processingVersion = ProcessingVersion::FrontEndV4;
        st.exposureMode = RawExposureMode::Scene;
        st.exposureEv = 0.2f;
        st.contrast = 1.1f;
        st.saturation = 1.15f;
        st.curveApplyToLuminosity = true;
        st.toneCurve = makeCurveCfg({{0.0, 0.0}, {0.5, 0.60}, {1.0, 1.0}});
        st.chromaDenoise = chromaDenoiseAvailable() ? 1 : 0;
        st.outputSharpening = OutputSharpening::Standard;
        st.exportColorSpace = cs;

        auto renderRaw = [&](GpuMode gpuMode, const fs::path& outPath, RenderOutputFormat fmt) -> RenderStatus {
            Pipeline pipe;
            pipe.setGpuConfig(gpuMode);
            const RenderStatus stApply = pipe.applyEditState(st);
            if (stApply != RenderStatus::Ok) return stApply;
            RenderParams rp = st.toRenderParams();
            rp.inputType = RenderInputType::Raw;
            rp.inputPath = dngPath.u8string();
            rp.outputTarget = RenderOutputTarget::File;
            rp.outputFormat = fmt;
            rp.outputPath = outPath.u8string();
            rp.jpegQuality = 95;
            rp.intent = RenderIntent::Final;
            return pipe.process(rp, nullptr);
        };

        const std::string tag = exportColorSpaceName(cs);
        for (const auto& [ext, fmt] : std::vector<std::pair<std::string, RenderOutputFormat>>{
                 {".png", RenderOutputFormat::PNG},
                 {".tif", RenderOutputFormat::TIFF},
                 {".jpg", RenderOutputFormat::JPEG},
             }) {
            const fs::path cpuPath = dir.path / ("parity_cpu_" + tag + ext);
            const fs::path gpuPath = dir.path / ("parity_gpu_" + tag + ext);
            require(renderRaw(GpuMode::Off, cpuPath, fmt) == RenderStatus::Ok,
                    "CPU export failed for " + tag + ext, __FILE__, __LINE__);
            const RenderStatus gpuStatus = renderRaw(GpuMode::Force, gpuPath, fmt);
            require(gpuStatus == RenderStatus::Ok || gpuStatus == RenderStatus::Unsupported,
                    "GpuMode::Force failed unexpectedly for " + tag + ext + " status=" +
                    std::to_string(static_cast<int>(gpuStatus)), __FILE__, __LINE__);
            if (gpuStatus == RenderStatus::Ok) {
                auto diffMax = [&](const DecodedImage& a, const DecodedImage& b) {
                    require(a.width == b.width && a.height == b.height, "dims mismatch", __FILE__, __LINE__);
                    float md = 0.0f;
                    for (size_t i = 0; i < a.encoded.size(); ++i) {
                        md = std::max({md,
                            std::abs(a.encoded[i].r - b.encoded[i].r),
                            std::abs(a.encoded[i].g - b.encoded[i].g),
                            std::abs(a.encoded[i].b - b.encoded[i].b)});
                    }
                    return md;
                };
                float md = 0.0f;
                if (fmt == RenderOutputFormat::PNG) md = diffMax(decodePng16Raw(cpuPath), decodePng16Raw(gpuPath));
                else if (fmt == RenderOutputFormat::TIFF) md = diffMax(decodeTiff16Raw(cpuPath), decodeTiff16Raw(gpuPath));
                else md = diffMax(decodeJpegRaw(cpuPath), decodeJpegRaw(gpuPath));
                std::cout << "CPU vs Metal parity [" << tag << ext << "] maxDiff=" << md << "\n";
                require(md <= 0.015f, "CPU vs Metal wide-gamut parity exceeded for " + tag + ext, __FILE__, __LINE__);
            }
        }

        // Also RGB8 direct GPU TPDF buffer parity
        Pipeline cpuPipe, gpuPipe;
        cpuPipe.setGpuConfig(GpuMode::Off);
        gpuPipe.setGpuConfig(GpuMode::Force);
        require(cpuPipe.applyEditState(st) == RenderStatus::Ok, "cpu state", __FILE__, __LINE__);
        require(gpuPipe.applyEditState(st) == RenderStatus::Ok, "gpu state", __FILE__, __LINE__);
        RenderParams rpBuf = st.toRenderParams();
        rpBuf.inputType = RenderInputType::Raw;
        rpBuf.inputPath = dngPath.u8string();
        rpBuf.outputTarget = RenderOutputTarget::Buffer;
        rpBuf.outputFormat = RenderOutputFormat::RGB8;
        rpBuf.intent = RenderIntent::Final;
        OwnedPixelBuffer cpuBuf{}, gpuBuf{};
        require(cpuPipe.process(rpBuf, &cpuBuf) == RenderStatus::Ok, "CPU RGB8 failed", __FILE__, __LINE__);
        const RenderStatus gpuBufStatus = gpuPipe.process(rpBuf, &gpuBuf);
        require(gpuBufStatus == RenderStatus::Ok || gpuBufStatus == RenderStatus::Unsupported,
                "GPU RGB8 GpuMode::Force unexpected failure status=" +
                std::to_string(static_cast<int>(gpuBufStatus)), __FILE__, __LINE__);
        if (gpuBufStatus == RenderStatus::Ok) {
            require(cpuBuf.sizeBytes == gpuBuf.sizeBytes, "RGB8 buffer size mismatch", __FILE__, __LINE__);
            int maxDn = 0;
            const auto* a = static_cast<const uint8_t*>(cpuBuf.data);
            const auto* b = static_cast<const uint8_t*>(gpuBuf.data);
            for (size_t i = 0; i < cpuBuf.sizeBytes; ++i) {
                maxDn = std::max(maxDn, std::abs(int(a[i]) - int(b[i])));
            }
            std::cout << "CPU vs Metal RGB8 TPDF parity [" << tag << "] maxDn=" << maxDn << "\n";
            require(maxDn <= 3, "CPU vs Metal RGB8 wide-gamut parity exceeded", __FILE__, __LINE__);
        }
    }

    // 4. D3D11 shader keyword/entry completeness check
    require(kD3DPhotoShader.find("dcpApplyLookPixelForGamut") != std::string::npos &&
            kD3DPhotoShader.find("gmCompressSceneForGamut") != std::string::npos &&
            kD3DPhotoShader.find("tcLuminosityLinearYWithLuma") != std::string::npos &&
            kD3DOutputPostShader.find("opSrgbWorkingToTargetTrc") != std::string::npos &&
            kD3DChromaShader.find("cdTargetToSrgbLin") != std::string::npos &&
            kD3DPhotoShader.find("d3dConvertDisplaySrgbToTarget") != std::string::npos,
            "D3D11 wide-gamut shader functions missing", __FILE__, __LINE__);

    std::cout << "PASS testAppendixAndCpuVsMetalParity\n";
}

void testV3SrgbChromaDenoiseZeroDelta(const TempDir& dir) {
    // Regression guard for Gate 2 Critical issue:
    // BasicV3 (v3) + ExportColorSpace::sRGB + upstream saturation=1.75 + chromaDenoise=1
    // pushes pixels outside [0,1] prior to chroma denoise. Pre-4B behavior clamped to [0,1]
    // before OpenCV BGR<->Lab; allowUnbounded=false MUST match pre-4B [0,1]-clamped baseline
    // with exact 0-delta on CPU and tight parity on Metal.
    constexpr int W = 128;
    constexpr int H = 384;

    if (chromaDenoiseAvailable()) {
        // Direct stage check on [0,1]-exceeding pixels (simulating upstream saturation=1.75).
        ImageData saturatedOutOfRange(W, H);
        std::mt19937 rng(1234);
        std::normal_distribution<float> noise(0.0f, 0.03f);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const bool left = (x < W / 2);
                const float r = (left ? 1.28f : -0.18f) + noise(rng);
                const float g = (left ? -0.14f : 0.92f) + noise(rng);
                const float b = 0.35f + noise(rng);
                saturatedOutOfRange.at(x, y) = {r, g, b};
            }
        }
        ImageData preClamped = saturatedOutOfRange;
        for (RGB& px : preClamped.pixels) {
            px.r = std::clamp(px.r, 0.0f, 1.0f);
            px.g = std::clamp(px.g, 0.0f, 1.0f);
            px.b = std::clamp(px.b, 0.0f, 1.0f);
        }

        ImageData v3Out = saturatedOutOfRange;
        ChromaDenoiseDiagnostics diagV3{}, diagBase{};
        require(applyChromaDenoiseWorking(v3Out, 1, &diagV3, GpuMode::Off, ExportColorSpace::sRGB, /*allowUnbounded=*/false) == ErrorCode::Success,
                "v3 clamped chroma denoise failed", __FILE__, __LINE__);
        require(applyChromaDenoiseWorking(preClamped, 1, &diagBase, GpuMode::Off, ExportColorSpace::sRGB, /*allowUnbounded=*/false) == ErrorCode::Success,
                "pre-clamped baseline chroma denoise failed", __FILE__, __LINE__);
        require(diagV3.confidence > 0.0f && diagV3.flatTiles >= 8 && diagV3.applied,
                "v3 chroma denoise test buffer must trigger noise estimator", __FILE__, __LINE__);

        float maxV3Delta = 0.0f;
        float minVal = 10.0f, maxVal = -10.0f;
        for (size_t i = 0; i < v3Out.pixels.size(); ++i) {
            const RGB& a = v3Out.pixels[i];
            const RGB& b = preClamped.pixels[i];
            minVal = std::min({minVal, a.r, a.g, a.b});
            maxVal = std::max({maxVal, a.r, a.g, a.b});
            maxV3Delta = std::max({maxV3Delta, std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
        }
        require(minVal >= 0.0f && maxVal <= 1.0f && maxV3Delta == 0.0f,
                "BasicV3 sRGB chroma denoise must match [0,1]-clamped baseline with exact 0-delta", __FILE__, __LINE__);

        // Verify allowUnbounded=true (FrontEndV4) preserves out-of-[0,1] values rather than clipping.
        ImageData v4Out = saturatedOutOfRange;
        require(applyChromaDenoiseWorking(v4Out, 1, nullptr, GpuMode::Off, ExportColorSpace::sRGB, /*allowUnbounded=*/true) == ErrorCode::Success,
                "v4 unbounded sRGB chroma denoise failed", __FILE__, __LINE__);
        float minV4 = 10.0f, maxV4 = -10.0f;
        for (const RGB& px : v4Out.pixels) {
            minV4 = std::min({minV4, px.r, px.g, px.b});
            maxV4 = std::max({maxV4, px.r, px.g, px.b});
        }
        require(minV4 < -0.05f && maxV4 > 1.15f,
                "FrontEndV4 chroma denoise must keep <0 and >1 excursions when allowUnbounded=true", __FILE__, __LINE__);

        // Verify CPU vs Metal parity on identical 128x384 two-tone noisy wide-gamut buffer (FrontEndV4, allowUnbounded=true).
        ImageData v4Metal = v4Out;
        // Re-create input before CPU denoise:
        ImageData noisyV4(W, H);
        for (size_t i = 0; i < noisyV4.pixels.size(); ++i) {
            const int x = static_cast<int>(i % W);
            const RGB base = (x < W / 2) ? RGB(0.88f, -0.05f, -0.02f) : RGB(-0.05f, 0.80f, 0.14f);
            noisyV4.pixels[i] = neutralDisplayFromLinearSrgb(
                RGB(base.r + noise(rng), base.g + noise(rng), base.b + noise(rng)), true, TargetGamut::sRGB);
        }
        ImageData cpuTwo = noisyV4;
        ImageData metalTwo = noisyV4;
        require(applyChromaDenoiseWorking(cpuTwo, 1, nullptr, GpuMode::Off, ExportColorSpace::sRGB, true) == ErrorCode::Success,
                "two-tone CPU chroma denoise failed", __FILE__, __LINE__);
        const ErrorCode metalErr = applyChromaDenoiseWorking(metalTwo, 1, nullptr, GpuMode::Force, ExportColorSpace::sRGB, true);
        require(metalErr == ErrorCode::Success || metalErr == ErrorCode::Unsupported,
                "two-tone Metal chroma denoise unexpected error", __FILE__, __LINE__);
        if (metalErr == ErrorCode::Success) {
            float md = 0.0f;
            for (size_t i = 0; i < cpuTwo.pixels.size(); ++i) {
                md = std::max({md,
                    std::abs(cpuTwo.pixels[i].r - metalTwo.pixels[i].r),
                    std::abs(cpuTwo.pixels[i].g - metalTwo.pixels[i].g),
                    std::abs(cpuTwo.pixels[i].b - metalTwo.pixels[i].b)});
            }
            std::cout << "Two-tone FrontEndV4 sRGB chroma=1 CPU vs Metal maxDiff=" << md << "\n";
            require(md <= 5e-3f, "Two-tone FrontEndV4 sRGB CPU vs Metal chroma denoise drift", __FILE__, __LINE__);
        }
    }

    // End-to-end Pipeline check: BasicV3 + sRGB + saturation=1.75 + chromaDenoise=1 (CPU & Metal).
    std::vector<uint8_t> rgb8(size_t(W) * H * 3u);
    std::mt19937 bufRng(99);
    std::uniform_int_distribution<int> jitter(-8, 8);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t idx = (size_t(y) * W + size_t(x)) * 3u;
            const bool half = (x < W / 2);
            const int rBase = half ? 235 : 25;
            const int gBase = half ? 25 : 225;
            const int bBase = half ? 20 : 210;
            rgb8[idx + 0] = static_cast<uint8_t>(std::clamp(rBase + jitter(bufRng), 0, 255));
            rgb8[idx + 1] = static_cast<uint8_t>(std::clamp(gBase + jitter(bufRng), 0, 255));
            rgb8[idx + 2] = static_cast<uint8_t>(std::clamp(bBase + jitter(bufRng), 0, 255));
        }
    }

    auto makeV3SatParams = [&](RenderOutputTarget target, RenderOutputFormat fmt, const fs::path& outPath) {
        RenderParams rp{};
        rp.inputType = RenderInputType::Buffer;
        rp.inputPixels = rgb8.data();
        rp.inputWidth = W;
        rp.inputHeight = H;
        rp.inputPixelFormat = PixelBufferFormat::RGB8;
        rp.inputColorSpace = ColorSpace::sRGB;
        rp.inputIsLinear = false;
        rp.processingVersion = ProcessingVersion::BasicV3;
        rp.basicV3 = true;
        rp.saturation = 1.75f;
        rp.chromaDenoise = 1;
        rp.exportColorSpace = ExportColorSpace::sRGB;
        rp.outputTarget = target;
        rp.outputFormat = fmt;
        rp.outputPath = outPath.u8string();
        rp.intent = RenderIntent::Final;
        return rp;
    };

    Pipeline cpuPipe, gpuPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    gpuPipe.setGpuConfig(GpuMode::Force);

    const fs::path cpuPng = dir.path / "v3_sat_cpu.png";
    const fs::path gpuPng = dir.path / "v3_sat_gpu.png";
    require(cpuPipe.process(makeV3SatParams(RenderOutputTarget::File, RenderOutputFormat::PNG, cpuPng), nullptr) == RenderStatus::Ok,
            "BasicV3 sat=1.75 chroma CPU PNG failed", __FILE__, __LINE__);
    const RenderStatus gpuPngSt = gpuPipe.process(makeV3SatParams(RenderOutputTarget::File, RenderOutputFormat::PNG, gpuPng), nullptr);
    require(gpuPngSt == RenderStatus::Ok || gpuPngSt == RenderStatus::Unsupported,
            "BasicV3 sat=1.75 chroma Metal PNG unexpected status=" + std::to_string(static_cast<int>(gpuPngSt)),
            __FILE__, __LINE__);
    if (gpuPngSt == RenderStatus::Ok) {
        const DecodedImage cImg = decodePng16Raw(cpuPng);
        const DecodedImage gImg = decodePng16Raw(gpuPng);
        float maxDiff = 0.0f;
        for (size_t i = 0; i < cImg.encoded.size(); ++i) {
            maxDiff = std::max({maxDiff,
                std::abs(cImg.encoded[i].r - gImg.encoded[i].r),
                std::abs(cImg.encoded[i].g - gImg.encoded[i].g),
                std::abs(cImg.encoded[i].b - gImg.encoded[i].b)});
        }
        std::cout << "BasicV3 sRGB sat=1.75 chroma=1 CPU vs Metal PNG16 maxDiff=" << maxDiff << "\n";
        require(maxDiff <= 0.008f, "BasicV3 sRGB sat=1.75 chroma=1 CPU vs Metal PNG16 drift", __FILE__, __LINE__);
    }

    OwnedPixelBuffer cpuBuf{}, gpuBuf{};
    require(cpuPipe.process(makeV3SatParams(RenderOutputTarget::Buffer, RenderOutputFormat::RGB8, {}), &cpuBuf) == RenderStatus::Ok,
            "BasicV3 sat=1.75 chroma CPU RGB8 failed", __FILE__, __LINE__);
    const RenderStatus gpuBufSt = gpuPipe.process(makeV3SatParams(RenderOutputTarget::Buffer, RenderOutputFormat::RGB8, {}), &gpuBuf);
    require(gpuBufSt == RenderStatus::Ok || gpuBufSt == RenderStatus::Unsupported,
            "BasicV3 sat=1.75 chroma Metal RGB8 unexpected status=" + std::to_string(static_cast<int>(gpuBufSt)),
            __FILE__, __LINE__);
    if (gpuBufSt == RenderStatus::Ok) {
        require(cpuBuf.sizeBytes == gpuBuf.sizeBytes, "v3 RGB8 buffer size mismatch", __FILE__, __LINE__);
        int maxDn = 0;
        const auto* a = static_cast<const uint8_t*>(cpuBuf.data);
        const auto* b = static_cast<const uint8_t*>(gpuBuf.data);
        for (size_t i = 0; i < cpuBuf.sizeBytes; ++i) {
            maxDn = std::max(maxDn, std::abs(int(a[i]) - int(b[i])));
        }
        std::cout << "BasicV3 sRGB sat=1.75 chroma=1 CPU vs Metal RGB8 maxDn=" << maxDn << "\n";
        require(maxDn <= 2, "BasicV3 sRGB sat=1.75 chroma=1 CPU vs Metal RGB8 drift", __FILE__, __LINE__);
    }

    std::cout << "PASS testV3SrgbChromaDenoiseZeroDelta\n";
}

void testDehazeAndAnalogFilmWideGamutParity(const TempDir& dir) {
    // Regression guard for Gate 2 High issue:
    // Verify Display-sRGB -> targetGamut conversion occurs BEFORE Dehaze on both CPU and Metal
    // (especially when Analog Film is active).
    const fs::path dngPath = fs::path(TEST_FIXTURE_DIR) / "linear-uncompressed.dng";
    require(fs::exists(dngPath), "missing linear-uncompressed.dng fixture", __FILE__, __LINE__);

    for (ExportColorSpace cs : {ExportColorSpace::DisplayP3, ExportColorSpace::ProPhotoRGB}) {
        CanonicalEditState st;
        st.schemaVersion = 24;
        st.processingVersion = ProcessingVersion::FrontEndV4;
        st.exposureMode = RawExposureMode::Scene;
        st.exposureEv = 0.25f;
        st.contrast = 1.1f;
        st.saturation = 1.2f;
        st.atmosphere.dehaze = 0.65f;
        st.exportColorSpace = cs;

        auto renderDehaze = [&](GpuMode mode, const fs::path& outPath, RenderStatus& outSt) {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            outSt = pipe.applyEditState(st);
            if (outSt != RenderStatus::Ok) return;
            RenderParams rp = st.toRenderParams();
            rp.inputType = RenderInputType::Raw;
            rp.inputPath = dngPath.u8string();
            rp.outputTarget = RenderOutputTarget::File;
            rp.outputFormat = RenderOutputFormat::PNG;
            rp.outputPath = outPath.u8string();
            rp.intent = RenderIntent::Final;
            outSt = pipe.process(rp, nullptr);
        };

        const std::string tag = exportColorSpaceName(cs);
        const fs::path cpuPng = dir.path / ("dehaze_cpu_" + tag + ".png");
        const fs::path gpuPng = dir.path / ("dehaze_gpu_" + tag + ".png");
        RenderStatus cpuSt = RenderStatus::Ok, gpuSt = RenderStatus::Ok;
        renderDehaze(GpuMode::Off, cpuPng, cpuSt);
        require(cpuSt == RenderStatus::Ok, "CPU dehaze export failed for " + tag, __FILE__, __LINE__);
        renderDehaze(GpuMode::Force, gpuPng, gpuSt);
        require(gpuSt == RenderStatus::Ok || gpuSt == RenderStatus::Unsupported,
                "Metal dehaze GpuMode::Force unexpected status=" + std::to_string(static_cast<int>(gpuSt)),
                __FILE__, __LINE__);
        if (gpuSt == RenderStatus::Ok) {
            const DecodedImage a = decodePng16Raw(cpuPng);
            const DecodedImage b = decodePng16Raw(gpuPng);
            float md = 0.0f;
            for (size_t i = 0; i < a.encoded.size(); ++i) {
                md = std::max({md,
                    std::abs(a.encoded[i].r - b.encoded[i].r),
                    std::abs(a.encoded[i].g - b.encoded[i].g),
                    std::abs(a.encoded[i].b - b.encoded[i].b)});
            }
            std::cout << "Dehaze wide-gamut CPU vs Metal [" << tag << "] maxDiff=" << md << "\n";
            require(md <= 0.008f, "Dehaze wide-gamut CPU vs Metal parity exceeded for " + tag, __FILE__, __LINE__);
        }
    }

    // Analog Film + Dehaze + Wide Gamut parity (verifies GPU converts film display-sRGB -> targetGamut before Dehaze).
    struct AnalogGuard {
        ~AnalogGuard() { sony2fuji_unregister_analog_extension(); }
    } guard;

    auto diffCpu = [](void*, const rawlab_analog_linear_view_v1*, const rawlab_analog_diffusion_exec_v1*) -> int32_t {
        return RAWLAB_ANALOG_OK;
    };
    auto filmCpu = [](void*, const rawlab_analog_linear_view_v1* inView,
                      const rawlab_analog_linear_view_v1* outView,
                      const rawlab_analog_film_exec_v1*) -> int32_t {
        const size_t n = static_cast<size_t>(inView->width) * static_cast<size_t>(inView->height);
        for (size_t i = 0; i < n; ++i) {
            outView->rgb[i * 3 + 0] = std::clamp(inView->rgb[i * 3 + 0] * 1.12f, 0.0f, 1.0f);
            outView->rgb[i * 3 + 1] = std::clamp(inView->rgb[i * 3 + 1] * 0.92f + 0.04f, 0.0f, 1.0f);
            outView->rgb[i * 3 + 2] = std::clamp(inView->rgb[i * 3 + 2] * 0.85f, 0.0f, 1.0f);
        }
        return RAWLAB_ANALOG_OK;
    };
#ifdef __APPLE__
    auto diffMetal = [](void*, const rawlab_analog_metal_view_v1*, const rawlab_analog_diffusion_exec_v1*) -> int32_t {
        return RAWLAB_ANALOG_OK;
    };
    auto filmMetal = [](void*, const rawlab_analog_metal_view_v1* view,
                        const rawlab_analog_film_exec_v1*) -> int32_t {
        using MsgSendVoidPtr = void* (*)(void*, void*);
        auto contentsFn = reinterpret_cast<MsgSendVoidPtr>(&objc_msgSend);
        const auto* inRgb = static_cast<const float*>(contentsFn(view->linear_in_buffer, sel_registerName("contents")));
        auto* outRgb = static_cast<float*>(contentsFn(view->output_buffer, sel_registerName("contents")));
        if (!inRgb || !outRgb) return RAWLAB_ANALOG_PROCESSING_ERROR;
        const size_t n = static_cast<size_t>(view->width) * static_cast<size_t>(view->height);
        for (size_t i = 0; i < n; ++i) {
            outRgb[i * 3 + 0] = std::clamp(inRgb[i * 3 + 0] * 1.12f, 0.0f, 1.0f);
            outRgb[i * 3 + 1] = std::clamp(inRgb[i * 3 + 1] * 0.92f + 0.04f, 0.0f, 1.0f);
            outRgb[i * 3 + 2] = std::clamp(inRgb[i * 3 + 2] * 0.85f, 0.0f, 1.0f);
        }
        return RAWLAB_ANALOG_OK;
    };
#endif
    auto zeroHalo = [](void*, const rawlab_analog_halo_query_v1*, int32_t* outHalo) -> int32_t {
        *outHalo = 0;
        return RAWLAB_ANALOG_OK;
    };
    auto noopRelease = [](void*, uint32_t, void*) {};

    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(provider);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
    provider.run_diffusion_cpu = +diffCpu;
    provider.run_film_cpu = +filmCpu;
    provider.query_roi_halo_px = +zeroHalo;
#ifdef __APPLE__
    provider.capabilities |= RAWLAB_ANALOG_CAP_METAL;
    provider.run_diffusion_metal = +diffMetal;
    provider.run_film_metal = +filmMetal;
    provider.release_gpu_device = +noopRelease;
#endif
    require(sony2fuji_register_analog_extension(&provider) == RAWLAB_ANALOG_OK,
            "failed to register analog test provider", __FILE__, __LINE__);

    for (ExportColorSpace cs : {ExportColorSpace::DisplayP3, ExportColorSpace::ProPhotoRGB}) {
        auto makeAnalogDehazeParams = [&](const fs::path& outPath) {
            RenderParams rp{};
            rp.inputType = RenderInputType::Raw;
            rp.inputPath = dngPath.u8string();
            rp.processingVersion = ProcessingVersion::FrontEndV4;
            rp.analog.filmPresent = true;
            rp.analog.filmEnabled = true;
            rp.analog.filmJson = R"({"enabled":true,"stock":"TestWideGamut"})";
            rp.atmosphere.dehaze = 0.65f;
            rp.contrast = 1.08f;
            rp.saturation = 1.15f;
            rp.exportColorSpace = cs;
            rp.outputTarget = RenderOutputTarget::File;
            rp.outputFormat = RenderOutputFormat::PNG;
            rp.outputPath = outPath.u8string();
            rp.intent = RenderIntent::Final;
            return rp;
        };

        const std::string tag = exportColorSpaceName(cs);
        const fs::path cpuPng = dir.path / ("analog_dehaze_cpu_" + tag + ".png");
        const fs::path gpuPng = dir.path / ("analog_dehaze_gpu_" + tag + ".png");
        Pipeline cpuPipe, gpuPipe;
        cpuPipe.setGpuConfig(GpuMode::Off);
        gpuPipe.setGpuConfig(GpuMode::Force);
        require(cpuPipe.process(makeAnalogDehazeParams(cpuPng), nullptr) == RenderStatus::Ok,
                "Analog Film + Dehaze CPU export failed for " + tag, __FILE__, __LINE__);
        const RenderStatus gpuSt = gpuPipe.process(makeAnalogDehazeParams(gpuPng), nullptr);
        require(gpuSt == RenderStatus::Ok || gpuSt == RenderStatus::Unsupported,
                "Analog Film + Dehaze Metal unexpected status=" + std::to_string(static_cast<int>(gpuSt)),
                __FILE__, __LINE__);
        if (gpuSt == RenderStatus::Ok) {
            const DecodedImage a = decodePng16Raw(cpuPng);
            const DecodedImage b = decodePng16Raw(gpuPng);
            float md = 0.0f;
            for (size_t i = 0; i < a.encoded.size(); ++i) {
                md = std::max({md,
                    std::abs(a.encoded[i].r - b.encoded[i].r),
                    std::abs(a.encoded[i].g - b.encoded[i].g),
                    std::abs(a.encoded[i].b - b.encoded[i].b)});
            }
            std::cout << "Analog Film + Dehaze CPU vs Metal [" << tag << "] maxDiff=" << md << "\n";
            require(md <= 0.008f, "Analog Film + Dehaze CPU vs Metal parity exceeded for " + tag, __FILE__, __LINE__);
        }
    }

    std::cout << "PASS testDehazeAndAnalogFilmWideGamutParity\n";
}

} // namespace

int main() {
    try {
        TempDir dir;
        testZeroDeltaSrgbLock(dir);
        testOutOfSrgbRetentionAcrossFormats(dir);
        testBt709InGamutTolerances(dir);
        testAppendixAndCpuVsMetalParity(dir);
        testV3SrgbChromaDenoiseZeroDelta(dir);
        testDehazeAndAnalogFilmWideGamutParity(dir);
        std::cout << "PASS wide_gamut_export_tests\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "wide_gamut_export_tests failed: " << e.what() << "\n";
        return 1;
    }
}
