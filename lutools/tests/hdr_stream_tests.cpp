#include "test_harness.h"
#include "pipeline/hdr/hdr_stream.h"
#include "pipeline/hdr/hdr_rendering.h"
#include "domain/hdr/hdr_look.h"
#include "codecs/hdr/hdr_jpeg.h"
#include "base/hdr_srgb_lut.h"
#include "codecs/hdr/hdr_storage.h"
#include "base/processing_cancellation.h"
#include "codecs/hdr/hdr_image.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#endif
#include <iostream>
#include <stdexcept>
#include <chrono>

using namespace sony2fuji;
namespace fs = std::filesystem;

namespace {
using rawlab::test::require;
HDRImagePair fixture() {
    HDRImagePair pair;
    pair.hdr = ImageData(529, 317); pair.sdr = ImageData(529, 317);
    pair.nativeWidth = 529; pair.nativeHeight = 317;
    for (int y = 0; y < 317; ++y) for (int x = 0; x < 529; ++x) {
        const float v = float((x * 7 + y * 3) % 997) / 997;
        pair.hdr.at(x, y) = {v * 5 - .03f, v * 3, v * 1.7f};
        pair.sdr.at(x, y) = {v * .8f, v * .7f, v * .5f};
    }
    return pair;
}

void interruptSDRJPEGAfterGrowth() {
    constexpr uint32_t width = 1024, height = 256, interruptRow = 128;
    std::vector<RGB> pixels(size_t(width) * height);
    uint32_t seed = 1;
    auto sample = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 24) / 255;
    };
    for (auto& pixel : pixels) pixel = {sample(), sample(), sample()};
    auto row = [&](uint32_t y) { return pixels.data() + size_t(y) * width; };
    // Even the prefix exceeds jpeg_mem_dest's initial 4096-byte buffer.
    require(hdr::encodeSDRJPEGRows(width, interruptRow - 16, 100, row).size() > 4096,
        "SDR cancellation fixture must grow the encoder buffer before interruption");

    bool cancel = false, cancelled = false;
    uint32_t rowsRead = 0;
    // One scope per encode: the cancellation latch belongs to the scope's operation, so a
    // fired pulse must not leak into the following rejection/recovery encodes.
    try {
        ProcessingCancellationScope cancellation({[](void* context) { return *static_cast<bool*>(context) ? 1 : 0; }, &cancel});
        (void)hdr::encodeSDRJPEGRows(width, height, 100, [&](uint32_t y) {
            cancel = ++rowsRead == interruptRow;
            return row(y);
        });
    } catch (const ProcessingCancelled&) { cancelled = true; }
    require(cancelled && rowsRead == interruptRow, "SDR encode did not cancel after buffer growth");

    cancel = false;
    bool rejected = false;
    try {
        ProcessingCancellationScope cancellation({[](void* context) { return *static_cast<bool*>(context) ? 1 : 0; }, &cancel});
        (void)hdr::encodeSDRJPEGRows(width, height, 100, [&](uint32_t y) {
            return y == interruptRow ? nullptr : row(y);
        });
    } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, "SDR encode did not reject a missing row after buffer growth");
    require(!hdr::encodeSDRJPEGRows(width, height, 100, row).empty(), "SDR encode did not recover");
}

void verifySrgbLutBitExact() {
    const float edgeValues[] = {
        -1.0f, -1e-6f, -0.0f, 0.0f, 1e-12f, 0.0031307f, 0.0031308f, 0.0031309f,
        std::nextafter(0.0031308f, -1.0f), std::nextafter(0.0031308f, 1.0f),
        0.5f, 1.0f - 1e-7f, 1.0f, 1.0001f, 100.0f, std::numeric_limits<float>::infinity()
    };
    for (float v : edgeValues) {
        require(hdr::srgbToUInt8(v) == hdr::exactSrgbToUInt8(v), "srgbToUInt8 mismatch on edge value");
    }
    constexpr size_t kBuckets = 16384;
    for (size_t i = 0; i < kBuckets; ++i) {
        const float boundary = float(i) / float(kBuckets);
        const float probes[] = {
            std::nextafter(boundary, -1.0f),
            boundary,
            std::nextafter(boundary, 2.0f),
            float(i + 0.5) / float(kBuckets),
        };
        for (float v : probes) {
            require(hdr::srgbToUInt8(v) == hdr::exactSrgbToUInt8(v), "srgbToUInt8 mismatch at bucket boundary");
        }
    }
    for (int i = 0; i <= 200000; ++i) {
        const float v = float(i) / 200000.0f;
        require(hdr::srgbToUInt8(v) == hdr::exactSrgbToUInt8(v), "srgbToUInt8 mismatch in dense sweep");
    }
}

