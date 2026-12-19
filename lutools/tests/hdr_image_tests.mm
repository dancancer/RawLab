#include "test_harness.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "codecs/hdr/hdr_image.h"
#include "codecs/hdr/hdr_jpeg.h"
#include "base/hdr_srgb_lut.h"
#import <Foundation/Foundation.h>
#import <CoreImage/CoreImage.h>
#import <ImageIO/ImageIO.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <tiffio.h>

namespace {
using rawlab::test::require;
template<class T> T init() { T v{}; v.version=1; v.struct_size=sizeof(v); return v; }

}
#include "hdr_codec/numeric_acceptance.h"
namespace {

NSData* fixture(bool changed=false) API_AVAILABLE(macos(15.0), ios(18.0)) {
    std::vector<float> h(64 * 32 * 4), s(h.size());
    for (size_t i=0; i<h.size(); ++i) {
        const float base[] = {.18f,.5f,.8f,1};
        s[i]=base[i%4]; h[i]=i%4==3 ? 1 : s[i]*(1+float(i/4%64/16)+(changed ? .25f : 0));
    }
    CGColorSpaceRef linear = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    CIImage* hdr = [CIImage imageWithBitmapData:[NSData dataWithBytes:h.data() length:h.size()*4]
        bytesPerRow:64*16 size:CGSizeMake(64,32) format:kCIFormatRGBAf colorSpace:linear];
    CIImage* sdr = [CIImage imageWithBitmapData:[NSData dataWithBytes:s.data() length:s.size()*4]
        bytesPerRow:64*16 size:CGSizeMake(64,32) format:kCIFormatRGBAf colorSpace:linear];
    CIContext* context = [CIContext contextWithOptions:@{kCIContextWorkingFormat:@(kCIFormatRGBAf)}];
    CGImageRef image = [context createCGImage:hdr fromRect:hdr.extent format:kCIFormatRGBAf colorSpace:linear];
    CGImageRef tagged = image ? CGImageCreateCopyWithContentHeadroom(4,image) : nullptr;
    require(tagged, "cannot author HDR fixture");
    hdr = [CIImage imageWithCGImage:tagged];
    CGColorSpaceRef srgb=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    NSData* data=[context JPEGRepresentationOfImage:sdr colorSpace:srgb options:@{kCIImageRepresentationHDRImage:hdr,
        (__bridge NSString*)kCGImageDestinationLossyCompressionQuality:@.98}];
    CGImageRelease(tagged); CGImageRelease(image); CGColorSpaceRelease(linear); CGColorSpaceRelease(srgb);
    require(data.length>0,"cannot encode HDR fixture"); return data;
}

void tiledExports(NSURL* directory) API_AVAILABLE(macos(15.0), ios(18.0)) {
    using namespace sony2fuji;
    namespace fs = std::filesystem;
    require(sony2fuji_hdr_heif_export_available() != 0, "Tiled HEIF acceptance requires a working HEIF codec");
    HDRImagePair source;
    source.hdr = ImageData(529, 317); source.sdr = ImageData(529, 317);
    source.nativeWidth = 529; source.nativeHeight = 317; source.sourceHeadroom = 8;
    for (int y = 0; y < 317; ++y) for (int x = 0; x < 529; ++x) {
        const float r = .05f + .75f * x / 528, g = .03f + .7f * y / 316;
        source.sdr.at(x, y) = {r, g, .12f};
        source.hdr.at(x, y) = {r * 8, g * 2, .25f};
    }
    const auto root = fs::path(directory.fileSystemRepresentation);
    const auto opaqueSource = root / "camera-source.raw";
    std::ofstream(opaqueSource) << "Decoded by the camera backend, without ImageIO metadata";
    {
        hdr::StreamSourcePin pin;
        const auto hashes = hdr::sourceHashPassCount();
        hdr::freezeStreamSourceFile(opaqueSource.c_str(), pin);
        require(hdr::sourceHashPassCount() == hashes, "Camera source pin read the original for unused metadata");
        hdr::verifyStreamSource(pin);
        std::ofstream(opaqueSource, std::ios::app) << "changed";
        bool rejected = false;
        try { hdr::verifyStreamSource(pin); }
        catch (const hdr::Error& error) { rejected = error.reason == SONY2FUJI_HDR_REASON_SOURCE_CHANGED; }
        require(rejected, "Camera source mutation was not rejected without ImageIO metadata");
    }
    const auto original = root / "tiled-original.jpg", scratch = root / "tiled-scratch";
    fs::create_directory(scratch);
    const auto originalBytes = hdr::encodeJPEG(source, 95, SONY2FUJI_HDR_COLOR_SRGB);
    std::ofstream(original, std::ios::binary).write(reinterpret_cast<const char*>(originalBytes.data()), originalBytes.size());
    auto read = [](const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), {});
    };
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto info = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(original.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_OK, "Tiled fixture probe failed");
    auto decode = init<sony2fuji_hdr_decode_options_v1>(); decode.intent = SONY2FUJI_INTENT_FINAL;
    auto decoded = init<sony2fuji_hdr_image_pair_v1>();
    require(sony2fuji_hdr_decode(original.c_str(), &decode, &decoded, &diagnostic) == SONY2FUJI_STATUS_OK,
        "Tiled full-frame reference decode failed");
    sony2fuji_session* session = nullptr;
    require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "Tiled reference session failed");
    struct Release {
        sony2fuji_session* session;
        sony2fuji_hdr_image_pair_v1& image;
        ~Release() { sony2fuji_hdr_release_pair(&image); sony2fuji_session_destroy(session); }
    } release{session, decoded};
    auto request = init<sony2fuji_hdr_request_v1>();
    request.hdr_processing_version = 1; request.intent = SONY2FUJI_INTENT_FINAL;
    request.temperature = 6500; request.exposure_ev = .35f;
    request.crop_x = .1f; request.crop_y = .07f; request.crop_width = .8f; request.crop_height = .83f;
    request.quarter_turns = 1; request.long_edge = 293;
    auto config = init<sony2fuji_hdr_export_config_v1>();
    config.jpeg_quality = 95; config.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO; config.metadata_source_path = original.c_str();
    std::copy_n(info.source_sha256, 32, config.source_sha256);
    auto result = init<sony2fuji_hdr_stream_result_v1>();
    auto run = [&](const fs::path& output, uint32_t format) {
        return sony2fuji_hdr_export_tiled(session, nullptr, nullptr, original.c_str(), &request, &config, format,
            scratch.c_str(), output.c_str(), &result, &diagnostic);
    };
    auto rendered = init<sony2fuji_hdr_image_pair_v1>();
    require(sony2fuji_hdr_render(session, &decoded, &request, &rendered, &diagnostic) == SONY2FUJI_STATUS_OK,
        "Tiled full-frame render reference failed");
    struct ReleasePair { sony2fuji_hdr_image_pair_v1& image; ~ReleasePair() { sony2fuji_hdr_release_pair(&image); } } pairRelease{rendered};
    for (auto color : {SONY2FUJI_HDR_COLOR_SRGB, SONY2FUJI_HDR_COLOR_DISPLAY_P3}) {
        config.base_color = color;
        const auto output = root / ("tiled-" + std::to_string(color) + ".heif"), reference = root / "full-reference.heif";
        require(sony2fuji_hdr_export_heif(&rendered, &config, reference.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
            "Full-frame HEIF reference export failed");
        const auto status = run(output, SONY2FUJI_HDR_TILED_HEIF);
        if (status) std::cerr << "tiled HEIF status=" << status << " reason=" << diagnostic.reason << '\n';
        require(status == SONY2FUJI_STATUS_OK, "Tiled HEIF export failed");
        auto outputInfo = hdr::probeFile(output.c_str());
        require(result.width == rendered.hdr.width && result.height == rendered.hdr.height &&
            outputInfo.width == rendered.hdr.width && outputInfo.height == rendered.hdr.height && outputInfo.orientation == 1 &&
            outputInfo.protocol == SONY2FUJI_HDR_PROTOCOL_ISO && outputInfo.colorDescription == uint32_t(color),
            "Tiled HEIF lost its canvas, ISO gain map, direction or color");
        const auto actual = hdr::decodeFile(output.c_str(), sony2fuji::HDRDecodeOptions{decode.intent, decode.long_edge}),
                   expected = hdr::decodeFile(reference.c_str(), sony2fuji::HDRDecodeOptions{decode.intent, decode.long_edge});
        std::vector<double> luminanceError;
        double sdrError = 0;
        for (size_t i = 0; i < expected.pixels.hdr.pixels.size(); ++i) {
            const auto& a = actual.pixels.hdr.pixels[i]; const auto& b = expected.pixels.hdr.pixels[i];
            const double ay = .2126 * a.r + .7152 * a.g + .0722 * a.b, by = .2126 * b.r + .7152 * b.g + .0722 * b.b;
            luminanceError.push_back(std::abs(std::log2(std::max(ay, 1e-4) / std::max(by, 1e-4))));
            const auto& low = actual.pixels.sdr.pixels[i]; const auto& baseline = expected.pixels.sdr.pixels[i];
            sdrError += std::abs(low.r - baseline.r) + std::abs(low.g - baseline.g) + std::abs(low.b - baseline.b);
        }
        std::sort(luminanceError.begin(), luminanceError.end());
        require(luminanceError[luminanceError.size() * 95 / 100] <= .10 &&
            sdrError / (luminanceError.size() * 3) <= .01, "Tiled HEIF pixels differ from the full-frame reference");
        require(fs::is_empty(scratch), "Tiled HEIF left scratch files");
    }
    const auto dng = root / "tiled-output.dng", dngReference = root / "full-reference.dng";
    auto dngConfig = init<sony2fuji_hdr_sdr_export_config_v1>();
    dngConfig.output_format = SONY2FUJI_OUTPUT_DNG; dngConfig.quality = 95;
    require(sony2fuji_hdr_export_sdr(&rendered, &dngConfig, dngReference.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
        "Full-frame DNG reference failed");
    require(run(dng, SONY2FUJI_HDR_TILED_SDR_DNG) == SONY2FUJI_STATUS_OK,
        "Tiled DNG export from raster source failed");
    {
        struct TiffCloseGuard {
            TIFF* tif = nullptr;
            ~TiffCloseGuard() { if (tif) TIFFClose(tif); }
        } actualTif{TIFFOpen(dng.c_str(), "r")}, refTif{TIFFOpen(dngReference.c_str(), "r")};
        require(actualTif.tif && refTif.tif, "Cannot open tiled/reference DNG for parity verification");

        uint32_t thumbW0 = 0, thumbH0 = 0, thumbW1 = 0, thumbH1 = 0;
        uint16_t comp0 = 0, comp1 = 0, photo0 = 0, photo1 = 0, ori0 = 0, ori1 = 0;
        uint16_t subCount0 = 0, subCount1 = 0;
        uint64_t* subIfds0 = nullptr;
        uint64_t* subIfds1 = nullptr;
        require(TIFFGetField(actualTif.tif, TIFFTAG_IMAGEWIDTH, &thumbW0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGEWIDTH, &thumbW1) && thumbW0 == thumbW1 &&
                TIFFGetField(actualTif.tif, TIFFTAG_IMAGELENGTH, &thumbH0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGELENGTH, &thumbH1) && thumbH0 == thumbH1 &&
                TIFFGetField(actualTif.tif, TIFFTAG_COMPRESSION, &comp0) &&
                TIFFGetField(refTif.tif, TIFFTAG_COMPRESSION, &comp1) && comp0 == comp1 &&
                TIFFGetField(actualTif.tif, TIFFTAG_PHOTOMETRIC, &photo0) &&
                TIFFGetField(refTif.tif, TIFFTAG_PHOTOMETRIC, &photo1) && photo0 == photo1 &&
                TIFFGetField(actualTif.tif, TIFFTAG_ORIENTATION, &ori0) &&
                TIFFGetField(refTif.tif, TIFFTAG_ORIENTATION, &ori1) && ori0 == ori1 &&
                TIFFGetField(actualTif.tif, TIFFTAG_SUBIFD, &subCount0, &subIfds0) &&
                TIFFGetField(refTif.tif, TIFFTAG_SUBIFD, &subCount1, &subIfds1) &&
                subCount0 == 2 && subCount1 == 2 && subIfds0 && subIfds1,
                "Tiled DNG IFD0 tags/SubIFDs differ from full-frame reference");

        const uint64_t rawOff0 = subIfds0[0], previewOff0 = subIfds0[1];
        const uint64_t rawOff1 = subIfds1[0], previewOff1 = subIfds1[1];
        require(TIFFSetSubDirectory(actualTif.tif, rawOff0) && TIFFSetSubDirectory(refTif.tif, rawOff1),
                "Cannot select LinearRaw SubIFD in DNG");
        uint32_t w0 = 0, h0 = 0, w1 = 0, h1 = 0;
        uint16_t bps0 = 0, bps1 = 0, spp0 = 0, spp1 = 0, fmt0 = 0, fmt1 = 0, rawPhoto0 = 0, rawPhoto1 = 0;
        require(TIFFGetField(actualTif.tif, TIFFTAG_IMAGEWIDTH, &w0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGEWIDTH, &w1) && w0 == w1 && w0 == rendered.sdr.width &&
                TIFFGetField(actualTif.tif, TIFFTAG_IMAGELENGTH, &h0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGELENGTH, &h1) && h0 == h1 && h0 == rendered.sdr.height &&
                TIFFGetField(actualTif.tif, TIFFTAG_BITSPERSAMPLE, &bps0) &&
                TIFFGetField(refTif.tif, TIFFTAG_BITSPERSAMPLE, &bps1) && bps0 == 16 && bps1 == 16 &&
                TIFFGetField(actualTif.tif, TIFFTAG_SAMPLESPERPIXEL, &spp0) &&
                TIFFGetField(refTif.tif, TIFFTAG_SAMPLESPERPIXEL, &spp1) && spp0 == 3 && spp1 == 3 &&
                TIFFGetField(actualTif.tif, TIFFTAG_SAMPLEFORMAT, &fmt0) &&
                TIFFGetField(refTif.tif, TIFFTAG_SAMPLEFORMAT, &fmt1) && fmt0 == SAMPLEFORMAT_UINT && fmt1 == SAMPLEFORMAT_UINT &&
                TIFFGetField(actualTif.tif, TIFFTAG_PHOTOMETRIC, &rawPhoto0) &&
                TIFFGetField(refTif.tif, TIFFTAG_PHOTOMETRIC, &rawPhoto1) && rawPhoto0 == 34892 && rawPhoto1 == 34892,
                "Tiled DNG LinearRaw tags/canvas differ from full-frame reference");

        std::vector<uint16_t> rowA(size_t(w0) * 3), rowB(size_t(w0) * 3);
        double maxSrgbDiff = 0.0, srgbAbsSum = 0.0;
        for (uint32_t y = 0; y < h0; ++y) {
            require(TIFFReadScanline(actualTif.tif, rowA.data(), y, 0) >= 0 &&
                    TIFFReadScanline(refTif.tif, rowB.data(), y, 0) >= 0,
                    "Failed reading LinearRaw scanline from DNG");
            for (size_t i = 0; i < rowA.size(); ++i) {
                const double sA = hdr::linearToSrgbUnit(float(rowA[i]) / 65535.0f);
                const double sB = hdr::linearToSrgbUnit(float(rowB[i]) / 65535.0f);
                const double diff = std::abs(sA - sB);
                maxSrgbDiff = std::max(maxSrgbDiff, diff);
                srgbAbsSum += diff;
            }
        }
        const double maeSrgb = srgbAbsSum / double(size_t(w0) * h0 * 3);
        require(maxSrgbDiff <= 2.0 / 255.0 + 1e-4 && maeSrgb <= 1e-3,
                "Tiled DNG LinearRaw pixels exceeded Core Image #693 parity tolerance");

        require(TIFFSetSubDirectory(actualTif.tif, previewOff0) && TIFFSetSubDirectory(refTif.tif, previewOff1),
                "Cannot select full-size preview SubIFD in DNG");
        uint32_t pw0 = 0, ph0 = 0, pw1 = 0, ph1 = 0;
        uint16_t pcomp0 = 0, pcomp1 = 0;
        require(TIFFGetField(actualTif.tif, TIFFTAG_IMAGEWIDTH, &pw0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGEWIDTH, &pw1) && pw0 == pw1 && pw0 == w0 &&
                TIFFGetField(actualTif.tif, TIFFTAG_IMAGELENGTH, &ph0) &&
                TIFFGetField(refTif.tif, TIFFTAG_IMAGELENGTH, &ph1) && ph0 == ph1 && ph0 == h0 &&
                TIFFGetField(actualTif.tif, TIFFTAG_COMPRESSION, &pcomp0) &&
                TIFFGetField(refTif.tif, TIFFTAG_COMPRESSION, &pcomp1) &&
                pcomp0 == COMPRESSION_JPEG && pcomp1 == COMPRESSION_JPEG,
                "Tiled DNG preview SubIFD tags differ from full-frame reference");
        auto decodePreviewRgba = [](TIFF* tif, uint32_t w, uint32_t h) -> std::vector<uint8_t> {
            const uint64_t sz = TIFFRawStripSize64(tif, 0);
            require(sz > 0 && sz <= std::numeric_limits<uint32_t>::max(), "Invalid DNG JPEG preview size");
            std::vector<uint8_t> jpeg(static_cast<size_t>(sz));
            require(TIFFReadRawStrip(tif, 0, jpeg.data(), static_cast<tmsize_t>(sz)) == static_cast<tmsize_t>(sz),
                    "Failed reading DNG JPEG preview strip");
            NSData* nsData = [NSData dataWithBytesNoCopy:jpeg.data() length:jpeg.size() freeWhenDone:NO];
            CGImageSourceRef imgSrc = CGImageSourceCreateWithData((__bridge CFDataRef)nsData, nullptr);
            CGImageRef cgImg = imgSrc ? CGImageSourceCreateImageAtIndex(imgSrc, 0, nullptr) : nullptr;
            CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            std::vector<uint8_t> rgba(size_t(w) * h * 4, 0);
            CGContextRef ctx = cgImg && cs ? CGBitmapContextCreate(
                rgba.data(), w, h, 8, size_t(w) * 4, cs,
                kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big) : nullptr;
            require(ctx != nullptr, "Cannot decode DNG JPEG preview");
            CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), cgImg);
            CGContextRelease(ctx);
            CGColorSpaceRelease(cs);
            CGImageRelease(cgImg);
            CFRelease(imgSrc);
            return rgba;
        };
        const auto prevA = decodePreviewRgba(actualTif.tif, pw0, ph0);
        const auto prevB = decodePreviewRgba(refTif.tif, pw1, ph1);
        int maxPrevDiff = 0;
        double prevAbsSum = 0.0;
        for (size_t i = 0; i < prevA.size(); ++i) {
            if ((i & 3u) == 3u) continue;
            const int diff = std::abs(int(prevA[i]) - int(prevB[i]));
            maxPrevDiff = std::max(maxPrevDiff, diff);
            prevAbsSum += double(diff) / 255.0;
        }
        const double prevMae = prevAbsSum / double(size_t(pw0) * ph0 * 3);
        require(maxPrevDiff <= 2 && prevMae <= 1e-3,
                "Tiled DNG JPEG preview exceeded Core Image #693 parity tolerance");
    }
    // Deterministic in-memory stream source bypasses Core Image and GPU/CPU float rounding differences for byte-exact DNG parity.
    {
        sony2fuji_session* cpuSession = nullptr;
        require(sony2fuji_session_create(&cpuSession) == SONY2FUJI_STATUS_OK, "Deterministic CPU reference session failed");
        struct CpuSessionGuard {
            sony2fuji_session* s;
            ~CpuSessionGuard() { sony2fuji_session_destroy(s); }
        } cpuSessionGuard{cpuSession};
        auto cpuGpu = init<sony2fuji_gpu_config>();
        cpuGpu.mode = SONY2FUJI_GPU_OFF;
        require(sony2fuji_session_set_gpu_config(cpuSession, &cpuGpu) == SONY2FUJI_STATUS_OK,
            "Deterministic CPU reference GPU_OFF failed");

        auto memPair = init<sony2fuji_hdr_image_pair_v1>();
        auto bindPlane = [&](const ImageData& plane, float headroom, uint32_t kind) {
            auto b = init<sony2fuji_hdr_buffer_v1>();
            b.data = const_cast<RGB*>(plane.pixels.data());
            b.width = uint32_t(plane.width);
            b.height = uint32_t(plane.height);
            b.stride_bytes = uint64_t(plane.width) * sizeof(RGB);
            b.size_bytes = plane.pixels.size() * sizeof(RGB);
            b.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
            b.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
            b.content_headroom = headroom;
            b.headroom_kind = kind;
            return b;
        };
        memPair.hdr = bindPlane(source.hdr, source.sourceHeadroom, SONY2FUJI_HDR_HEADROOM_MEASURED);
        memPair.sdr = bindPlane(source.sdr, 1.0f, SONY2FUJI_HDR_HEADROOM_MEASURED);
        memPair.native_width = source.nativeWidth;
        memPair.native_height = source.nativeHeight;
        memPair.orientation_applied = 1;
        memPair.source_intent = memPair.render_intent = SONY2FUJI_INTENT_FINAL;
        memPair.source_headroom = source.sourceHeadroom;
        memPair.source_headroom_kind = SONY2FUJI_HDR_HEADROOM_DECLARED;

        auto memRendered = init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_render(cpuSession, &memPair, &request, &memRendered, &diagnostic) == SONY2FUJI_STATUS_OK,
            "Deterministic in-memory HDR render failed");
        struct MemPairGuard {
            sony2fuji_hdr_image_pair_v1& p;
            ~MemPairGuard() { sony2fuji_hdr_release_pair(&p); }
        } memGuard{memRendered};

        const auto memDngRef = root / "mem-full-reference.dng";
        const auto memDngTiled = root / "mem-tiled-output.dng";
        require(sony2fuji_hdr_export_sdr(&memRendered, &dngConfig, memDngRef.c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
            "Deterministic in-memory full-frame DNG export failed");

        auto memStream = init<sony2fuji_hdr_stream_source_v1>();
        memStream.native_width = source.nativeWidth;
        memStream.native_height = source.nativeHeight;
        memStream.orientation_applied = 1;
        memStream.source_intent = SONY2FUJI_INTENT_FINAL;
        memStream.decode_revision = 1;
        memStream.decoder_identifier = "deterministic-memory";
        std::copy_n(info.source_sha256, 32, memStream.source_sha256);
        memStream.context = &source;
        memStream.read_rows = [](void* context, uint32_t hdr, uint32_t firstRow, uint32_t rowCount, float* out) -> sony2fuji_status {
            const auto* src = static_cast<const HDRImagePair*>(context);
            const auto& plane = hdr ? src->hdr : src->sdr;
            if (!out || firstRow > uint32_t(plane.height) || rowCount > uint32_t(plane.height) - firstRow) {
                return SONY2FUJI_STATUS_INVALID_ARGUMENT;
            }
            std::copy_n(plane.pixels.data() + size_t(firstRow) * plane.width,
                size_t(rowCount) * plane.width, reinterpret_cast<RGB*>(out));
            return SONY2FUJI_STATUS_OK;
        };
        memStream.finish_decode = [](void*) -> sony2fuji_status { return SONY2FUJI_STATUS_OK; };

        auto memConfig = config;
        memConfig.base_color = SONY2FUJI_HDR_COLOR_SRGB;
        auto memResult = init<sony2fuji_hdr_stream_result_v1>();
        require(sony2fuji_hdr_export_tiled(cpuSession, nullptr, &memStream, original.c_str(), &request, &memConfig,
            SONY2FUJI_HDR_TILED_SDR_DNG, scratch.c_str(), memDngTiled.c_str(), &memResult, &diagnostic) == SONY2FUJI_STATUS_OK,
            "Deterministic stream tiled DNG export failed");
        require(read(memDngTiled) == read(memDngRef),
            "Deterministic tiled DNG differs byte-for-byte from full-frame reference");
    }
    const auto saved = read(dng);
    request.intent = SONY2FUJI_INTENT_PREVIEW;
    require(run(dng, SONY2FUJI_HDR_TILED_SDR_DNG) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        diagnostic.reason == SONY2FUJI_HDR_REASON_PREVIEW_SOURCE && result.width == 0, "Tiled export accepted preview intent");
    request.intent = SONY2FUJI_INTENT_FINAL;
    config.source_sha256[0] ^= 1;
    require(run(dng, SONY2FUJI_HDR_TILED_SDR_DNG) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        diagnostic.reason == SONY2FUJI_HDR_REASON_SOURCE_CHANGED, "Tiled export accepted a changed source");
    config.source_sha256[0] ^= 1;
    require(run(original, SONY2FUJI_HDR_TILED_SDR_DNG) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        diagnostic.reason == SONY2FUJI_HDR_REASON_SAME_FILE, "Tiled export overwrote its source");
    int checks = 0;
    sony2fuji_session_set_cancellation_callback(session, [](void* opaque) {
        return ++*static_cast<int*>(opaque) > 20 ? 1 : 0;
    }, &checks);
    require(run(dng, SONY2FUJI_HDR_TILED_SDR_DNG) == SONY2FUJI_STATUS_CANCELLED,
        "Tiled export did not cancel during processing");
    sony2fuji_session_set_cancellation_callback(session, nullptr, nullptr);
    require(read(dng) == saved && read(original) == originalBytes && fs::is_empty(scratch),
        "Failed tiled export changed its target, original or scratch ownership");
    request.exposure_ev = -4;
    require(run(root / "tiled-below-white.heif", SONY2FUJI_HDR_TILED_HEIF) == SONY2FUJI_STATUS_OK,
        "Tiled HEIF rejected an edited image below reference white");
    std::cout << "PASS tiled HEIF/DNG full-frame equivalence, ISO gain maps, source identity, cancellation and cleanup\n";
}

