#include "pipeline/sdr/pipeline.h"
#include "platform/sdr_memory_admission.h"
#include "backends/gpu/common/photo_bands.h"
#include "sony2fuji/raw_processor.h"
#include "test_harness.h"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using namespace sony2fuji;

namespace {

uint64_t gRejectAboveBytes = std::numeric_limits<uint64_t>::max();
uint64_t gCallCount = 0;
uint64_t gLastRequestedBytes = 0;

void scopedTestAdmit(uint64_t additionalBytes) {
    ++gCallCount;
    gLastRequestedBytes = additionalBytes;
    if (additionalBytes > gRejectAboveBytes) {
        throw hdr::Error(RenderStatus::OutOfMemory, 0, 0, "Injected SDR memory limit exceeded");
    }
}

void resetHook(uint64_t rejectAboveBytes) {
    gRejectAboveBytes = rejectAboveBytes;
    gCallCount = 0;
    gLastRequestedBytes = 0;
}

void testMetalSdrBandBytes() {
    constexpr size_t kGiB = 1024u * 1024u * 1024u;
    constexpr size_t kMiB = 1024u * 1024u;
    constexpr size_t kGfxRowBytes = 11648u * sizeof(RGB);

    rawlab::test::require(kMetalDesktopBandBytes == 32u * kMiB,
                          "desktop Metal SDR band budget must be fixed at 32 MiB");
    rawlab::test::require(metalSdrBandBytes(kGiB, kGfxRowBytes, 31u) == 32u * kMiB,
                          "102 MP GFX100S band must cap at 32 MiB instead of 1 GiB resident budget");
    rawlab::test::require(metalSdrBandBytes(16u * kMiB, kGfxRowBytes, 31u) == 16u * kMiB,
                          "band must clamp down to resident budget when resident budget < 32 MiB");
    rawlab::test::require(metalSdrBandBytes(0u, kGfxRowBytes, 31u) == 0u,
                          "zero resident budget returns zero band budget");

    constexpr size_t kWideRowBytes = 1024u * 1024u; // 1 MiB/row
    constexpr uint32_t kWideHalo = 20u;             // (2 * 20 + 4) = 44 MiB > 32 MiB
    rawlab::test::require(metalSdrBandBytes(kGiB, kWideRowBytes, kWideHalo) == 44u * kMiB,
                          "extreme wide row + halo expands band to fit one output row plus halo");
    rawlab::test::require(metalSdrBandBytes(40u * kMiB, kWideRowBytes, kWideHalo) == 40u * kMiB,
                          "expanded band still clamps to resident budget");
}

void testSdrFrameBytesOverflow() {
    rawlab::test::require(sdrFrameBytes(0, 1000, 12) == 0, "zero width yields 0");
    rawlab::test::require(sdrFrameBytes(1000, 0, 12) == 0, "zero height yields 0");
    rawlab::test::require(sdrFrameBytes(1000, 1000, 12) == 12000000ull, "normal frame bytes");
    rawlab::test::require(
        sdrFrameBytes(std::numeric_limits<uint64_t>::max(), 2, 12) == std::numeric_limits<uint64_t>::max(),
        "width * height overflow saturates to UINT64_MAX");
    rawlab::test::require(
        sdrFrameBytes(std::numeric_limits<uint64_t>::max() / 4, 1, 12) == std::numeric_limits<uint64_t>::max(),
        "pixels * bpp overflow saturates to UINT64_MAX");
}

void testRealAdmitMemoryRejectsUnbounded() {
    bool rejected = false;
    try {
        admitSdrMemory(std::numeric_limits<uint64_t>::max());
    } catch (const hdr::Error& err) {
        rejected = (err.status == RenderStatus::OutOfMemory);
    }
    rawlab::test::require(rejected, "default admitSdrMemory delegates to hdr::admitMemory and rejects UINT64_MAX");
}

void testPipelineBufferLoadAndWriteAdmission() {
    constexpr uint32_t kW = 512u;
    constexpr uint32_t kH = 512u;
    std::vector<uint8_t> rgb(static_cast<size_t>(kW) * kH * 3u, 128u);

    Pipeline pipeline;
    pipeline.setGpuConfig(GpuMode::Off);
    RenderParams params;
    params.inputType = RenderInputType::Buffer;
    params.inputPixels = rgb.data();
    params.inputWidth = kW;
    params.inputHeight = kH;
    params.inputPixelFormat = PixelBufferFormat::RGB8;
    params.inputColorSpace = ColorSpace::sRGB;
    params.inputIsLinear = false;
    params.intent = RenderIntent::Final;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGBA8;

    // 1) loadBufferImage needs 512*512*12 = 3 MiB; reject at 1 MiB.
    {
        resetHook(1024u * 1024u);
        SdrMemoryAdmitScope scope(&scopedTestAdmit);
        OwnedPixelBuffer out;
        const RenderStatus st = pipeline.process(params, &out);
        rawlab::test::require(st == RenderStatus::OutOfMemory,
                              "loadBufferImage must return OutOfMemory when admission rejects");
        rawlab::test::require(gCallCount >= 1 && gLastRequestedBytes == uint64_t(kW) * kH * sizeof(RGB),
                              "loadBufferImage must admit width*height*sizeof(RGB) bytes");
    }

    // 2) Allow loadBufferImage (call 1: 3 MiB) but reject writeOutputBuffer (call 2: 512*512*4 = 1 MiB).
    {
        static int callIdx = 0;
        callIdx = 0;
        SdrMemoryAdmitScope scope([](uint64_t bytes) {
            ++callIdx;
            gLastRequestedBytes = bytes;
            if (callIdx >= 2) {
                throw hdr::Error(RenderStatus::OutOfMemory, 0, 0, "Injected writeOutputBuffer rejection");
            }
        });
        OwnedPixelBuffer out;
        const RenderStatus st = pipeline.process(params, &out);
        rawlab::test::require(st == RenderStatus::OutOfMemory,
                              "writeOutputBuffer must return OutOfMemory when admission rejects");
        rawlab::test::require(callIdx == 2 && gLastRequestedBytes == uint64_t(kW) * kH * 4u,
                              "writeOutputBuffer must admit output buffer size");
    }

    // 3) Reject ImageEncoder::saveJPEG (512*512*3 = 768 KiB) at 512 KiB.
    {
        resetHook(512u * 1024u);
        SdrMemoryAdmitScope scope(&scopedTestAdmit);
        ImageData img(static_cast<int>(kW), static_cast<int>(kH));
        const auto tmpJpg = std::filesystem::temp_directory_path() / "rawlab_sdr_admit_test.jpg";
        std::error_code ec;
        std::filesystem::remove(tmpJpg, ec);
        const ErrorCode err = ImageEncoder::saveJPEG(img, tmpJpg.string(), 90);
        rawlab::test::require(err == ErrorCode::OutOfMemory,
                              "ImageEncoder::saveJPEG must return OutOfMemory when admission rejects");
        rawlab::test::require(!std::filesystem::exists(tmpJpg, ec),
                              "ImageEncoder::saveJPEG must not write output file when rejected");
        rawlab::test::require(gCallCount == 1 && gLastRequestedBytes == uint64_t(kW) * kH * 3u,
                              "ImageEncoder::saveJPEG must admit width*height*3 bytes");
    }
}

void testRawProcessorAdmission(const std::string& rawPath) {
    RAWProcessor processor;
    rawlab::test::require(processor.loadFile(rawPath) == ErrorCode::Success,
                          "RAW fixture loads cleanly for admission check");
    RAWProcessOptions options;
    options.useCameraWhiteBalance = true;
    options.outputLinear = true;
    options.outputAdobe = true;

    // Reject before dcraw_process() with a tiny 1 KiB limit.
    {
        resetHook(1024u);
        SdrMemoryAdmitScope scope(&scopedTestAdmit);
        ImageData decoded;
        const ErrorCode err = processor.process(options, decoded);
        rawlab::test::require(err == ErrorCode::OutOfMemory,
                              "RAWProcessor::process must return OutOfMemory when admission rejects");
        rawlab::test::require(gCallCount == 1 && gLastRequestedBytes > 1024u,
                              "RAWProcessor::process must call admitSdrMemory before dcraw_process()");
        rawlab::test::require(decoded.pixels.empty(),
                              "RAWProcessor::process must leave output empty when rejected");
    }

    // Reject at second admission (output.pixels resize, smaller than demosaic peak) when first passes.
    {
        // First admit succeeds (no throw), second admit (output RGB) throws.
        static int callIdx = 0;
        callIdx = 0;
        SdrMemoryAdmitScope scope([](uint64_t bytes) {
            ++callIdx;
            gLastRequestedBytes = bytes;
            if (callIdx >= 2) {
                throw hdr::Error(RenderStatus::OutOfMemory, 0, 0, "Injected output resize rejection");
            }
        });
        ImageData decoded;
        const ErrorCode err = processor.process(options, decoded);
        rawlab::test::require(err == ErrorCode::OutOfMemory,
                              "RAWProcessor::process must return OutOfMemory if output buffer admission rejects");
        rawlab::test::require(callIdx == 2 && decoded.pixels.empty() && decoded.width == 0 && decoded.height == 0,
                              "RAWProcessor::process must admit output RGB allocation before modifying output");
    }

    // Reused RAWProcessor: halfSize=true -> halfSize=false and halfSize=true -> halfSize=true
    // must keep admitting from unmutated full-frame (iwidth, iheight), not LibRaw's mutated sizes.
    {
        std::vector<uint64_t> demosaicRequests;
        static std::vector<uint64_t>* sRequests = nullptr;
        static uint64_t sCall = 0;
        sRequests = &demosaicRequests;
        sCall = 0;
        SdrMemoryAdmitScope scope([](uint64_t bytes) {
            if (sCall++ == 0) sRequests->push_back(bytes);
        });

        RAWProcessOptions halfOpts = options;
        halfOpts.halfSize = true;
        ImageData img;
        sCall = 0;
        rawlab::test::require(processor.process(halfOpts, img) == ErrorCode::Success,
                              "first halfSize RAWProcessor::process succeeds");
        const uint64_t expectedHalf = demosaicRequests.back();

        sCall = 0;
        rawlab::test::require(processor.process(halfOpts, img) == ErrorCode::Success,
                              "second halfSize RAWProcessor::process succeeds");
        rawlab::test::require(demosaicRequests.back() == expectedHalf,
                              "consecutive halfSize calls must not shrink admitted demosaic bytes");

        sCall = 0;
        rawlab::test::require(processor.process(options, img) == ErrorCode::Success,
                              "full-size RAWProcessor::process after halfSize succeeds");
        const uint64_t expectedFull = sdrFrameBytes(
            static_cast<uint64_t>(img.width), static_cast<uint64_t>(img.height), 16ull);
        rawlab::test::require(demosaicRequests.back() >= expectedFull && demosaicRequests.back() > expectedHalf * 2u,
                              "full-size call after halfSize must admit unmutated full-frame demosaic bytes");
    }
}

void testPipelineLoadRawCacheAdmission(const std::string& rawPath) {
    Pipeline pipeline;
    pipeline.setGpuConfig(GpuMode::Off);
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.inputPath = rawPath;
    params.intent = RenderIntent::Final;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;

    // Allow demosaic (1) and decoded output (2), reject rawCache copy (3).
    static int callIdx = 0;
    callIdx = 0;
    SdrMemoryAdmitScope scope([](uint64_t) {
        ++callIdx;
        if (callIdx >= 3) {
            throw hdr::Error(RenderStatus::OutOfMemory, 0, 0, "Injected rawCache copy rejection");
        }
    });
    OwnedPixelBuffer out;
    const RenderStatus st = pipeline.process(params, &out);
    rawlab::test::require(st == RenderStatus::OutOfMemory,
                          "Pipeline::loadRawImage must return OutOfMemory when rawCache copy admission rejects");
    rawlab::test::require(callIdx == 3,
                          "Pipeline::loadRawImage must invoke admission before rawCache.assignCopy");
}

} // namespace

int main() {
    testMetalSdrBandBytes();
    testSdrFrameBytesOverflow();
    testRealAdmitMemoryRejectsUnbounded();
    testPipelineBufferLoadAndWriteAdmission();
    const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    testRawProcessorAdmission(rawPath);
    testPipelineLoadRawCacheAdmission(rawPath);
    return rawlab::test::exitCode();
}