void largeCanvasClarity(const fs::path& root) {
    HDRImagePair pair;
    pair.hdr = ImageData(16, 8000); pair.sdr = ImageData(16, 8000);
    pair.nativeWidth = 16; pair.nativeHeight = 8000;
    for (int y = 0; y < 8000; ++y) for (int x = 0; x < 16; ++x) {
        const float value = std::exp2(.3f * std::sin(y * .03f) + x * .01f);
        pair.hdr.at(x, y) = {value * 2, value, value * .5f};
        pair.sdr.at(x, y) = {value * .2f, value * .1f, value * .05f};
    }
    HDRRowSource source;
    source.width = 16; source.height = 8000;
    source.read = [&](bool hdr, uint32_t row, uint32_t count, RGB* output) {
        const auto& image = hdr ? pair.hdr : pair.sdr;
        std::copy_n(image.pixels.data() + size_t(row) * 16, size_t(count) * 16, output);
    };
    source.finish = [] {};
    HDRRenderOptions options;
    options.processingVersion = SONY2FUJI_HDR_PROCESSING_DETAIL_VERSION;
    options.detail.clarity = .75f;
    require(options.detail.halo(16, 8000) == 40, "8k stream clarity retained the preview-sized halo cap");
    const auto expected = renderHDRPair(pair, options);
    for (bool hdr : {true, false}) {
        const auto jpeg = hdr ? hdr::encodeJPEG(expected, 95, SONY2FUJI_HDR_COLOR_SRGB)
                              : hdr::encodeSDRJPEG(expected.sdr, 95);
        const auto streamed = hdr::encodeStream(source, options, hdr, 95, SONY2FUJI_HDR_COLOR_SRGB, root);
        require(jpeg == streamed.jpeg && fs::is_empty(root), "8k clarity stream differs from full-frame output or leaked its spool");
    }
}
}