struct MemoryBudgetScope {
    static inline uint64_t gAvailable = 0;
    static uint64_t provide() { return gAvailable; }
    explicit MemoryBudgetScope(uint64_t avail) {
        gAvailable = avail;
        sony2fuji::hdr::availableMemoryTestOverride = &provide;
    }
    ~MemoryBudgetScope() { sony2fuji::hdr::availableMemoryTestOverride = nullptr; }
};

void rasterStreamExports(NSURL* directory) API_AVAILABLE(macos(15.0), ios(18.0)) {
    using namespace sony2fuji;
    namespace fs = std::filesystem;
    using BudgetScope = MemoryBudgetScope;
    const auto root = fs::path(directory.fileSystemRepresentation);
    const auto scratch = root / "raster-stream-scratch";
    fs::create_directory(scratch);

    // 1. Edited JPEG raster stream vs in-memory decode + renderAndExportJPEG parity
    HDRImagePair src;
    src.hdr = ImageData(529, 317);
    src.sdr = ImageData(529, 317);
    src.nativeWidth = 529;
    src.nativeHeight = 317;
    src.sourceHeadroom = 6.0f;
    for (int y = 0; y < 317; ++y) for (int x = 0; x < 529; ++x) {
        const float r = 0.05f + 0.72f * x / 528.0f;
        const float g = 0.04f + 0.68f * y / 316.0f;
        src.sdr.at(x, y) = {r, g, 0.14f};
        src.hdr.at(x, y) = {r * 6.0f, g * 2.2f, 0.28f};
    }
    const auto original = root / "raster-stream-source.jpg";
    {
        const auto bytes = hdr::encodeJPEG(src, 95, SONY2FUJI_HDR_COLOR_SRGB);
        std::ofstream(original, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    auto diag = init<sony2fuji_hdr_diagnostic_v1>();
    auto info = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(original.c_str(), &info, &diag) == SONY2FUJI_STATUS_OK, "Raster stream source probe failed");
    sony2fuji_session* session = nullptr;
    require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "Raster stream session creation failed");
    struct SessionGuard { sony2fuji_session* s; ~SessionGuard() { sony2fuji_session_destroy(s); } } sessionGuard{session};

    const char* editJson =
        R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"exposure":{"ev":0.35},"tone":{"contrast":1.08,"highlights":-0.1,"shadows":0.06},"geometry":{"crop":{"x":0.08,"y":0.05,"width":0.82,"height":0.86},"quarter_turns":1}}})";
    auto execOpts = init<sony2fuji_hdr_render_options_v1>();
    execOpts.intent = SONY2FUJI_INTENT_FINAL;
    execOpts.long_edge = 300;
    auto cfg = init<sony2fuji_hdr_export_config_v1>();
    cfg.jpeg_quality = 95;
    cfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
    cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    cfg.metadata_source_path = original.c_str();
    std::copy_n(info.source_sha256, 32, cfg.source_sha256);

    auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = SONY2FUJI_INTENT_FINAL;
    auto decoded = init<sony2fuji_hdr_image_pair_v1>();
    require(sony2fuji_hdr_decode(original.c_str(), &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK, "Raster stream reference decode failed");
    struct PairGuard { sony2fuji_hdr_image_pair_v1& p; ~PairGuard() { sony2fuji_hdr_release_pair(&p); } } decGuard{decoded};

    const auto refOut = root / "raster-stream-ref.jpg";
    const auto streamOut = root / "raster-stream-out.jpg";
    float refHeadroom = 0.0f;
    require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &execOpts, editJson, &cfg, refOut.c_str(), &refHeadroom, &diag) == SONY2FUJI_STATUS_OK,
            "Raster stream in-memory reference export failed");

    auto streamRes = init<sony2fuji_hdr_stream_result_v1>();
    hdr::resetSourceHashPassCount();
    require(sony2fuji_hdr_export_raster_stream_json(session, original.c_str(), &execOpts, editJson, &cfg, 1,
            scratch.c_str(), streamOut.c_str(), &streamRes, &diag) == SONY2FUJI_STATUS_OK,
            "Apple sony2fuji_hdr_export_raster_stream_json failed");
    require(hdr::sourceHashPassCount() == 1, "Apple raster stream hashed source more than once");
    require(fs::is_empty(scratch), "Apple raster stream left scratch files");

    const auto actual = hdr::decodeFile(streamOut.c_str(), HDRDecodeOptions{SONY2FUJI_INTENT_FINAL, 0});
    const auto expected = hdr::decodeFile(refOut.c_str(), HDRDecodeOptions{SONY2FUJI_INTENT_FINAL, 0});
    require(actual.pixels.hdr.width == expected.pixels.hdr.width && actual.pixels.hdr.height == expected.pixels.hdr.height &&
            streamRes.width == uint32_t(expected.pixels.hdr.width) && streamRes.height == uint32_t(expected.pixels.hdr.height),
            "Apple raster stream output dimensions differed from reference");
    int maxSdrDnDiff = 0;
    double maxHdrEvDiff = 0.0;
    for (size_t i = 0; i < expected.pixels.hdr.pixels.size(); ++i) {
        const auto& aS = actual.pixels.sdr.pixels[i];
        const auto& eS = expected.pixels.sdr.pixels[i];
        maxSdrDnDiff = std::max(maxSdrDnDiff, std::abs(int(hdr::srgbToUInt8(aS.r)) - int(hdr::srgbToUInt8(eS.r))));
        maxSdrDnDiff = std::max(maxSdrDnDiff, std::abs(int(hdr::srgbToUInt8(aS.g)) - int(hdr::srgbToUInt8(eS.g))));
        maxSdrDnDiff = std::max(maxSdrDnDiff, std::abs(int(hdr::srgbToUInt8(aS.b)) - int(hdr::srgbToUInt8(eS.b))));
        const auto& aH = actual.pixels.hdr.pixels[i];
        const auto& eH = expected.pixels.hdr.pixels[i];
        const double ay = 0.2126 * aH.r + 0.7152 * aH.g + 0.0722 * aH.b;
        const double ey = 0.2126 * eH.r + 0.7152 * eH.g + 0.0722 * eH.b;
        maxHdrEvDiff = std::max(maxHdrEvDiff, std::abs(std::log2(std::max(ay, 1e-4) / std::max(ey, 1e-4))));
    }
    std::cout << "Apple raster stream JPEG parity: maxSdrDnDiff=" << maxSdrDnDiff << " maxHdrEvDiff=" << maxHdrEvDiff << '\n';
    require(maxSdrDnDiff <= 2 && maxHdrEvDiff <= 0.05, "Apple raster stream JPEG pixels diverged from reference");

    // 2. Contract guards: SHA mismatch, same-file, Force GPU, cancellation
    cfg.source_sha256[0] ^= 1;
    require(sony2fuji_hdr_export_raster_stream_json(session, original.c_str(), &execOpts, editJson, &cfg, 1,
            scratch.c_str(), (root / "bad-sha.jpg").c_str(), &streamRes, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
            diag.reason == SONY2FUJI_HDR_REASON_SOURCE_CHANGED,
            "Apple raster stream accepted mismatched SHA");
    cfg.source_sha256[0] ^= 1;
    require(sony2fuji_hdr_export_raster_stream_json(session, original.c_str(), &execOpts, editJson, &cfg, 1,
            scratch.c_str(), original.c_str(), &streamRes, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
            diag.reason == SONY2FUJI_HDR_REASON_SAME_FILE,
            "Apple raster stream allowed overwriting its source");
    {
        sony2fuji_session* forceSession = nullptr;
        require(sony2fuji_session_create(&forceSession) == SONY2FUJI_STATUS_OK, "Force session failed");
        sony2fuji_gpu_config gpuCfg = init<sony2fuji_gpu_config>();
        gpuCfg.mode = SONY2FUJI_GPU_FORCE;
        require(sony2fuji_session_set_gpu_config(forceSession, &gpuCfg) == SONY2FUJI_STATUS_OK, "Force GPU config failed");
        const auto forceStatus = sony2fuji_hdr_export_raster_stream_json(forceSession, original.c_str(), &execOpts, editJson, &cfg, 1,
            scratch.c_str(), (root / "force-raster.jpg").c_str(), &streamRes, &diag);
        sony2fuji_session_destroy(forceSession);
        require(forceStatus == SONY2FUJI_STATUS_UNSUPPORTED && diag.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU,
                "Apple raster stream accepted Force GPU session");
    }
    {
        int checks = 0;
        sony2fuji_session_set_cancellation_callback(session, [](void* ctx) { return ++*static_cast<int*>(ctx) > 5 ? 1 : 0; }, &checks);
        const auto cancelOut = root / "cancel-raster.jpg";
        const auto st = sony2fuji_hdr_export_raster_stream_json(session, original.c_str(), &execOpts, editJson, &cfg, 1,
            scratch.c_str(), cancelOut.c_str(), &streamRes, &diag);
        sony2fuji_session_set_cancellation_callback(session, nullptr, nullptr);
        require(st == SONY2FUJI_STATUS_CANCELLED && !fs::exists(cancelOut) && fs::is_empty(scratch),
                "Apple raster stream cancellation left output or scratch");
    }

    // 3. Large 14.5 MP (4000x3625) raster: decode rejects at 1000 MiB (663.8 MiB > 650 MiB),
    //    while Apple export_raster_stream_json SUCCEEDS (708.8 MiB <= 744 MiB),
    //    and at 400 MiB export_raster_stream_json returns H2 OOM with shortfall!
    HDRImagePair big;
    big.hdr = ImageData(4000, 3625);
    big.sdr = ImageData(4000, 3625);
    big.nativeWidth = 4000;
    big.nativeHeight = 3625;
    big.sourceHeadroom = 3.0f;
    for (int y = 0; y < 3625; ++y) {
        const float gy = 0.1f + 0.5f * float(y) / 3624.0f;
        RGB* hr = big.hdr.pixels.data() + size_t(y) * 4000;
        RGB* sr = big.sdr.pixels.data() + size_t(y) * 4000;
        for (int x = 0; x < 4000; ++x) {
            const float gx = 0.1f + 0.5f * float(x) / 3999.0f;
            sr[x] = {gx, gy, 0.2f};
            hr[x] = {gx * 2.5f, gy * 1.5f, 0.3f};
        }
    }
    const auto bigFile = root / "big-14mp.jpg";
    {
        const auto bigBytes = hdr::encodeJPEG(big, 85, SONY2FUJI_HDR_COLOR_SRGB);
        std::ofstream(bigFile, std::ios::binary).write(reinterpret_cast<const char*>(bigBytes.data()), bigBytes.size());
    }
    big = {};
    auto bigInfo = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(bigFile.c_str(), &bigInfo, &diag) == SONY2FUJI_STATUS_OK, "14.5 MP probe failed");
    auto bigCfg = init<sony2fuji_hdr_export_config_v1>();
    bigCfg.jpeg_quality = 85;
    bigCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    bigCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    bigCfg.metadata_source_path = bigFile.c_str();
    std::copy_n(bigInfo.source_sha256, 32, bigCfg.source_sha256);
    auto bigExec = init<sony2fuji_hdr_render_options_v1>();
    bigExec.intent = SONY2FUJI_INTENT_FINAL;
    const char* neutralJson = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{}})";

    const auto bigStreamOut = root / "big-streamed.jpg";
    {
        BudgetScope tight(1000ull << 20);
        auto bigPair = init<sony2fuji_hdr_image_pair_v1>();
        const auto decStatus = sony2fuji_hdr_decode(bigFile.c_str(), &decOpts, &bigPair, &diag);
        sony2fuji_hdr_release_pair(&bigPair);
        require(decStatus == SONY2FUJI_STATUS_OUT_OF_MEMORY && diag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                "14.5 MP Apple in-memory decode did not reject under 1000 MiB budget");
        const auto st = sony2fuji_hdr_export_raster_stream_json(session, bigFile.c_str(), &bigExec, neutralJson, &bigCfg, 1,
            scratch.c_str(), bigStreamOut.c_str(), &streamRes, &diag);
        require(st == SONY2FUJI_STATUS_OK && streamRes.width == 4000 && streamRes.height == 3625 && fs::is_empty(scratch),
                "14.5 MP Apple raster stream did not succeed when in-memory decode rejected");
    }
    auto outInfo = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(bigStreamOut.c_str(), &outInfo, &diag) == SONY2FUJI_STATUS_OK &&
            outInfo.width == 4000 && outInfo.height == 3625 && outInfo.content_headroom > 1.0f,
            "14.5 MP Apple raster stream output failed probe");

    const auto bigOomOut = root / "big-oom.jpg";
    {
        BudgetScope tiny(400ull << 20);
        const auto st = sony2fuji_hdr_export_raster_stream_json(session, bigFile.c_str(), &bigExec, neutralJson, &bigCfg, 1,
            scratch.c_str(), bigOomOut.c_str(), &streamRes, &diag);
        uint64_t needed = 0, avail = 0;
        const int hasShortfall = sony2fuji_hdr_get_last_memory_shortfall(&needed, &avail);
        require(st == SONY2FUJI_STATUS_OUT_OF_MEMORY && diag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
                hasShortfall == 1 && needed > avail && !fs::exists(bigOomOut) && fs::is_empty(scratch),
                "14.5 MP Apple raster stream under 400 MiB did not return H2 OOM shortfall");
    }
    std::cout << "PASS Apple raster stream export (parity, 14.5 MP OOM fallback, H2 OOM, guards)\n";
}
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        if (@available(macOS 15.0, iOS 18.0, *)) {
            if (argc==3 && std::string(argv[1])=="--fixture") {
                return [fixture() writeToFile:[NSString stringWithUTF8String:argv[2]] atomically:YES] ? 0 : 1;
            }
            NSURL* directory = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:NSUUID.UUID.UUIDString]];
            [NSFileManager.defaultManager createDirectoryAtURL:directory withIntermediateDirectories:YES attributes:nil error:nil];
            try {
                auto checkAppleProRAW = [&]() API_AVAILABLE(macos(15.0), ios(18.0)) {
                    namespace fs = std::filesystem;
                    const fs::path root(directory.fileSystemRepresentation);
                    auto probeRejected = [&](const fs::path& file, sony2fuji_status expectedStatus, uint32_t expectedReason, const char* msg) {
                        auto pInfo = init<sony2fuji_hdr_source_info_v1>();
                        auto pDiag = init<sony2fuji_hdr_diagnostic_v1>();
                        const auto st = sony2fuji_hdr_probe_apple_proraw(file.u8string().c_str(), &pInfo, &pDiag);
                        require(st == expectedStatus && pDiag.reason == expectedReason, msg);
                    };
                    auto writeBytes = [](const fs::path& file, const std::vector<uint8_t>& bytes) {
                        std::ofstream out(file, std::ios::binary | std::ios::trunc);
                        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                        require(!out.fail(), "cannot write synthetic ProRAW test fixture");
                    };
                    auto append16 = [](std::vector<uint8_t>& buf, uint16_t v) {
                        buf.push_back(uint8_t(v & 0xff));
                        buf.push_back(uint8_t((v >> 8) & 0xff));
                    };
                    auto append32 = [](std::vector<uint8_t>& buf, uint32_t v) {
                        buf.push_back(uint8_t(v & 0xff));
                        buf.push_back(uint8_t((v >> 8) & 0xff));
                        buf.push_back(uint8_t((v >> 16) & 0xff));
                        buf.push_back(uint8_t((v >> 24) & 0xff));
                    };
                    auto appendEntry = [&](std::vector<uint8_t>& buf, uint16_t tag, uint16_t type, uint32_t count, uint32_t value) {
                        append16(buf, tag);
                        append16(buf, type);
                        append32(buf, count);
                        append32(buf, value);
                    };

                    // 1. < 8 bytes, missing path, bayer-demosaic.dng
                    const fs::path tiny = root / "tiny.dng";
                    writeBytes(tiny, {0x49, 0x49, 42, 0});
                    probeRejected(tiny, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "tiny <8B DNG was not rejected");
                    probeRejected(root / "missing.dng", SONY2FUJI_STATUS_IO_ERROR, SONY2FUJI_HDR_REASON_INPUT_IO,
                        "missing DNG did not return IO_ERROR");
                    probeRejected(fs::path(TEST_FIXTURE_DIR "/bayer-demosaic.dng"),
                        SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "bayer-demosaic.dng was accepted as Apple ProRAW");

                    // 2. Truncated IFD
                    const fs::path truncated = root / "truncated.dng";
                    writeBytes(truncated, {'I', 'I', 42, 0, 8, 0, 0, 0, 2, 0, 1, 2});
                    probeRejected(truncated, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "truncated IFD was accepted as Apple ProRAW");

                    // 3. Cyclic SubIFD (tag 330 pointing back to IFD0 at offset 8)
                    const fs::path cyclic = root / "cyclic.dng";
                    std::vector<uint8_t> cyc{'I', 'I', 42, 0, 8, 0, 0, 0};
                    append16(cyc, 2);
                    appendEntry(cyc, 330, 4, 1, 8);
                    appendEntry(cyc, 50706, 1, 4, 0x00000401u);
                    append32(cyc, 0);
                    writeBytes(cyclic, cyc);
                    probeRejected(cyclic, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "cyclic SubIFD was accepted as Apple ProRAW");

                    // 4. Oversized SubIFDs (count = 33)
                    const fs::path oversized = root / "oversized-subifd.dng";
                    std::vector<uint8_t> over{'I', 'I', 42, 0, 8, 0, 0, 0};
                    append16(over, 2);
                    appendEntry(over, 330, 4, 33, 64);
                    appendEntry(over, 50706, 1, 4, 0x00000401u);
                    append32(over, 0);
                    over.resize(64 + 33 * 4, 0);
                    writeBytes(oversized, over);
                    probeRejected(oversized, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "oversized SubIFDs count=33 was accepted");

                    // 5. Missing DNGVersion (50706)
                    const fs::path noVersion = root / "no-dngversion.dng";
                    std::vector<uint8_t> noVer{'I', 'I', 42, 0, 8, 0, 0, 0};
                    append16(noVer, 3);
                    appendEntry(noVer, 262, 3, 1, 34892);
                    appendEntry(noVer, 50712, 3, 1, 0);
                    appendEntry(noVer, 52525, 1, 1, 0);
                    append32(noVer, 0);
                    writeBytes(noVersion, noVer);
                    probeRejected(noVersion, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "LinearRaw TIFF without DNGVersion 50706 was accepted");

                    // 6. Real non-Apple LinearRaw DNG (Make="Sony")
                    const fs::path nonApple = root / "sony-linear.dng";
                    {
                        TIFF* tif = TIFFOpen(nonApple.u8string().c_str(), "w");
                        require(tif != nullptr, "cannot author synthetic non-Apple DNG");
                        const uint8_t dngVer[4] = {1, 4, 0, 0};
                        const uint16_t linTable[2] = {0, 65535};
                        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4);
                        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4);
                        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 3);
                        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 16);
                        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, 34892);
                        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
                        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
                        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 4);
                        TIFFSetField(tif, TIFFTAG_MAKE, "Sony");
                        TIFFSetField(tif, TIFFTAG_MODEL, "iPhone 16 Pro");
                        TIFFSetField(tif, 50706, dngVer);
                        TIFFSetField(tif, 50712, 2, linTable);
                        std::vector<uint16_t> row(4 * 3, 1024);
                        for (uint32_t r = 0; r < 4; ++r) TIFFWriteScanline(tif, row.data(), r, 0);
                        TIFFClose(tif);
                    }
                    probeRejected(nonApple, SONY2FUJI_STATUS_UNSUPPORTED, SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                        "non-Apple Make DNG was accepted as Apple ProRAW");
                    auto hProbeInfo = init<sony2fuji_hdr_source_info_v1>();
                    auto hProbeDiag = init<sony2fuji_hdr_diagnostic_v1>();
                    require(sony2fuji_hdr_probe(nonApple.u8string().c_str(), &hProbeInfo, &hProbeDiag) != SONY2FUJI_STATUS_OK,
                        "sony2fuji_hdr_probe accepted a DNG");

                    // Export rejection on non-Apple DNG
                    {
                        sony2fuji_session* s = nullptr;
                        require(sony2fuji_session_create(&s) == SONY2FUJI_STATUS_OK, "session create failed");
                        auto cfg = init<sony2fuji_hdr_export_config_v1>();
                        cfg.jpeg_quality = 95;
                        cfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
                        cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
                        const std::string srcStr = nonApple.u8string();
                        cfg.metadata_source_path = srcStr.c_str();
                        auto res = init<sony2fuji_hdr_stream_result_v1>();
                        auto diag = init<sony2fuji_hdr_diagnostic_v1>();
                        const fs::path outPath = root / "rejected-export.jpg";
                        const auto est = sony2fuji_hdr_export_apple_proraw_json(
                            s, srcStr.c_str(), nullptr, nullptr, &cfg, 1,
                            root.u8string().c_str(), outPath.u8string().c_str(), &res, &diag);
                        sony2fuji_session_destroy(s);
                        require(est == SONY2FUJI_STATUS_UNSUPPORTED && diag.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
                            "non-Apple DNG was accepted by export_apple_proraw_json");
                    }

                    // 7. Optional real Apple ProRAW fixture validation
                    if (const char* prorawPath = std::getenv("RAWLAB_TEST_PRORAW"); prorawPath && *prorawPath) {
                        auto pInfo = init<sony2fuji_hdr_source_info_v1>();
                        auto pDiag = init<sony2fuji_hdr_diagnostic_v1>();
                        require(sony2fuji_hdr_probe_apple_proraw(prorawPath, &pInfo, &pDiag) == SONY2FUJI_STATUS_OK &&
                                pInfo.container == SONY2FUJI_HDR_CONTAINER_PRORAW,
                            "real ProRAW probe_apple_proraw failed");
                        require(sony2fuji_hdr_probe(prorawPath, &hProbeInfo, &hProbeDiag) != SONY2FUJI_STATUS_OK,
                            "sony2fuji_hdr_probe leaked real Apple ProRAW");
                        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
                        decOpts.intent = SONY2FUJI_INTENT_PREVIEW;
                        decOpts.long_edge = 512;
                        auto prevPair = init<sony2fuji_hdr_image_pair_v1>();
                        require(sony2fuji_hdr_decode(prorawPath, &decOpts, &prevPair, &pDiag) == SONY2FUJI_STATUS_OK &&
                                prevPair.decode_revision == 1 &&
                                prevPair.source_headroom_kind == SONY2FUJI_HDR_HEADROOM_UNKNOWN,
                            "real ProRAW preview decode failed");
                        sony2fuji_hdr_release_pair(&prevPair);

                        decOpts.intent = SONY2FUJI_INTENT_FINAL;
                        decOpts.long_edge = 0;
                        auto finalPair = init<sony2fuji_hdr_image_pair_v1>();
                        require(sony2fuji_hdr_decode(prorawPath, &decOpts, &finalPair, &pDiag) == SONY2FUJI_STATUS_OK &&
                                finalPair.decode_revision == 1 &&
                                finalPair.source_headroom_kind == SONY2FUJI_HDR_HEADROOM_MEASURED,
                            "real ProRAW FINAL decode failed");
                        sony2fuji_hdr_release_pair(&finalPair);
                    }
                };
                checkAppleProRAW();
                NSURL* file=[directory URLByAppendingPathComponent:@"source.jpg"];
                require([fixture() writeToURL:file atomically:YES],"fixture write failed");
                const char* path=argc==2 ? argv[1] : file.fileSystemRepresentation;
                auto info=init<sony2fuji_hdr_source_info_v1>(); auto d=init<sony2fuji_hdr_diagnostic_v1>();
                auto status=sony2fuji_hdr_probe(path,&info,&d);
                if (status) std::cerr << "probe status=" << status << " reason=" << d.reason << '\n';
                require(status==SONY2FUJI_STATUS_OK,"HDR probe failed");
                require(info.width && info.height && info.protocol,"HDR source identity missing");
                if (argc==2 && info.container==SONY2FUJI_HDR_CONTAINER_JPEG) {
                    NSData* data=[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
                    auto hasNamespace=[&](const std::string& name) {
                        const auto* begin=static_cast<const char*>(data.bytes); const auto* end=begin+data.length;
                        return std::search(begin,end,name.begin(),name.end())!=end;
                    };
                    if (hasNamespace("http://ns.adobe.com/hdr-gain-map/1.0/") && !hasNamespace("urn:iso:std:iso:ts:21496:-1") &&
                        !hasNamespace("urn:com:apple:photo:2020:aux:hdrgainmap"))
                        require(info.protocol==SONY2FUJI_HDR_PROTOCOL_XMP,"ImageIO synthesized ISO metadata for an XMP-only original");
                }
                auto options=init<sony2fuji_hdr_decode_options_v1>(); options.intent=SONY2FUJI_INTENT_PREVIEW; options.long_edge=1024;
                auto pair=init<sony2fuji_hdr_image_pair_v1>();
                status=sony2fuji_hdr_decode(path,&options,&pair,&d);
                if (status) std::cerr << "decode status=" << status << " reason=" << d.reason << '\n';
                require(status==SONY2FUJI_STATUS_OK,"HDR decode failed");
                require(pair.hdr.width==pair.sdr.width && pair.hdr.height==pair.sdr.height && pair.is_proxy,
                    "decoded pair/provenance mismatch");
                const auto* h=static_cast<float*>(pair.hdr.data); const auto* s=static_cast<float*>(pair.sdr.data);
                double delta=0; float maximum=0;
                for (size_t i=0; i<pair.hdr.width*pair.hdr.height*3; ++i) {
                    require(std::isfinite(h[i]) && std::isfinite(s[i]),"nonfinite decoded value");
                    delta+=std::abs(h[i]-s[i]); maximum=std::max(maximum,h[i]);
                }
                require(maximum>1.5 && delta>1,"HDR expansion lost its luminance range");
                require(pair.source_headroom>1 && pair.source_headroom_kind,"source headroom missing");
                sony2fuji_hdr_release_pair(&pair);
                if (argc==1) {
                    tiledExports(directory);
                    try {
                        sony2fuji::hdr::admitMemory(UINT64_MAX);
                        require(false,"unbounded HDR allocation admitted");
                    } catch (const sony2fuji::hdr::Error& error) {
                        const std::string msg(error.what());
                        require(error.status==sony2fuji::RenderStatus::OutOfMemory &&
                            error.reason==SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
                            error.hasMemoryBudget && error.neededBytes==UINT64_MAX &&
                            error.neededBytes>error.availableBytes &&
                            msg.find("needs ")!=std::string::npos &&
                            msg.find("GiB")!=std::string::npos &&
                            msg.find("SDR export")!=std::string::npos &&
                            msg.find("smaller size")!=std::string::npos,
                            "memory budget error must state needed vs available memory and suggested actions");
                    }
                    try {
                        sony2fuji::hdr::admitStreamingMemory(UINT64_MAX);
                        require(false,"unbounded streamed HDR allocation admitted");
                    } catch (const sony2fuji::hdr::Error& error) {
                        const std::string msg(error.what());
                        require(error.status==sony2fuji::RenderStatus::OutOfMemory &&
                            error.reason==SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
                            error.hasMemoryBudget && error.neededBytes==UINT64_MAX &&
                            error.neededBytes>error.availableBytes &&
                            msg.find("needs ")!=std::string::npos &&
                            msg.find("available")!=std::string::npos &&
                            msg.find("SDR export")!=std::string::npos &&
                            msg.find("smaller size")!=std::string::npos,
                            "streamed memory budget error must state needed vs available memory and suggested actions");
                    }
                    {
                        constexpr uint64_t kMiB = 1024ull * 1024ull;
                        constexpr uint64_t kGiB = 1024ull * kMiB;
                        char neededBuf[64]{};
                        char availableBuf[64]{};
                        require(sony2fuji_hdr_format_memory_pair(
                                    6554ull * kMiB, 3994ull * kMiB,
                                    neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                                std::string(neededBuf) == "6.4 GiB" && std::string(availableBuf) == "3.9 GiB",
                            "memory formatter reports GiB values accurately");
                        require(sony2fuji_hdr_format_memory_pair(
                                    4ull * kGiB + 1ull, 4ull * kGiB,
                                    neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                                std::string(neededBuf) == "4097 MiB" && std::string(availableBuf) == "4096 MiB",
                            "memory formatter separates close GiB values in MiB");
                        require(sony2fuji_hdr_format_memory_pair(
                                    kGiB + 1ull, kGiB - 1ull,
                                    neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                                std::string(neededBuf) == "1025 MiB" && std::string(availableBuf) == "1023 MiB",
                            "memory formatter keeps units consistent near 1 GiB");
                        require(sony2fuji_hdr_format_memory_pair(
                                    512ull, 256ull,
                                    neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                                std::string(neededBuf) == "1 MiB" && std::string(availableBuf) == "0 MiB",
                            "memory formatter separates sub-MiB shortfalls");
                        require(sony2fuji_hdr_format_memory_pair(
                                    UINT64_MAX, kGiB,
                                    neededBuf, 4, availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                            "memory formatter rejects undersized output buffer");
                        uint64_t lastNeeded = 123, lastAvailable = 456;
                        require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                                lastNeeded == 0 && lastAvailable == 0,
                            "memory shortfall getter returns 0 after non-OOM HDR calls");

                        // Direct C FFI boundary() shortfall recording and reset verification.
                        sony2fuji_session* boundarySession = nullptr;
                        require(sony2fuji_session_create(&boundarySession) == SONY2FUJI_STATUS_OK,
                            "boundary shortfall test session creation failed");
                        struct BoundarySessionGuard {
                            sony2fuji_session* s;
                            ~BoundarySessionGuard() { if (s) sony2fuji_session_destroy(s); }
                        } boundaryGuard{boundarySession};
                        sony2fuji_gpu_config cpuCfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cpuCfg), SONY2FUJI_GPU_OFF};
                        require(sony2fuji_session_set_gpu_config(boundarySession, &cpuCfg) == SONY2FUJI_STATUS_OK,
                            "boundary shortfall test GPU config failed");
                        const std::filesystem::path boundaryRoot(directory.fileSystemRepresentation);
                        const auto boundaryScratch = boundaryRoot / "boundary-shortfall-scratch";
                        std::filesystem::create_directories(boundaryScratch);
                        const auto boundaryOut = boundaryRoot / "boundary-shortfall-out.jpg";
                        auto stream = init<sony2fuji_hdr_stream_source_v1>();
                        stream.native_width = info.width;
                        stream.native_height = info.height;
                        stream.orientation_applied = 1;
                        stream.source_intent = SONY2FUJI_INTENT_FINAL;
                        stream.decode_revision = 1;
                        stream.decoder_identifier = "boundary-shortfall";
                        std::copy_n(info.source_sha256, 32, stream.source_sha256);
                        stream.finish_decode = [](void*) -> sony2fuji_status { return SONY2FUJI_STATUS_OK; };
                        auto req = init<sony2fuji_hdr_request_v1>();
                        req.hdr_processing_version = 1;
                        req.intent = SONY2FUJI_INTENT_FINAL;
                        req.temperature = 6500;
                        req.crop_width = 1;
                        req.crop_height = 1;
                        auto expCfg = init<sony2fuji_hdr_export_config_v1>();
                        expCfg.jpeg_quality = 90;
                        expCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
                        expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
                        std::copy_n(info.source_sha256, 32, expCfg.source_sha256);
                        const std::string scratchPath = boundaryScratch.u8string();
                        const std::string outPath = boundaryOut.u8string();
                        expCfg.metadata_source_path = path;
                        auto streamRes = init<sony2fuji_hdr_stream_result_v1>();
                        auto boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();

                        // 1) Budgeted OOM through boundary() records thread-local shortfall.
                        stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                            sony2fuji::hdr::admitMemory(UINT64_MAX);
                            return SONY2FUJI_STATUS_OK;
                        };
                        require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                                    scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                                boundaryDiag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                            "FFI boundary must map admitMemory shortfall to OUT_OF_MEMORY");
                        lastNeeded = 0; lastAvailable = 0;
                        require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 1 &&
                                lastNeeded == UINT64_MAX && lastNeeded > lastAvailable,
                            "FFI boundary must record needed/available shortfall bytes");
                        require(sony2fuji_hdr_format_memory_pair(
                                    lastNeeded, lastAvailable,
                                    neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                                neededBuf[0] != '\0' && availableBuf[0] != '\0',
                            "recorded FFI shortfall must format cleanly via sony2fuji_hdr_format_memory_pair");

                        // 2) Non-budget OOM through boundary() must reset prior shortfall so stale bytes do not leak.
                        stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                            return SONY2FUJI_STATUS_OUT_OF_MEMORY;
                        };
                        streamRes = init<sony2fuji_hdr_stream_result_v1>();
                        boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
                        require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                                    scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                                boundaryDiag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                            "non-budget stream OOM must still report OUT_OF_MEMORY");
                        lastNeeded = 123; lastAvailable = 456;
                        require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                                lastNeeded == 0 && lastAvailable == 0,
                            "FFI boundary must reset shortfall on non-budget OOM calls");

                        // 3) Re-record shortfall, then verify subsequent non-OOM FFI call resets it.
                        stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                            sony2fuji::hdr::admitMemory(UINT64_MAX);
                            return SONY2FUJI_STATUS_OK;
                        };
                        streamRes = init<sony2fuji_hdr_stream_result_v1>();
                        boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
                        require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                                    scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                                sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 1,
                            "FFI boundary must re-record shortfall before reset check");
                        uint32_t geomW = 0, geomH = 0;
                        boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
                        require(sony2fuji_hdr_geometry_size(64, 48, &req, &geomW, &geomH, &boundaryDiag) == SONY2FUJI_STATUS_OK &&
                                geomW == 64 && geomH == 48,
                            "non-OOM geometry call after shortfall failed");
                        lastNeeded = 123; lastAvailable = 456;
                        require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                                lastNeeded == 0 && lastAvailable == 0,
                            "FFI boundary must reset shortfall on subsequent non-OOM call");
                    }
                    const std::string legacyPath=std::string(TEST_FIXTURE_DIR)+"/hdr/apple-legacy-macos26.jpg";
                    auto legacyInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(legacyPath.c_str(),&legacyInfo,&d)==SONY2FUJI_STATUS_OK &&
                        legacyInfo.protocol==SONY2FUJI_HDR_PROTOCOL_APPLE,"Apple legacy JPEG was treated as modern XMP/ISO");
                    for (auto intent:{SONY2FUJI_INTENT_PREVIEW,SONY2FUJI_INTENT_FINAL}) {
                        auto legacyPair=init<sony2fuji_hdr_image_pair_v1>();
                        options.intent=intent; options.long_edge=intent==SONY2FUJI_INTENT_PREVIEW ? 32 : 0;
                        require(sony2fuji_hdr_decode(legacyPath.c_str(),&options,&legacyPair,&d)==SONY2FUJI_STATUS_OK,
                            "Apple legacy JPEG decode failed");
                        const auto* pixels=static_cast<const float*>(legacyPair.hdr.data);
                        require(*std::max_element(pixels,pixels+legacyPair.hdr.width*legacyPair.hdr.height*3)>1.5f,
                            "Apple legacy JPEG lost HDR expansion");
                        sony2fuji_hdr_release_pair(&legacyPair);
                    }
                    numericAcceptance(directory);
                    rasterStreamExports(directory);
                    pair=init<sony2fuji_hdr_image_pair_v1>();
                    options.intent=SONY2FUJI_INTENT_FINAL; options.long_edge=0;
                    require(sony2fuji_hdr_decode(path,&options,&pair,&d)==SONY2FUJI_STATUS_OK,"FINAL decode failed");
                    auto config=init<sony2fuji_hdr_export_config_v1>();
                    config.jpeg_quality=95; config.base_color=SONY2FUJI_HDR_COLOR_SRGB;
                    config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
                    NSURL* other=[directory URLByAppendingPathComponent:@"different-source.jpg"];
                    require([fixture(true) writeToURL:other atomically:YES],"cannot stage different metadata source");
                    auto otherInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(other.fileSystemRepresentation,&otherInfo,&d)==SONY2FUJI_STATUS_OK,
                        "cannot probe different metadata source");
                    config.metadata_source_path=other.fileSystemRepresentation;
                    std::copy_n(otherInfo.source_sha256,32,config.source_sha256);
                    NSURL* protectedOutput=[directory URLByAppendingPathComponent:@"protected.jpg"];
                    NSData* previous=[@"previous output" dataUsingEncoding:NSUTF8StringEncoding];
                    [previous writeToURL:protectedOutput atomically:YES];
                    require(sony2fuji_hdr_export_jpeg(&pair,&config,protectedOutput.fileSystemRepresentation,&d)!=SONY2FUJI_STATUS_OK &&
                        d.reason==SONY2FUJI_HDR_REASON_SOURCE_CHANGED,"unrelated metadata source was accepted");
                    require([previous isEqualToData:[NSData dataWithContentsOfURL:protectedOutput]],"failed metadata export replaced destination");
                    config.metadata_source_path=nullptr;
                    std::fill_n(config.source_sha256,32,0);
                    NSData* original=[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
                    require(sony2fuji_hdr_export_jpeg(&pair,&config,path,&d)==SONY2FUJI_STATUS_INVALID_ARGUMENT,
                        "export was allowed to replace its decoded source without metadata_source_path");
                    require([original isEqualToData:[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]]],
                        "export changed the source container");
                    NSURL* output=[directory URLByAppendingPathComponent:@"output.jpg"];
                    status=sony2fuji_hdr_export_jpeg(&pair,&config,output.fileSystemRepresentation,&d);
                    if (status) std::cerr<<"export status="<<status<<" reason="<<d.reason<<'\n';
                    require(status==SONY2FUJI_STATUS_OK,"HDR JPEG export failed");
                    NSMutableData* conflicting=[[NSData dataWithContentsOfURL:output] mutableCopy];
                    const std::string capacityTag="hdrgm:HDRCapacityMax=\"";
                    auto* text=static_cast<char*>(conflicting.mutableBytes); auto* limit=text+conflicting.length;
                    auto* capacity=std::search(text,limit,capacityTag.begin(),capacityTag.end());
                    require(capacity!=limit,"missing XMP capacity in dual metadata output");
                    capacity+=capacityTag.size(); *capacity=*capacity=='1' ? '2' : '1';
                    NSURL* conflictingFile=[directory URLByAppendingPathComponent:@"conflicting-dual.jpg"];
                    require([conflicting writeToURL:conflictingFile atomically:YES],"cannot stage conflicting metadata");
                    // Apple 标记不能绕过实际 ISO/XMP 描述的一致性检查。
                    const char* appleMarker="urn:com:apple:photo:2020:aux:hdrgainmap";
                    [conflicting appendBytes:appleMarker length:std::strlen(appleMarker)];
                    require([conflicting writeToURL:conflictingFile atomically:YES],"cannot stage mixed protocol metadata");
                    auto conflictingInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(conflictingFile.fileSystemRepresentation,&conflictingInfo,&d)==SONY2FUJI_STATUS_PROCESSING_ERROR &&
                        d.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX,"contradictory ISO/XMP descriptions were accepted");
                    {
                        // iPhone iOS 18/26 双元数据 JPEG 在副图 XMP 中使用 Adobe <rdf:Seq><rdf:li> 三通道元素而非标量属性；
                        // 撤掉 hdr_jpeg.cpp 的 validateDualMetadata 修复后，上游单通道属性解析器会报 reason=5 变红。
                        NSMutableData* seqDual=[[NSData dataWithContentsOfURL:output] mutableCopy];
                        NSString* rawXmp=[[NSString alloc] initWithBytes:seqDual.bytes length:seqDual.length encoding:NSISOLatin1StringEncoding];
                        NSRange maxAttr=[rawXmp rangeOfString:@"hdrgm:GainMapMax=\""];
                        require(maxAttr.location!=NSNotFound,"missing hdrgm:GainMapMax attribute in dual output");
                        NSRange maxEnd=[rawXmp rangeOfString:@"\"" options:0 range:NSMakeRange(NSMaxRange(maxAttr),32)];
                        require(maxEnd.location!=NSNotFound,"unterminated hdrgm:GainMapMax attribute");
                        NSString* maxVal=[rawXmp substringWithRange:NSMakeRange(NSMaxRange(maxAttr),maxEnd.location-NSMaxRange(maxAttr))];
                        NSRange selfClose=[rawXmp rangeOfString:@"/>" options:0 range:NSMakeRange(maxEnd.location,512)];
                        require(selfClose.location!=NSNotFound,"expected self-closing rdf:Description in gain-map XMP");
                        // 将标量属性改写为等价的 <hdrgm:GainMapMax><rdf:Seq><rdf:li>... 三通道元素并重建副图段。
                        const auto parts= [&]() {
                            std::vector<uint8_t> src(static_cast<const uint8_t*>(seqDual.bytes),static_cast<const uint8_t*>(seqDual.bytes)+seqDual.length);
                            return src;
                        }();
                        // 直接在副图 APP1 XMP 段内替换为 <rdf:Seq> 元素并修正该 APP1 段 2 字节长度。
                        const std::string attrStr=std::string("hdrgm:GainMapMax=\"")+maxVal.UTF8String+"\"";
                        const std::string elemStr=std::string("><hdrgm:GainMapMax><rdf:Seq><rdf:li>")+maxVal.UTF8String+
                            "</rdf:li><rdf:li>"+maxVal.UTF8String+"</rdf:li><rdf:li>"+maxVal.UTF8String+
                            "</rdf:li></rdf:Seq></hdrgm:GainMapMax></rdf:Description>";
                        std::vector<uint8_t> rewritten=parts;
                        auto attrPos=std::search(rewritten.begin(),rewritten.end(),attrStr.begin(),attrStr.end());
                        require(attrPos!=rewritten.end(),"cannot locate GainMapMax attribute bytes");
                        // 找到所属 FFE1 段头（向前找 "http://ns.adobe.com/xap/1.0/\0" 前 4 字节 FF E1 lenH lenL）
                        const std::string xmpHdr="http://ns.adobe.com/xap/1.0/";
                        auto hdrPos=rewritten.begin();
                        for (auto it=rewritten.begin(); it<attrPos; ) {
                            auto next=std::search(it,attrPos,xmpHdr.begin(),xmpHdr.end());
                            if (next==attrPos) break;
                            hdrPos=next; it=next+1;
                        }
                        require(hdrPos!=rewritten.begin() && hdrPos-rewritten.begin()>=4,"cannot locate secondary XMP APP1 header");
                        const size_t lenOffset=size_t(hdrPos-rewritten.begin())-2;
                        const size_t oldSegLen=(size_t(rewritten[lenOffset])<<8)|rewritten[lenOffset+1];
                        rewritten.erase(attrPos,attrPos+attrStr.size());
                        const std::string closeTag="/>";
                        auto closePos=std::search(rewritten.begin()+lenOffset,rewritten.end(),closeTag.begin(),closeTag.end());
                        require(closePos!=rewritten.end(),"cannot locate self-closing rdf:Description");
                        rewritten.erase(closePos,closePos+closeTag.size());
                        rewritten.insert(closePos,elemStr.begin(),elemStr.end());
                        const size_t newSegLen=oldSegLen-attrStr.size()-closeTag.size()+elemStr.size();
                        rewritten[lenOffset]=uint8_t(newSegLen>>8);
                        rewritten[lenOffset+1]=uint8_t(newSegLen&0xff);
                        NSURL* seqFile=[directory URLByAppendingPathComponent:@"apple-rdf-seq-dual.jpg"];
                        NSData* seqData=[NSData dataWithBytes:rewritten.data() length:rewritten.size()];
                        require([seqData writeToURL:seqFile atomically:YES],"cannot stage rdf:Seq dual-metadata JPEG");
                        auto seqInfo=init<sony2fuji_hdr_source_info_v1>();
                        require(sony2fuji_hdr_probe(seqFile.fileSystemRepresentation,&seqInfo,&d)==SONY2FUJI_STATUS_OK &&
                            seqInfo.protocol==SONY2FUJI_HDR_PROTOCOL_ISO_XMP,
                            "rdf:Seq three-channel XMP in dual-metadata JPEG was falsely rejected");
                    }
                    NSMutableData* xmpOnly=[[NSData dataWithContentsOfURL:output] mutableCopy];
                    const std::string isoName="urn:iso:std:iso:ts:21496:-1";
                    auto* begin=static_cast<char*>(xmpOnly.mutableBytes); auto* end=begin+xmpOnly.length;
                    for (auto* found=std::search(begin,end,isoName.begin(),isoName.end()); found!=end;
                            found=std::search(found+isoName.size(),end,isoName.begin(),isoName.end()))
                        std::fill_n(found,isoName.size(),'x');
                    NSURL* xmpFile=[directory URLByAppendingPathComponent:@"xmp-only.jpg"];
                    require([xmpOnly writeToURL:xmpFile atomically:YES],"cannot stage XMP-only fixture");
                    auto xmpInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(xmpFile.fileSystemRepresentation,&xmpInfo,&d)==SONY2FUJI_STATUS_OK &&
                        xmpInfo.protocol==SONY2FUJI_HDR_PROTOCOL_XMP,"synthesized ImageIO ISO dictionary mislabelled an XMP file");
                    NSMutableData* invalidXMP=[xmpOnly mutableCopy];
                    const std::string versionTag="hdrgm:Version";
                    auto* invalidBegin=static_cast<char*>(invalidXMP.mutableBytes); auto* invalidEnd=invalidBegin+invalidXMP.length;
                    auto* version=std::search(invalidBegin,invalidEnd,versionTag.begin(),versionTag.end());
                    require(version!=invalidEnd,"missing XMP version in test output");
                    for (;version!=invalidEnd;version=std::search(version+versionTag.size(),invalidEnd,versionTag.begin(),versionTag.end()))
                        std::fill_n(version,versionTag.size(),'x');
                    NSURL* invalidFile=[directory URLByAppendingPathComponent:@"invalid-xmp.jpg"];
                    require([invalidXMP writeToURL:invalidFile atomically:YES],"cannot stage malformed XMP");
                    auto invalidInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(invalidFile.fileSystemRepresentation,&invalidInfo,&d)==SONY2FUJI_STATUS_PROCESSING_ERROR &&
                        d.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX,"malformed modern XMP was admitted as legacy Apple");
                    [invalidXMP appendBytes:appleMarker length:std::strlen(appleMarker)];
                    require([invalidXMP writeToURL:invalidFile atomically:YES],"cannot stage malformed XMP with Apple marker");
                    invalidInfo=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(invalidFile.fileSystemRepresentation,&invalidInfo,&d)==SONY2FUJI_STATUS_PROCESSING_ERROR &&
                        d.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX,"Apple marker bypassed malformed modern XMP validation");
                    auto roundtrip=init<sony2fuji_hdr_image_pair_v1>();
                    status=sony2fuji_hdr_decode(output.fileSystemRepresentation,&options,&roundtrip,&d);
                    if (status) std::cerr<<"roundtrip status="<<status<<" reason="<<d.reason<<'\n';
                    require(status==SONY2FUJI_STATUS_OK,
                        "exported JPEG could not be decoded");
                    require(roundtrip.hdr.content_headroom>1.5,"HDR JPEG lost edited headroom");
                    sony2fuji_hdr_release_pair(&roundtrip);
                    if (sony2fuji_hdr_heif_export_available()) {
                        // C-08 红锚：HEIF 导出对元数据源只做一次整文件摘要；撤掉快照核对修复后此计数回到 2。
                        auto heifConfig=init<sony2fuji_hdr_export_config_v1>();
                        heifConfig.jpeg_quality=95; heifConfig.base_color=SONY2FUJI_HDR_COLOR_SRGB;
                        heifConfig.metadata_policy=SONY2FUJI_HDR_METADATA_ISO;
                        heifConfig.metadata_source_path=path;
                        std::copy_n(info.source_sha256,32,heifConfig.source_sha256);
                        NSURL* heifOutput=[directory URLByAppendingPathComponent:@"output.heif"];
                        sony2fuji::hdr::resetSourceHashPassCount();
                        status=sony2fuji_hdr_export_heif(&pair,&heifConfig,heifOutput.fileSystemRepresentation,&d);
                        if (status) std::cerr<<"heif export status="<<status<<" reason="<<d.reason<<'\n';
                        require(status==SONY2FUJI_STATUS_OK,"HDR HEIF export failed");
                        require(sony2fuji::hdr::sourceHashPassCount()==1,"HDR HEIF export still performs a second full-file digest pass");
                    }
                    // 编辑后全图低于参考白仍是有效的增益图来源，不能按峰值误判成坏图。
                    sony2fuji_session* session=nullptr;
                    require(sony2fuji_session_create(&session)==SONY2FUJI_STATUS_OK,"session creation failed");
                    auto settings=init<sony2fuji_hdr_request_v1>(); settings.hdr_processing_version=1;
                    settings.intent=SONY2FUJI_INTENT_FINAL; settings.temperature=6500;
                    settings.crop_width=settings.crop_height=1; settings.exposure_ev=-4;
                    auto dark=init<sony2fuji_hdr_image_pair_v1>();
                    require(sony2fuji_hdr_render(session,&pair,&settings,&dark,&d)==SONY2FUJI_STATUS_OK,"dark edit failed");
                    NSURL* darkOutput=[directory URLByAppendingPathComponent:@"dark.jpg"];
                    status=sony2fuji_hdr_export_jpeg(&dark,&config,darkOutput.fileSystemRepresentation,&d);
                    if (status) std::cerr<<"dark export status="<<status<<" reason="<<d.reason<<'\n';
                    require(status==SONY2FUJI_STATUS_OK,
                        "dark HDR encoding failed");
                    roundtrip=init<sony2fuji_hdr_image_pair_v1>();
                    status=sony2fuji_hdr_decode(darkOutput.fileSystemRepresentation,&options,&roundtrip,&d);
                    if (status) std::cerr<<"dark decode status="<<status<<" reason="<<d.reason<<'\n';
                    require(status==SONY2FUJI_STATUS_OK,"valid headroom-one HDR file rejected");
                    sony2fuji_hdr_release_pair(&roundtrip); sony2fuji_hdr_release_pair(&dark);
                    sony2fuji_session_destroy(session);
                    auto sdrConfig=init<sony2fuji_hdr_sdr_export_config_v1>();
                    sdrConfig.output_format=SONY2FUJI_OUTPUT_JPEG; sdrConfig.quality=95;
                    sdrConfig.metadata_source_path=other.fileSystemRepresentation;
                    std::copy_n(otherInfo.source_sha256,32,sdrConfig.source_sha256);
                    require(sony2fuji_hdr_export_sdr(&pair,&sdrConfig,protectedOutput.fileSystemRepresentation,&d)!=SONY2FUJI_STATUS_OK &&
                        d.reason==SONY2FUJI_HDR_REASON_SOURCE_CHANGED,"SDR export accepted unrelated metadata source");
                    require([previous isEqualToData:[NSData dataWithContentsOfURL:protectedOutput]],"failed SDR metadata export replaced destination");
                    sdrConfig.metadata_source_path=nullptr; std::fill_n(sdrConfig.source_sha256,32,0);
                    NSURL* sdrOutput=[directory URLByAppendingPathComponent:@"sdr.jpg"];
                    require(sony2fuji_hdr_export_sdr(&pair,&sdrConfig,sdrOutput.fileSystemRepresentation,&d)==SONY2FUJI_STATUS_OK,
                        "SDR rendition export failed");
                    info=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(sdrOutput.fileSystemRepresentation,&info,&d)==SONY2FUJI_STATUS_UNSUPPORTED,
                        "ordinary SDR export retained gain-map metadata");
                    require(d.reason==SONY2FUJI_HDR_REASON_NOT_HDR,
                        "ordinary SDR is indistinguishable from unsupported or damaged HDR");
                    NSMutableData* falseApple=[[NSData dataWithContentsOfURL:sdrOutput] mutableCopy];
                    [falseApple appendBytes:appleMarker length:std::strlen(appleMarker)];
                    NSURL* falseAppleFile=[directory URLByAppendingPathComponent:@"false-apple.jpg"];
                    require([falseApple writeToURL:falseAppleFile atomically:YES],"cannot stage orphan Apple marker JPEG");
                    info=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(falseAppleFile.fileSystemRepresentation,&info,&d)==SONY2FUJI_STATUS_UNSUPPORTED &&
                        d.reason==SONY2FUJI_HDR_REASON_NOT_HDR,
                        "single-stream JPEG with orphan Apple marker must classify as NOT_HDR");
                    NSMutableData* truncatedApple=[[NSData dataWithContentsOfURL:sdrOutput] mutableCopy];
                    const uint8_t partialAux[]={0xff,0xd8,0xff,0xe1,0x00,0x30};
                    [truncatedApple appendBytes:partialAux length:sizeof(partialAux)];
                    [truncatedApple appendBytes:appleMarker length:std::strlen(appleMarker)];
                    NSURL* truncatedAppleFile=[directory URLByAppendingPathComponent:@"truncated-apple-aux.jpg"];
                    require([truncatedApple writeToURL:truncatedAppleFile atomically:YES],"cannot stage truncated Apple auxiliary");
                    info=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(truncatedAppleFile.fileSystemRepresentation,&info,&d)==SONY2FUJI_STATUS_PROCESSING_ERROR &&
                        d.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX,
                        "Apple marker with truncated secondary JPEG stream must fail as MALFORMED_AUX");
                    sdrConfig.output_format=SONY2FUJI_OUTPUT_PNG;
                    NSURL* pngOutput=[directory URLByAppendingPathComponent:@"sdr.png"];
                    require(sony2fuji_hdr_export_sdr(&pair,&sdrConfig,pngOutput.fileSystemRepresentation,&d)==SONY2FUJI_STATUS_OK,
                        "SDR PNG export failed");
                    NSData* png=[NSData dataWithContentsOfURL:pngOutput];
                    require(png.length>25 && static_cast<const uint8_t*>(png.bytes)[24]==16,"SDR PNG lost existing 16-bit precision");
                    sdrConfig.output_format=SONY2FUJI_OUTPUT_DNG;
                    NSURL* dngOutput=[directory URLByAppendingPathComponent:@"sdr.dng"];
                    require(sony2fuji_hdr_export_sdr(&pair,&sdrConfig,dngOutput.fileSystemRepresentation,&d)==SONY2FUJI_STATUS_OK,
                        "SDR rendered DNG export failed");
                    TIFF* dng=TIFFOpen(dngOutput.fileSystemRepresentation,"r");
                    require(dng,"cannot inspect rendered DNG");
                    uint16_t subIfdCount=0; uint64_t* subIfds=nullptr;
                    require(TIFFGetField(dng,TIFFTAG_SUBIFD,&subIfdCount,&subIfds) && subIfdCount>=1 && subIfds &&
                          TIFFSetSubDirectory(dng,subIfds[0]), "cannot find SDR DNG image directory");
                    uint16_t bits=0,format=0; uint32_t w=0,height=0;
                    TIFFGetField(dng,TIFFTAG_BITSPERSAMPLE,&bits); TIFFGetField(dng,TIFFTAG_SAMPLEFORMAT,&format);
                    TIFFGetField(dng,TIFFTAG_IMAGEWIDTH,&w); TIFFGetField(dng,TIFFTAG_IMAGELENGTH,&height);
                    require(bits==16 && format==SAMPLEFORMAT_UINT && w==pair.sdr.width && height==pair.sdr.height,
                        "SDR DNG format/canvas changed");
                    std::vector<uint16_t> row(w*3);
                    const bool read=TIFFReadScanline(dng,row.data(),0,0)>=0; TIFFClose(dng);
                    require(read,"cannot read SDR DNG pixels");
                    const auto* expected=static_cast<const float*>(pair.sdr.data);
                    for (size_t i=0;i<row.size();++i)
                        require(std::abs(row[i]/65535.0f-std::clamp(expected[i],0.0f,1.0f))<=1.0f/65535.0f,
                            "SDR DNG used HDR or the wrong transfer");
                    NSURL* damaged=[directory URLByAppendingPathComponent:@"damaged.jpg"];
                    NSData* source=[NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path]];
                    require([[source subdataWithRange:NSMakeRange(0,source.length/2)] writeToURL:damaged atomically:YES],
                        "cannot stage damaged auxiliary fixture");
                    info=init<sony2fuji_hdr_source_info_v1>();
                    require(sony2fuji_hdr_probe(damaged.fileSystemRepresentation,&info,&d)!=SONY2FUJI_STATUS_OK &&
                        d.reason!=SONY2FUJI_HDR_REASON_NOT_HDR,"damaged HDR was classified as ordinary SDR");
                    // Privacy checks via Apple HDRImage export: default strips GPS + serial/owner, opt-in retains them.
                    {
                        NSURL* privSrc=[directory URLByAppendingPathComponent:@"apple-priv-src.jpg"];
                        std::vector<uint8_t> privTiff(280, 0);
                        privTiff[0] = privTiff[1] = 'M';
                        auto pBE16 = [&](size_t at, uint16_t v) { privTiff[at] = uint8_t(v >> 8); privTiff[at + 1] = uint8_t(v); };
                        auto pBE32 = [&](size_t at, uint32_t v) {
                            privTiff[at] = uint8_t(v >> 24); privTiff[at + 1] = uint8_t(v >> 16);
                            privTiff[at + 2] = uint8_t(v >> 8); privTiff[at + 3] = uint8_t(v);
                        };
                        pBE16(2, 42); pBE32(4, 8);
                        pBE16(8, 3);
                        pBE16(10, 0x010f); pBE16(12, 2); pBE32(14, 5); pBE32(18, 190);
                        pBE16(22, 0x8769); pBE16(24, 4); pBE32(26, 1); pBE32(30, 60);
                        pBE16(34, 0x8825); pBE16(36, 4); pBE32(38, 1); pBE32(42, 130);
                        pBE32(46, 0);
                        pBE16(60, 3);
                        pBE16(62, 0xa430); pBE16(64, 2); pBE32(66, 12); pBE32(70, 196);
                        pBE16(74, 0xa431); pBE16(76, 2); pBE32(78, 14); pBE32(82, 208);
                        pBE16(86, 0xa435); pBE16(88, 2); pBE32(90, 14); pBE32(94, 224);
                        pBE32(98, 0);
                        pBE16(130, 2);
                        pBE16(132, 0x0001); pBE16(134, 2); pBE32(136, 2); privTiff[140] = 'N'; privTiff[141] = 0;
                        pBE16(144, 0x0002); pBE16(146, 5); pBE32(148, 3); pBE32(152, 240);
                        pBE32(156, 0);
                        std::memcpy(privTiff.data() + 190, "Sony", 5);
                        std::memcpy(privTiff.data() + 196, "APPLE-OWNER", 12);
                        std::memcpy(privTiff.data() + 208, "APPLE-BODY-SN", 14);
                        std::memcpy(privTiff.data() + 224, "APPLE-LENS-SN", 14);
                        pBE32(240, 31); pBE32(244, 1);
                        pBE32(248, 0);  pBE32(252, 1);
                        pBE32(256, 0);  pBE32(260, 1);
                        sony2fuji::HDRImagePair privCpp;
                        privCpp.hdr = sony2fuji::ImageData(64, 32);
                        privCpp.sdr = sony2fuji::ImageData(64, 32);
                        privCpp.nativeWidth = 64;
                        privCpp.nativeHeight = 32;
                        privCpp.sourceHeadroom = 4.0f;
                        for (int y = 0; y < 32; ++y) {
                            for (int x = 0; x < 64; ++x) {
                                privCpp.sdr.at(x, y) = {0.18f, 0.5f, 0.8f};
                                privCpp.hdr.at(x, y) = {0.72f, 2.0f, 3.2f};
                            }
                        }
                        const auto fullWithExif = sony2fuji::hdr::encodeJPEG(
                            privCpp, 95, SONY2FUJI_HDR_COLOR_SRGB,
                            [&](const std::vector<uint8_t>& baseNoExif) {
                                require(baseNoExif.size() > 2 && baseNoExif[0] == 0xFF && baseNoExif[1] == 0xD8,
                                    "unexpected JPEG base header");
                                std::vector<uint8_t> baseWithExif;
                                const size_t app1Len = privTiff.size() + 8;
                                baseWithExif.reserve(baseNoExif.size() + 4 + app1Len);
                                baseWithExif.push_back(0xFF); baseWithExif.push_back(0xD8);
                                baseWithExif.push_back(0xFF); baseWithExif.push_back(0xE1);
                                baseWithExif.push_back(uint8_t(app1Len >> 8)); baseWithExif.push_back(uint8_t(app1Len & 0xFF));
                                baseWithExif.insert(baseWithExif.end(), {'E', 'x', 'i', 'f', 0, 0});
                                baseWithExif.insert(baseWithExif.end(), privTiff.begin(), privTiff.end());
                                baseWithExif.insert(baseWithExif.end(), baseNoExif.begin() + 2, baseNoExif.end());
                                return baseWithExif;
                            });
                        NSData* privData = [NSData dataWithBytes:fullWithExif.data() length:fullWithExif.size()];
                        require([privData writeToURL:privSrc atomically:YES], "cannot author Apple JPEG privacy fixture");

                        auto privInfo=init<sony2fuji_hdr_source_info_v1>();
                        require(sony2fuji_hdr_probe(privSrc.fileSystemRepresentation,&privInfo,&d)==SONY2FUJI_STATUS_OK,
                            "Apple privacy fixture probe failed");
                        auto privPair=init<sony2fuji_hdr_image_pair_v1>();
                        options.intent=SONY2FUJI_INTENT_FINAL; options.long_edge=0;
                        require(sony2fuji_hdr_decode(privSrc.fileSystemRepresentation,&options,&privPair,&d)==SONY2FUJI_STATUS_OK,
                            "Apple privacy fixture decode failed");
                        for (bool incLoc : {false, true}) {
                            for (bool incSer : {false, true}) {
                                uint32_t pol = SONY2FUJI_HDR_METADATA_ISO_XMP;
                                if (incLoc) pol |= SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION;
                                if (incSer) pol |= SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS;
                                auto privCfg=init<sony2fuji_hdr_export_config_v1>();
                                privCfg.jpeg_quality=95; privCfg.base_color=SONY2FUJI_HDR_COLOR_SRGB;
                                privCfg.metadata_policy=pol;
                                privCfg.metadata_source_path=privSrc.fileSystemRepresentation;
                                std::copy_n(privInfo.source_sha256,32,privCfg.source_sha256);
                                NSURL* hdrOut=[directory URLByAppendingPathComponent:
                                    [NSString stringWithFormat:@"apple-priv-hdr-%d-%d.jpg", int(incLoc), int(incSer)]];
                                require(sony2fuji_hdr_export_jpeg(&privPair,&privCfg,hdrOut.fileSystemRepresentation,&d)==SONY2FUJI_STATUS_OK,
                                    "Apple HDR JPEG privacy export failed");
                                CGImageSourceRef outSrc = CGImageSourceCreateWithURL((__bridge CFURLRef)hdrOut, nil);
                                NSDictionary* outProps = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(outSrc, 0, nil));
                                CFRelease(outSrc);
                                NSDictionary* outGps = outProps[(__bridge NSString*)kCGImagePropertyGPSDictionary];
                                NSDictionary* outExif = outProps[(__bridge NSString*)kCGImagePropertyExifDictionary];
                                require((outGps != nil) == incLoc, "Apple HDR JPEG GPS privacy mismatch");
                                bool hasSer = [outExif[(__bridge NSString*)kCGImagePropertyExifBodySerialNumber] isEqual:@"APPLE-BODY-SN"] &&
                                              [outExif[(__bridge NSString*)kCGImagePropertyExifLensSerialNumber] isEqual:@"APPLE-LENS-SN"] &&
                                              [outExif[(__bridge NSString*)kCGImagePropertyExifCameraOwnerName] isEqual:@"APPLE-OWNER"];
                                require(hasSer == incSer, "Apple HDR JPEG serial/owner privacy mismatch");

                                sony2fuji_hdr_sdr_export_config_v2 sdrV2{};
                                sdrV2.base.version = SONY2FUJI_HDR_VERSION;
                                sdrV2.base.struct_size = sizeof(sdrV2);
                                sdrV2.base.output_format = SONY2FUJI_OUTPUT_JPEG;
                                sdrV2.base.quality = 95;
                                sdrV2.base.metadata_source_path = privSrc.fileSystemRepresentation;
                                std::copy_n(privInfo.source_sha256, 32, sdrV2.base.source_sha256);
                                sdrV2.metadata_policy =
                                    (incLoc ? SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION : 0u) |
                                    (incSer ? SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS : 0u);
                                NSURL* sdrOut=[directory URLByAppendingPathComponent:
                                    [NSString stringWithFormat:@"apple-priv-sdr-%d-%d.jpg", int(incLoc), int(incSer)]];
                                require(sony2fuji_hdr_export_sdr(&privPair,&sdrV2.base,sdrOut.fileSystemRepresentation,&d)==SONY2FUJI_STATUS_OK,
                                    "Apple HDR SDR v2 privacy export failed");
                                CGImageSourceRef sdrSrc = CGImageSourceCreateWithURL((__bridge CFURLRef)sdrOut, nil);
                                NSDictionary* sdrProps = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(sdrSrc, 0, nil));
                                CFRelease(sdrSrc);
                                NSDictionary* sdrGps = sdrProps[(__bridge NSString*)kCGImagePropertyGPSDictionary];
                                NSDictionary* sdrExif = sdrProps[(__bridge NSString*)kCGImagePropertyExifDictionary];
                                require((sdrGps != nil) == incLoc, "Apple HDR SDR v2 GPS privacy mismatch");
                                bool hasSdrSer = [sdrExif[(__bridge NSString*)kCGImagePropertyExifBodySerialNumber] isEqual:@"APPLE-BODY-SN"] &&
                                                 [sdrExif[(__bridge NSString*)kCGImagePropertyExifLensSerialNumber] isEqual:@"APPLE-LENS-SN"] &&
                                                 [sdrExif[(__bridge NSString*)kCGImagePropertyExifCameraOwnerName] isEqual:@"APPLE-OWNER"];
                                require(hasSdrSer == incSer, "Apple HDR SDR v2 serial/owner privacy mismatch");
                            }
                        }
                        sony2fuji_hdr_release_pair(&privPair);
                    }
                    sony2fuji_hdr_release_pair(&pair);
                }
                [NSFileManager.defaultManager removeItemAtURL:directory error:nil];
                std::cout << "PASS hdr_image_decode\n"; return 0;
            } catch (const std::exception& e) {
                if (std::getenv("RAWLAB_HDR_KEEP_TEST")) std::cerr<<"fixture directory="<<directory.fileSystemRepresentation<<'\n';
                else [NSFileManager.defaultManager removeItemAtURL:directory error:nil];
                std::cerr << "FAIL: " << e.what() << '\n'; return 1;
            }
        }
        return 77;
    }
}
