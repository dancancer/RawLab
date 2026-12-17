#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/raw_processor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

[[noreturn]] void fail(const std::string& msg) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
}

void require(bool cond, const std::string& msg) {
    if (!cond) {
        fail(msg);
    }
}

sony2fuji_jpeg_size_estimate_config_v1 makeConfig(
    uint32_t nw = 4000,
    uint32_t nh = 3000,
    uint32_t longEdge = 0,
    uint32_t quality = 95,
    uint32_t colorSpace = SONY2FUJI_EXPORT_COLOR_SRGB,
    uint32_t codec = SONY2FUJI_ESTIMATE_SDR_JPEG
) {
    sony2fuji_jpeg_size_estimate_config_v1 cfg{};
    cfg.version = SONY2FUJI_JPEG_SIZE_ESTIMATE_CONFIG_V1_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.native_width = nw;
    cfg.native_height = nh;
    cfg.long_edge = longEdge;
    cfg.jpeg_quality = quality;
    cfg.color_space = colorSpace;
    cfg.codec = codec;
    cfg.reserved = 0;
    return cfg;
}

sony2fuji_jpeg_size_estimate_result_v1 makeResult() {
    sony2fuji_jpeg_size_estimate_result_v1 res{};
    res.version = SONY2FUJI_JPEG_SIZE_ESTIMATE_RESULT_V1_VERSION;
    res.struct_size = sizeof(res);
    return res;
}

struct SampleRgb {
    std::vector<uint8_t> rgb;
    std::vector<uint8_t> rgba;
    std::vector<uint8_t> bgra;
};

SampleRgb makePhotographicPattern(uint32_t w, uint32_t h) {
    SampleRgb out;
    out.rgb.resize(static_cast<size_t>(w) * h * 3u);
    out.rgba.resize(static_cast<size_t>(w) * h * 4u);
    out.bgra.resize(static_cast<size_t>(w) * h * 4u);
    uint32_t rng = 0x13579BDFu;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            rng = rng * 1664525u + 1013904223u;
            const int grain = static_cast<int>((rng >> 24) & 0x0Fu) - 8;
            const double fx = static_cast<double>(x) / std::max(1u, w - 1u);
            const double fy = static_cast<double>(y) / std::max(1u, h - 1u);
            const double wave = 0.5 + 0.5 * std::sin(fx * 28.0) * std::cos(fy * 22.0);
            const int r = std::clamp(static_cast<int>(std::llround(40.0 + 180.0 * fx + 20.0 * wave)) + grain, 0, 255);
            const int g = std::clamp(static_cast<int>(std::llround(35.0 + 170.0 * fy + 25.0 * wave)) + grain, 0, 255);
            const int b = std::clamp(static_cast<int>(std::llround(50.0 + 160.0 * (1.0 - fx) * wave)) + grain, 0, 255);
            const size_t i3 = (static_cast<size_t>(y) * w + x) * 3u;
            const size_t i4 = (static_cast<size_t>(y) * w + x) * 4u;
            out.rgb[i3 + 0] = static_cast<uint8_t>(r);
            out.rgb[i3 + 1] = static_cast<uint8_t>(g);
            out.rgb[i3 + 2] = static_cast<uint8_t>(b);
            out.rgba[i4 + 0] = static_cast<uint8_t>(r);
            out.rgba[i4 + 1] = static_cast<uint8_t>(g);
            out.rgba[i4 + 2] = static_cast<uint8_t>(b);
            out.rgba[i4 + 3] = 255u;
            out.bgra[i4 + 0] = static_cast<uint8_t>(b);
            out.bgra[i4 + 1] = static_cast<uint8_t>(g);
            out.bgra[i4 + 2] = static_cast<uint8_t>(r);
            out.bgra[i4 + 3] = 255u;
        }
    }
    return out;
}