int main(int argc, char* argv[]) {
    if (argc != 2) return 2;
    auto root = fs::temp_directory_path() / ("rawlab-stream-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        verifySrgbLutBitExact();
        interruptSDRJPEGAfterGrowth();
        fs::create_directory(root);
        largeCanvasClarity(root);
        auto pair = fixture();
        const auto look = HDRLook::load(argv[1]);
        int reads = 0, finishes = 0, failAfter = -1;
        bool cancel = false;
        HDRRowSource source;
        source.width = pair.hdr.width; source.height = pair.hdr.height;
        source.read = [&](bool hdr, uint32_t row, uint32_t count, RGB* result) {
            if (++reads == failAfter) throw std::runtime_error("injected decoder read failure");
            const auto& image = hdr ? pair.hdr : pair.sdr;
            require(row + count <= uint32_t(image.height), "Source reader asked outside native canvas");
            std::copy_n(image.pixels.data() + size_t(row) * image.width, size_t(count) * image.width, result);
        };
        source.finish = [&] { ++finishes; };
        HDRRenderOptions options;
        options.exposureEV = .25f; options.temperature = 7200; options.tint = 5;
        options.contrast = 12; options.highlights = -17; options.shadows = 7;
        int passed = 0;
        for (int transform = 0; transform < 7; ++transform) for (bool hdr : {true, false}) {
            options.geometry = {};
            if (transform) {
                options.geometry.quarter_turns = 1; options.geometry.flip_horizontal = true;
                options.geometry.crop_x = .13f; options.geometry.crop_width = .69f;
                options.geometry.crop_y = .07f; options.geometry.crop_height = .81f;
            }
            if (transform >= 2) {
                options.geometry.straighten_degrees = -13.5f;
                options.geometry.perspective_horizontal = .31f; options.geometry.perspective_vertical = -.22f;
            }
            if (transform >= 3) {
                options.processingVersion = SONY2FUJI_HDR_PROCESSING_EFFECTS_VERSION;
                options.effects = {-65, 35, 20, 60, 45, 70, 30, 65};
                options.rendition.peakLimitEV = 1.5f;
            }
            if (transform >= 4) {
                options.processingVersion = kHdrProcessingDetailVersion;
                options.detail = {1.3f, .65f, -.4f, .72f};
            }
            if (transform >= 5) {
                options.processingVersion = kHdrProcessingLookVersion;
                options.look = look;
                options.lookStrength = 1.1f;
            }
            if (transform == 6) {
                options.processingVersion = kHdrProcessingChannelCurvesVersion;
                options.tone.channels[0] = {ToneCurveMode::Custom, 3, {{{0,0},{.5,.6},{1,1}}}};
            }
            for (uint32_t edge : {0u, 151u}) {
                options.longEdge = edge;
                const auto expected = renderHDRPair(pair, options);
                const auto jpeg = hdr ? hdr::encodeJPEG(expected, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3)
                                      : hdr::encodeSDRJPEG(expected.sdr, 95);
                const auto result = hdr::encodeStream(source, options, hdr, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
                require(jpeg == result.jpeg, "Stream JPEG differs from full-frame reference");
                require(result.width == uint32_t(expected.hdr.width) && result.height == uint32_t(expected.hdr.height), "Output size differs");
                require(result.outputNativeWidth == expected.outputNativeWidth && result.outputNativeHeight == expected.outputNativeHeight,
                    "Native geometry size differs after resize");
                if (hdr) require(result.editedHeadroom == expected.editedHeadroom, "Edited headroom differs");
                require(fs::is_empty(root), "Successful stream left temporary files");
                {
                    const auto files = hdr::renderStreamFiles(source, options, hdr, root);
                    require(files.result.width == uint32_t(expected.hdr.width) && files.result.height == uint32_t(expected.hdr.height),
                        "Tiled output file dimensions differ");
                    for (bool high : {false, true}) {
                        if (high && !hdr) continue;
                        const auto& plane = high ? expected.hdr : expected.sdr;
                        hdr::storage::File pixels(high ? files.hdr : files.sdr);
                        std::vector<RGB> row(plane.width);
                        require(pixels.size() == plane.pixels.size() * sizeof(RGB), "Tiled output file is incomplete");
                        // HEIF 会随机索取区域，反向读取同时验证尾块和稳定的全局坐标。
                        for (int y = plane.height - 1; y >= 0; --y) {
                            pixels.read(uint64_t(y) * row.size() * sizeof(RGB), row.data(), row.size() * sizeof(RGB));
                            require(std::memcmp(row.data(), plane.pixels.data() + size_t(y) * plane.width, row.size() * sizeof(RGB)) == 0,
                                "Tiled float output differs from full-frame pixels");
                        }
                    }
                    if (hdr) {
                        float peak = 1.001f;
                        for (const auto& pixel : expected.hdr.pixels) peak = std::max({peak, pixel.r, pixel.g, pixel.b});
                        require(files.rgbHeadroom == peak && files.result.editedHeadroom == expected.editedHeadroom,
                            "Tiled RGB peak or luminance headroom differs");
                    }
                }
                require(fs::is_empty(root), "Tiled output ownership left temporary files");
                passed += 2;
            }
        }
        require(finishes == passed, "Decoder was not released once per completed decode");
        reads = 0; failAfter = 2;
        bool rejected = false;
        try { (void)hdr::encodeStream(source, options, true, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root); }
        catch (const std::runtime_error&) { rejected = true; }
        const bool emptyAfterFailure = fs::is_empty(root);
        std::string failureDetail = "Decoder failure left partial files";
        if (!(rejected && emptyAfterFailure)) {
            failureDetail += " (rejected=" + std::to_string(rejected) + ", empty=" + std::to_string(emptyAfterFailure) + ", entries=[";
            std::error_code ec;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
                failureDetail += it->path().filename().u8string() + ",";
            if (ec) failureDetail += "iter_err=" + std::to_string(ec.value());
            failureDetail += "])";
        }
        require(rejected && emptyAfterFailure, failureDetail);
        failAfter = -1;
        const auto reader = source.read;
        source.read = [&](bool hdr, uint32_t row, uint32_t count, RGB* result) {
            reader(hdr, row, count, result); cancel = true;
        };
        rejected = false;
        try {
            ProcessingCancellationScope cancellation({[](void* context) { return *static_cast<bool*>(context) ? 1 : 0; }, &cancel});
            (void)hdr::encodeStream(source, options, true, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
        }
        catch (const ProcessingCancelled&) { rejected = true; }
        require(rejected && fs::is_empty(root), "Cancellation did not clean decode work");
        source.read = reader; cancel = false;
        source.finish = [&] { cancel = true; };
        rejected = false;
        try {
            ProcessingCancellationScope cancellation({[](void* context) { return *static_cast<bool*>(context) ? 1 : 0; }, &cancel});
            (void)hdr::encodeStream(source, options, true, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
        }
        catch (const ProcessingCancelled&) { rejected = true; }
        require(rejected && fs::is_empty(root), "Post-decode cancellation continued to encode");
        source.finish = [] {}; cancel = false;
        const auto recovered = [&] {
            ProcessingCancellationScope cancellation({[](void* context) { return *static_cast<bool*>(context) ? 1 : 0; }, &cancel});
            return hdr::encodeStream(source, options, true, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
        }();
        require(!recovered.jpeg.empty() && fs::is_empty(root), "Stream did not recover after failures");
        options.geometry = {}; options.longEdge = 0;
        const float original = pair.hdr.pixels[0].r;
        pair.hdr.pixels[0].r = std::numeric_limits<float>::infinity();
        rejected = false;
        try { (void)hdr::encodeStream(source, options, true, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected && fs::is_empty(root), "Nonfinite source was exported or leaked files");
        pair.hdr.pixels[0].r = original;
        const auto abandoned = root / "RawLab-HDR-abandoned", active = root / "RawLab-HDR-active";
        const auto unrelated = root / "RawLab-HDR-unmarked";
        for (const auto& path : {abandoned, active, unrelated}) {
            fs::create_directory(path); std::ofstream(path / "keep") << "fixture";
        }
        std::ofstream(abandoned / ".rawlab-stream.lock");
#ifdef _WIN32
        const auto activeLock = CreateFileW((active / ".rawlab-stream.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        require(activeLock != INVALID_HANDLE_VALUE, "Cannot lock live scratch fixture");
#else
        const int activeLock = open((active / ".rawlab-stream.lock").c_str(), O_CREAT | O_RDWR, 0600);
        require(activeLock >= 0 && flock(activeLock, LOCK_EX | LOCK_NB) == 0, "Cannot lock live scratch fixture");
#endif
        (void)hdr::encodeStream(source, options, false, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
        require(!fs::exists(abandoned) && fs::exists(active / "keep") && fs::exists(unrelated / "keep"),
            "Recovery retained an abandoned spool or removed active/unmarked files");
#ifdef _WIN32
        CloseHandle(activeLock);
#else
        close(activeLock);
#endif
        (void)hdr::encodeStream(source, options, false, 95, SONY2FUJI_HDR_COLOR_DISPLAY_P3, root);
        require(!fs::exists(active) && fs::exists(unrelated / "keep"), "Released scratch was not recovered safely");
        fs::remove_all(unrelated);
        fs::remove(root);
        std::cout << "PASS " << passed << " byte-identical stream JPEGs; decoder failure, cancellation, cleanup and recovery\n";
    } catch (const std::exception& error) {
        fs::remove_all(root); std::cerr << error.what() << '\n'; return 1;
    }
}