void testValidationMatrix() {
    auto cfg = makeConfig();
    auto res = makeResult();

    require(sony2fuji_estimate_jpeg_file_size(nullptr, nullptr, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "null config rejected");
    require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "null result rejected");

    {
        auto bad = cfg;
        bad.version = 2;
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "bad config version rejected");
    }
    {
        auto bad = cfg;
        bad.struct_size -= 4;
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "bad config struct_size rejected");
    }
    {
        auto bad = cfg;
        bad.reserved = 1;
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "nonzero reserved rejected");
    }
    {
        auto badRes = res;
        badRes.version = 0;
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, &badRes) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "bad result version rejected");
    }
    {
        auto badRes = res;
        badRes.struct_size -= 4;
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, &badRes) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "bad result struct_size rejected");
    }
    for (uint32_t nw : {0u, 4000u}) {
        for (uint32_t nh : {0u, 3000u}) {
            if (nw > 0 && nh > 0) continue;
            auto bad = makeConfig(nw, nh);
            require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    "zero native dimension rejected");
        }
    }
    {
        auto bad = makeConfig(4000, 3000, 65501);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "long_edge > 65500 rejected");
    }
    {
        auto bad = makeConfig(65501, 3000, 0);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "native > 65500 with long_edge=0 rejected");
    }
    {
        auto ok = makeConfig(65501, 3000, 4096);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &ok, &res) == SONY2FUJI_STATUS_OK,
                "native > 65500 with long_edge <= 65500 succeeds");
        require(res.output_width == 4096 && res.output_height == 188,
                "native > 65500 downscaled half-up");
    }
    for (uint32_t badQ : {0u, 101u, 999u}) {
        auto bad = makeConfig(4000, 3000, 0, badQ);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "invalid jpeg_quality rejected");
    }
    {
        auto bad = makeConfig(4000, 3000, 0, 95, 4);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "invalid color_space rejected");
    }
    {
        auto bad = makeConfig(4000, 3000, 0, 95, 0, 2);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &bad, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "invalid codec rejected");
    }

    // Preview buffer validation
    std::vector<uint8_t> pixels(64 * 48 * 4, 128);
    sony2fuji_buffer buf{};
    buf.data = pixels.data();
    buf.size_bytes = pixels.size();
    buf.width = 64;
    buf.height = 48;
    buf.stride_bytes = 64 * 4;
    buf.pixel_format = SONY2FUJI_PIXEL_RGBA8;

    {
        auto badBuf = buf;
        badBuf.data = nullptr;
        require(sony2fuji_estimate_jpeg_file_size(&badBuf, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "preview null data rejected");
    }
    {
        auto badBuf = buf;
        badBuf.width = 0;
        require(sony2fuji_estimate_jpeg_file_size(&badBuf, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "preview zero width rejected");
    }
    {
        auto badBuf = buf;
        badBuf.pixel_format = SONY2FUJI_PIXEL_RGBA16;
        require(sony2fuji_estimate_jpeg_file_size(&badBuf, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "preview RGBA16 rejected");
    }
    {
        auto badBuf = buf;
        badBuf.stride_bytes = 64 * 4 - 1;
        require(sony2fuji_estimate_jpeg_file_size(&badBuf, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "preview short stride rejected");
    }
    {
        auto badBuf = buf;
        badBuf.size_bytes = pixels.size() - 1;
        require(sony2fuji_estimate_jpeg_file_size(&badBuf, &cfg, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "preview short size_bytes rejected");
    }
    std::cout << "  [OK] validation matrix\n";
}

void testLimitLongEdgeNoUpscaleParity() {
    auto res = makeResult();
    // No upscale when long_edge >= max(native_width, native_height)
    {
        auto cfg = makeConfig(1200, 800, 2048);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "no-upscale succeeds");
        require(res.output_width == 1200 && res.output_height == 800,
                "long_edge >= native keeps native dimensions");
    }
    // Exact half-up rounding parity with render_params.cpp
    {
        auto cfg = makeConfig(6000, 4000, 2048);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "downscale succeeds");
        require(res.output_width == 2048 && res.output_height == 1365,
                "6000x4000 -> 2048x1365 half-up parity");
    }
    {
        auto cfg = makeConfig(1000, 999, 500);
        require(sony2fuji_estimate_jpeg_file_size(nullptr, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "odd ratio half-up succeeds");
        // 999 * 500 / 1000 = 499.5 -> half-up = (499500 + 500) / 1000 = 500
        require(res.output_width == 500 && res.output_height == 500,
                "half-up rounding matches render_params.cpp");
    }
    std::cout << "  [OK] LimitLongEdge no-upscale & rounding parity\n";
}

void testPixelFormatParityAndAspectFallback() {
    SampleRgb sample = makePhotographicPattern(320, 240);
    auto cfg = makeConfig(4000, 3000, 0, 95);

    sony2fuji_buffer rgbBuf{sample.rgb.data(), sample.rgb.size(), 320, 240, 320 * 3u, SONY2FUJI_PIXEL_RGB8};
    sony2fuji_buffer rgbaBuf{sample.rgba.data(), sample.rgba.size(), 320, 240, 320 * 4u, SONY2FUJI_PIXEL_RGBA8};
    sony2fuji_buffer bgraBuf{sample.bgra.data(), sample.bgra.size(), 320, 240, 320 * 4u, SONY2FUJI_PIXEL_BGRA8};

    auto rRgb = makeResult();
    auto rRgba = makeResult();
    auto rBgra = makeResult();
    require(sony2fuji_estimate_jpeg_file_size(&rgbBuf, &cfg, &rRgb) == SONY2FUJI_STATUS_OK, "RGB8 ok");
    require(sony2fuji_estimate_jpeg_file_size(&rgbaBuf, &cfg, &rRgba) == SONY2FUJI_STATUS_OK, "RGBA8 ok");
    require(sony2fuji_estimate_jpeg_file_size(&bgraBuf, &cfg, &rBgra) == SONY2FUJI_STATUS_OK, "BGRA8 ok");

    require(rRgb.used_image_sample == 1 && rRgba.used_image_sample == 1 && rBgra.used_image_sample == 1,
            "all 3 pixel formats use image sample");
    require(rRgb.estimated_bytes == rRgba.estimated_bytes && rRgb.estimated_bytes == rBgra.estimated_bytes,
            "RGB8/RGBA8/BGRA8 swizzle produces identical estimated_bytes");
    require(rRgb.min_bytes == rBgra.min_bytes && rRgb.max_bytes == rBgra.max_bytes,
            "RGB8/BGRA8 produce identical min/max bounds");

    // Transient crop/rotation aspect mismatch (> 5%) must fall back cleanly to used_image_sample == 0
    auto cropCfg = makeConfig(4000, 2000, 0, 95); // 2.0 aspect vs 1.333 preview aspect
    auto rFallback = makeResult();
    require(sony2fuji_estimate_jpeg_file_size(&bgraBuf, &cropCfg, &rFallback) == SONY2FUJI_STATUS_OK,
            "aspect mismatch falls back with OK");
    require(rFallback.used_image_sample == 0, "aspect mismatch sets used_image_sample == 0");

    auto rNull = makeResult();
    require(sony2fuji_estimate_jpeg_file_size(nullptr, &cropCfg, &rNull) == SONY2FUJI_STATUS_OK,
            "null batch fallback ok");
    require(rNull.used_image_sample == 0 && rNull.estimated_bytes == rFallback.estimated_bytes,
            "aspect fallback matches null fallback");
    std::cout << "  [OK] RGB8/RGBA8/BGRA8 parity & transient aspect-mismatch fallback\n";
}

void testMonotonicityAndSubsamplingThreshold() {
    SampleRgb sample = makePhotographicPattern(320, 240);
    sony2fuji_buffer buf{sample.rgb.data(), sample.rgb.size(), 320, 240, 320 * 3u, SONY2FUJI_PIXEL_RGB8};

    // Sampled monotonicity across quality 80 -> 90 -> 91 -> 95 -> 100 (and null fallback)
    for (bool useBuf : {false, true}) {
        const sony2fuji_buffer* b = useBuf ? &buf : nullptr;
        uint64_t prev = 0;
        uint64_t q90Bytes = 0;
        uint64_t q91Bytes = 0;
        for (uint32_t q : {80u, 90u, 91u, 95u, 100u}) {
            auto cfg = makeConfig(4000, 3000, 0, q);
            auto res = makeResult();
            require(sony2fuji_estimate_jpeg_file_size(b, &cfg, &res) == SONY2FUJI_STATUS_OK, "monotonic q ok");
            require(res.min_bytes <= res.estimated_bytes && res.estimated_bytes <= res.max_bytes,
                    "min <= est <= max");
            require(res.estimated_bytes > prev, "estimate strictly increases with quality");
            prev = res.estimated_bytes;
            if (q == 90u) q90Bytes = res.estimated_bytes;
            if (q == 91u) q91Bytes = res.estimated_bytes;
        }
        // q > 90 switches 4:2:0 -> 4:4:4, producing a clear step over q <= 90
        require(q91Bytes > static_cast<uint64_t>(double(q90Bytes) * 1.10),
                "q=91 (4:4:4) noticeably larger than q=90 (4:2:0)");

        // Dimension monotonicity
        uint64_t prevDim = 0;
        for (uint32_t edge : {1024u, 2048u, 3000u, 4096u, 0u}) {
            auto cfg = makeConfig(6000, 4500, edge, 95);
            auto res = makeResult();
            require(sony2fuji_estimate_jpeg_file_size(b, &cfg, &res) == SONY2FUJI_STATUS_OK, "dim q ok");
            require(res.estimated_bytes > prevDim, "estimate increases with output dimensions");
            prevDim = res.estimated_bytes;
        }

        // HDR JPEG > SDR JPEG for same dimensions and quality
        auto sdrCfg = makeConfig(4000, 3000, 0, 95, SONY2FUJI_EXPORT_COLOR_SRGB, SONY2FUJI_ESTIMATE_SDR_JPEG);
        auto hdrCfg = makeConfig(4000, 3000, 0, 95, SONY2FUJI_EXPORT_COLOR_SRGB, SONY2FUJI_ESTIMATE_HDR_JPEG);
        auto sdrRes = makeResult();
        auto hdrRes = makeResult();
        require(sony2fuji_estimate_jpeg_file_size(b, &sdrCfg, &sdrRes) == SONY2FUJI_STATUS_OK &&
                sony2fuji_estimate_jpeg_file_size(b, &hdrCfg, &hdrRes) == SONY2FUJI_STATUS_OK,
                "sdr/hdr estimate ok");
        require(hdrRes.estimated_bytes > sdrRes.estimated_bytes, "HDR JPEG estimate exceeds SDR JPEG");
    }
    std::cout << "  [OK] quality/dimension monotonicity & 4:2:0->4:4:4 step\n";
}

void testCalibrationAgainstRealEncodedJpeg() {
    const uint32_t w = 1024;
    const uint32_t h = 768;
    SampleRgb sample = makePhotographicPattern(w, h);
    sony2fuji::ImageData image(static_cast<int>(w), static_cast<int>(h));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
            image.at(static_cast<int>(x), static_cast<int>(y)) = sony2fuji::RGB(
                sample.rgb[i + 0] / 255.0f,
                sample.rgb[i + 1] / 255.0f,
                sample.rgb[i + 2] / 255.0f
            );
        }
    }

    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / "rawlab_jpeg_est_test";
    std::filesystem::create_directories(tmpDir);

    sony2fuji_buffer buf{sample.rgb.data(), sample.rgb.size(), w, h, w * 3u, SONY2FUJI_PIXEL_RGB8};
    for (uint32_t q : {80u, 90u, 95u, 100u}) {
        const std::filesystem::path jpgPath = tmpDir / ("cal_q" + std::to_string(q) + ".jpg");
        require(sony2fuji::ImageEncoder::saveJPEG(image, jpgPath.string(), static_cast<int>(q)) ==
                    sony2fuji::ErrorCode::Success,
                "ImageEncoder::saveJPEG succeeds");
        const uint64_t actualBytes = std::filesystem::file_size(jpgPath);
        std::filesystem::remove(jpgPath);

        auto cfg = makeConfig(w, h, 0, q);
        auto res = makeResult();
        require(sony2fuji_estimate_jpeg_file_size(&buf, &cfg, &res) == SONY2FUJI_STATUS_OK,
                "calibration estimate ok");
        require(res.used_image_sample == 1, "calibration used sample");

        const double ratio = static_cast<double>(res.estimated_bytes) / static_cast<double>(actualBytes);
        std::cout << "    calibration q=" << q << ": actual=" << actualBytes
                  << " B, est=" << res.estimated_bytes << " B (ratio=" << ratio << ")\n";
        require(ratio >= 0.70 && ratio <= 1.35,
                "sampled estimate stays within calibration tolerance of real encoded JPEG");
    }
    std::filesystem::remove_all(tmpDir);
    std::cout << "  [OK] calibration tolerance against real encoded JPEG\n";
}

} // namespace

int main() {
    testValidationMatrix();
    testLimitLongEdgeNoUpscaleParity();
    testPixelFormatParityAndAspectFallback();
    testMonotonicityAndSubsamplingThreshold();
    testCalibrationAgainstRealEncodedJpeg();
    std::cout << "ALL jpeg_size_estimate TESTS PASSED\n";
    return 0;
}
