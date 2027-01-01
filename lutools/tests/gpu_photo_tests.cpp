#include "test_harness.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/lut_parser.h"
#include "backends/gpu/common/photo_gpu.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_texture_v5.h"
#include "base/processing_cancellation.h"
#include "gpu/cancelled_render_cases.h"
#include "hsl_gpu_boundary.h"
#include "tone_gpu_boundary.h"
#include "grading_gpu_boundary.h"
#include "curve_gpu_boundary.h"
#ifdef SONY2FUJI_ENABLE_D3D11
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#define setenv(name, value, overwrite) _putenv_s(name, value)
#define unsetenv(name) _putenv_s(name, "")
#else
#include <unistd.h>
#endif
#include <vector>

namespace {

using rawlab::test::checkPass;

sony2fuji_request baseRequest(
    const std::vector<unsigned char>& pixels,
    uint32_t width,
    uint32_t height
) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_BUFFER;
    request.input_pixels = pixels.data();
    request.input_width = width;
    request.input_height = height;
    request.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    request.input_color_space = SONY2FUJI_COLOR_SRGB;
    request.input_is_linear = 1;
    request.wb_mode = SONY2FUJI_WB_CAMERA;
    request.brightness = 1.0f;
    request.contrast = 1.0f;
    request.saturation = 1.0f;
    request.temperature = 6500.0f;
    request.size_mode = SONY2FUJI_SIZE_EXACT;
    request.target_width = width;
    request.target_height = height;
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGB8;
    return request;
}

sony2fuji::ImageData toLinearImage(
    const std::vector<unsigned char>& pixels,
    uint32_t width,
    uint32_t height
) {
    sony2fuji::ImageData image(static_cast<int>(width), static_cast<int>(height));
    for (size_t i = 0; i < image.pixels.size(); ++i) {
        image.pixels[i] = sony2fuji::RGB(
            pixels[i * 3] / 255.0f,
            pixels[i * 3 + 1] / 255.0f,
            pixels[i * 3 + 2] / 255.0f
        );
    }
    return image;
}

std::vector<unsigned char> encodeRGB8(const sony2fuji::ImageData& image) {
    std::vector<unsigned char> result(image.pixels.size() * 3);
    for (size_t i = 0; i < image.pixels.size(); ++i) {
        const auto& pixel = image.pixels[i];
        result[i * 3] = static_cast<unsigned char>(
            std::clamp(pixel.r, 0.0f, 1.0f) * 255.0f + 0.5f
        );
        result[i * 3 + 1] = static_cast<unsigned char>(
            std::clamp(pixel.g, 0.0f, 1.0f) * 255.0f + 0.5f
        );
        result[i * 3 + 2] = static_cast<unsigned char>(
            std::clamp(pixel.b, 0.0f, 1.0f) * 255.0f + 0.5f
        );
    }
    return result;
}

bool withinTwoDN(
    const std::vector<unsigned char>& gpu,
    const sony2fuji_buffer& cpu,
    size_t* maxDifference
) {
    if (!cpu.data || cpu.size_bytes != gpu.size()) {
        return false;
    }
    const auto* cpuPixels = static_cast<const unsigned char*>(cpu.data);
    size_t maximum = 0;
    for (size_t i = 0; i < gpu.size(); ++i) {
        maximum = std::max(
            maximum,
            static_cast<size_t>(std::abs(static_cast<int>(gpu[i]) - static_cast<int>(cpuPixels[i])))
        );
    }
    if (maxDifference) {
        *maxDifference = maximum;
    }
    return maximum <= 2;
}

std::filesystem::path makePhotoLUT(const std::string& input = "FLog2", const std::string& output = "ETERNA") {
    const auto path = std::filesystem::temp_directory_path() /
        ("rawtools-gpu-photo-" + std::to_string(static_cast<long long>(::getpid())) + "-" + input + "-" + output + ".cube");
    std::ofstream file(path);
    file << "# Gamma: " << input << " to " << output << '\n'
         << "# Gamut: " << (input == "FLog2C" ? "FGamutC" : "FGamut") << " to ITUR BT709\n"
         << "TITLE \"GPU photo parity\"\n"
         << "LUT_3D_SIZE 2\n"
         << "DOMAIN_MIN 0.15 0.20 0.10\n"
         << "DOMAIN_MAX 0.85 0.80 0.90\n";
    for (int b = 0; b < 2; ++b) {
        for (int g = 0; g < 2; ++g) {
            for (int r = 0; r < 2; ++r) {
                file << (0.05f + 0.9f * r) << ' '
                     << (0.10f + 0.75f * g) << ' '
                     << (0.15f + 0.95f * b) << '\n';
            }
        }
    }
    return path;
}

sony2fuji::RenderParams toRenderParams(
    const sony2fuji_request& request,
    const std::shared_ptr<sony2fuji::LUT3D>& lut
) {
    sony2fuji::RenderParams params;
    params.exposureEV = request.exposure_ev;
    params.brightness = request.brightness;
    params.contrast = request.contrast;
    params.saturation = request.saturation;
    params.temperature = request.temperature;
    params.tint = request.tint;
    params.highlights = request.highlights;
    params.shadows = request.shadows;
    params.toneCurve = request.tone_curve;
    params.noiseReduction = request.noise_reduction;
    params.sharpening = request.sharpening;
    params.lutStrength = request.lut_strength;
    params.lut = lut;
    params.intent = request.intent == SONY2FUJI_INTENT_PREVIEW
        ? sony2fuji::RenderIntent::Preview
        : sony2fuji::RenderIntent::Final;
    params.wbMode = static_cast<sony2fuji::RenderWhiteBalanceMode>(request.wb_mode);
    return params;
}

bool compareCase(
    sony2fuji_session* session,
    const std::vector<unsigned char>& pixels,
    uint32_t width,
    uint32_t height,
    sony2fuji_request request,
    const std::shared_ptr<sony2fuji::LUT3D>& lut,
    uint32_t targetWidth,
    uint32_t targetHeight,
    const std::string& name
) {
    request.input_pixels = pixels.data();
    request.input_width = width;
    request.input_height = height;
    request.target_width = targetWidth;
    request.target_height = targetHeight;

    sony2fuji_buffer cpu{};
    const auto cpuStatus = sony2fuji_process(session, &request, &cpu);

    const auto input = toLinearImage(pixels, width, height);
    const auto params = toRenderParams(request, lut);
    sony2fuji::ImageData gpu;
#ifdef SONY2FUJI_ENABLE_D3D11
    static sony2fuji::D3D11PhotoRenderer renderer;
    const bool gpuStatus = renderer.render(input, sony2fuji::ColorSpace::sRGB,
        params, targetWidth, targetHeight, 0, gpu);
#else
    const bool gpuStatus = sony2fuji::renderPhotoMetal(
        input,
        sony2fuji::ColorSpace::sRGB,
        params,
        targetWidth,
        targetHeight,
        gpu
    );
#endif

    bool result = cpuStatus == SONY2FUJI_STATUS_OK && gpuStatus;
    size_t maximum = 0;
    if (!result) {
        std::cerr << "CPU status=" << cpuStatus << " GPU status=" << gpuStatus << '\n';
    }
    if (result) {
        result = withinTwoDN(encodeRGB8(gpu), cpu, &maximum);
    }
    checkPass(result, name + " (max DN " + std::to_string(maximum) + ")");
    sony2fuji_release_buffer(&cpu);
    return result;
}

void compareForcedCase(sony2fuji_session* cpuSession, sony2fuji_session* gpuSession,
                      const sony2fuji_request& request, const std::string& name) {
    sony2fuji_buffer cpu{}, gpu{};
    const auto cpuStatus = sony2fuji_process(cpuSession, &request, &cpu);
    const auto gpuStatus = sony2fuji_process(gpuSession, &request, &gpu);
    if (cpuStatus != SONY2FUJI_STATUS_OK || gpuStatus != SONY2FUJI_STATUS_OK)
        std::cerr << name << " CPU status=" << cpuStatus << " GPU status=" << gpuStatus << '\n';
#ifdef SONY2FUJI_ENABLE_D3D11
    const auto expectedBackend = SONY2FUJI_BACKEND_D3D11;
#else
    const auto expectedBackend = SONY2FUJI_BACKEND_METAL;
#endif
    checkPass(gpuStatus == SONY2FUJI_STATUS_OK && sony2fuji_session_get_last_backend(gpuSession) == expectedBackend,
          name + " Force completes on the actual photo GPU backend");
    size_t maximum = 0;
    bool matched = false;
    if (cpuStatus == SONY2FUJI_STATUS_OK && gpuStatus == SONY2FUJI_STATUS_OK && gpu.data) {
        const auto* bytes = static_cast<const unsigned char*>(gpu.data);
        matched = withinTwoDN(std::vector<unsigned char>(bytes, bytes + gpu.size_bytes), cpu, &maximum);
    }
    checkPass(matched, name + " forced CPU/GPU parity (max DN " + std::to_string(maximum) + ")");
    sony2fuji_release_buffer(&cpu);
    sony2fuji_release_buffer(&gpu);
}

// 同一批断言在 macOS 上测 Metal，在 Windows 上测 D3D11。
#ifdef SONY2FUJI_ENABLE_D3D11
using PlatformPhotoRenderer = sony2fuji::D3D11PhotoRenderer;
constexpr auto kPlatformBackend = sony2fuji::RenderBackend::D3d11;
#else
using PlatformPhotoRenderer = sony2fuji::MetalPhotoRenderer;
constexpr auto kPlatformBackend = sony2fuji::RenderBackend::Metal;
#endif

void testBasicV5ExportGamutParity() {
    // 16 color patches spanning muted to moderately saturated hues in sRGB (plus gray).
    static constexpr float kPatches[16][3] = {
        {0.70f, 0.56f, 0.56f}, {0.70f, 0.64f, 0.56f}, {0.70f, 0.70f, 0.56f}, {0.56f, 0.70f, 0.56f},
        {0.56f, 0.70f, 0.70f}, {0.56f, 0.61f, 0.70f}, {0.56f, 0.56f, 0.70f}, {0.70f, 0.56f, 0.70f},
        {0.70f, 0.35f, 0.35f}, {0.70f, 0.55f, 0.35f}, {0.35f, 0.70f, 0.35f}, {0.35f, 0.47f, 0.70f},
        {0.30f, 0.18f, 0.14f}, {0.18f, 0.30f, 0.28f}, {0.82f, 0.58f, 0.48f}, {0.54f, 0.54f, 0.54f},
    };
    std::vector<uint8_t> dispRgb(16u * 3u);
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 3; ++c) {
            dispRgb[size_t(i) * 3u + size_t(c)] = static_cast<uint8_t>(std::lround(kPatches[i][c] * 255.0f));
        }
    }
    auto renderGamut = [&](sony2fuji::GpuMode mode, const char* csName, float contrastVal, sony2fuji::ImageData& out) {
        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(mode);
        sony2fuji::Pipeline::RenderExecutionOptions ro{};
        ro.inputType = sony2fuji::RenderInputType::DisplayBuffer;
        ro.inputPixels = dispRgb.data();
        ro.inputWidth = 16;
        ro.inputHeight = 1;
        ro.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        ro.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        ro.inputIsLinear = false;
        ro.intent = sony2fuji::RenderIntent::Final;
        ro.sizeMode = sony2fuji::RenderSizeMode::Native;
        ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        ro.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
        const std::string json = std::string(
            R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"contrast":)") +
            std::to_string(contrastVal) + R"(}},"output":{"color_space":")" + csName + R"("}})";
        return pipe.renderToImageDataWithOptions(ro, json.c_str(), out) == sony2fuji::RenderStatus::Ok &&
            (mode != sony2fuji::GpuMode::Force || pipe.lastBackend() == kPlatformBackend);
    };
    const std::pair<const char*, sony2fuji::TargetGamut> kGamuts[3] = {
        {"display_p3", sony2fuji::TargetGamut::DisplayP3},
        {"adobe_rgb", sony2fuji::TargetGamut::AdobeRGB},
        {"prophoto_rgb", sony2fuji::TargetGamut::ProPhotoRGB},
    };
    const std::pair<const char*, sony2fuji::GpuMode> kModes[] = {
        {"CPU", sony2fuji::GpuMode::Off},
#if defined(SONY2FUJI_ENABLE_METAL)
        {"Metal", sony2fuji::GpuMode::Force},
#endif
    };
    for (const auto& [modeName, mode] : kModes) {
        for (float contrastVal : {0.0f, 0.5f, 1.5f, 2.0f}) {
            sony2fuji::ImageData srgbOut;
            checkPass(renderGamut(mode, "srgb", contrastVal, srgbOut),
                std::string("BasicV5 export gamut srgb ") + modeName);
            for (const auto& [csName, tg] : kGamuts) {
                sony2fuji::ImageData tgtOut;
                checkPass(renderGamut(mode, csName, contrastVal, tgtOut),
                    std::string("BasicV5 export gamut ") + csName + " " + modeName);
                double maxDiff = 0.0;
                int checked = 0;
                for (size_t i = 0; i < srgbOut.pixels.size(); ++i) {
                    const sony2fuji::RGB& s = srgbOut.pixels[i];
                    if (s.r <= 0.002f || s.r >= 0.998f || s.g <= 0.002f || s.g >= 0.998f ||
                        s.b <= 0.002f || s.b >= 0.998f) continue;
                    const sony2fuji::RGB& p = tgtOut.pixels[i];
                    const sony2fuji::RGB linTgt(
                        sony2fuji::decodeTargetTrc(p.r, tg),
                        sony2fuji::decodeTargetTrc(p.g, tg),
                        sony2fuji::decodeTargetTrc(p.b, tg));
                    const sony2fuji::RGB linS = sony2fuji::applyGamutMat3(linTgt, sony2fuji::targetToSrgbMatrix(tg));
                    const sony2fuji::RGB back(
                        sony2fuji::encodeSrgbWorkingTrc(linS.r),
                        sony2fuji::encodeSrgbWorkingTrc(linS.g),
                        sony2fuji::encodeSrgbWorkingTrc(linS.b));
                    maxDiff = std::max(maxDiff, double(std::abs(back.r - s.r)));
                    maxDiff = std::max(maxDiff, double(std::abs(back.g - s.g)));
                    maxDiff = std::max(maxDiff, double(std::abs(back.b - s.b)));
                    ++checked;
                }
                checkPass(checked >= 10 && maxDiff <= 1e-3,
                    std::string("BasicV5 export gamut parity ") + modeName + " " + csName +
                    " contrast=" + std::to_string(contrastVal) + " checked=" + std::to_string(checked) +
                    " maxDiff=" + std::to_string(maxDiff));
            }
        }
    }
}

void testBasicV5ShadowsHighlightsParity() {
    // Verify CPU vs Metal parity for BasicV5 shadows/highlights across:
    // (a) ordinary raster (DisplayBuffer, no neutralDisplay), (b) RAW (neutralDisplay),
    // (c) full-image, banded (spot-heal pre-look banded path), and viewport ROI preview.
    constexpr int W = 96, H = 64;
    std::vector<uint8_t> dispRgb(size_t(W) * H * 3u);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float fx = float(x) / float(W - 1);
            const float fy = float(y) / float(H - 1);
            const float v = (x < W / 3) ? (0.04f + 0.30f * fx) : (0.36f + 0.60f * fy);
            const size_t idx = (size_t(y) * W + size_t(x)) * 3u;
            dispRgb[idx + 0] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
            dispRgb[idx + 1] = static_cast<uint8_t>(std::lround(std::clamp(v * 0.95f, 0.0f, 1.0f) * 255.0f));
            dispRgb[idx + 2] = static_cast<uint8_t>(std::lround(std::clamp(v * 0.88f, 0.0f, 1.0f) * 255.0f));
        }
    }
    const auto dngU8 = (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
    const std::string dngPath(dngU8.begin(), dngU8.end());

    auto maxImgDiff = [](const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
        if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) return 999.0;
        double md = 0.0;
        for (size_t i = 0; i < a.pixels.size(); ++i) {
            md = std::max(md, double(std::abs(a.pixels[i].r - b.pixels[i].r)));
            md = std::max(md, double(std::abs(a.pixels[i].g - b.pixels[i].g)));
            md = std::max(md, double(std::abs(a.pixels[i].b - b.pixels[i].b)));
        }
        return md;
    };

    for (int kind = 0; kind < 4; ++kind) {
        const bool isRaw = (kind >= 2);
        const bool banded = (kind % 2 == 1);
        struct VramScope {
            bool active = false;
            explicit VramScope(bool on, const char* bytes) : active(on) {
                if (active) {
#if defined(_WIN32)
                    _putenv_s("SONY2FUJI_SIMULATED_VRAM_BYTES", bytes);
#else
                    setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", bytes, 1);
#endif
                }
            }
            ~VramScope() {
                if (active) {
#if defined(_WIN32)
                    _putenv_s("SONY2FUJI_SIMULATED_VRAM_BYTES", "");
#else
                    unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
#endif
                }
            }
        } vramScope(banded, isRaw ? "524288" : "16384");
        sony2fuji::Pipeline cpuPipe, metalPipe;
        cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        metalPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        sony2fuji::Pipeline::RenderExecutionOptions ro{};
        if (isRaw) {
            ro.inputType = sony2fuji::RenderInputType::Raw;
            ro.inputPath = dngPath;
        } else {
            ro.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            ro.inputPixels = dispRgb.data();
            ro.inputWidth = W;
            ro.inputHeight = H;
            ro.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            ro.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            ro.inputIsLinear = false;
        }
        ro.intent = sony2fuji::RenderIntent::Final;
        ro.sizeMode = sony2fuji::RenderSizeMode::Native;
        ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        ro.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
        const std::string spot = banded
            ? R"(,"spot_heal":{"items":[{"id":"s1","enabled":true,"mode":"heal","shape":"circle","source_mode":"manual","radius":0.03,"feather":40.0,"opacity":80.0,"target":{"x":0.5,"y":0.5},"source":{"x":0.3,"y":0.3}}]})"
            : "";
        const std::string fullJson = std::string(
            R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"highlights":-0.75,"shadows":0.80})") +
            spot + "}}";
        sony2fuji::ImageData cpuOut, metalOut;
        const bool okCpu = cpuPipe.renderToImageDataWithOptions(ro, fullJson.c_str(), cpuOut) == sony2fuji::RenderStatus::Ok;
        const bool okMetal = metalPipe.renderToImageDataWithOptions(ro, fullJson.c_str(), metalOut) == sony2fuji::RenderStatus::Ok &&
            metalPipe.lastBackend() == kPlatformBackend;
        const double diff = maxImgDiff(cpuOut, metalOut);
        checkPass(okCpu && okMetal && diff <= 2e-3,
            std::string("BasicV5 shadows/highlights CPU vs Metal ") + (isRaw ? "RAW" : "Raster") +
            (banded ? " banded" : " full") + " maxDiff=" + std::to_string(diff));
    }

    // Viewport ROI preview path parity (CPU vs Metal).
    {
        sony2fuji::Pipeline cpuPipe, metalPipe;
        cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        metalPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        sony2fuji::Pipeline::RenderExecutionOptions ro{};
        ro.inputType = sony2fuji::RenderInputType::Raw;
        ro.inputPath = dngPath;
        ro.intent = sony2fuji::RenderIntent::Preview;
        ro.sizeMode = sony2fuji::RenderSizeMode::Native;
        ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        ro.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
        ro.viewportRoi.enabled = true;
        ro.viewportRoi.normX0 = 0.2;
        ro.viewportRoi.normY0 = 0.2;
        ro.viewportRoi.normX1 = 0.7;
        ro.viewportRoi.normY1 = 0.7;
        ro.viewportRoi.maxOutputLongEdge = 64;
        const char* json = R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"highlights":-0.65,"shadows":0.75}}})";
        sony2fuji::OwnedPixelBuffer cpuBuf, metalBuf;
        sony2fuji::Pipeline::ViewportRoiResult cpuRoi{}, metalRoi{};
        const bool okCpu = cpuPipe.renderWithOptions(ro, json, &cpuBuf, &cpuRoi) == sony2fuji::RenderStatus::Ok;
        const bool okMetal = metalPipe.renderWithOptions(ro, json, &metalBuf, &metalRoi) == sony2fuji::RenderStatus::Ok &&
            metalPipe.lastBackend() == kPlatformBackend;
        int maxDn = 999;
        if (okCpu && okMetal && cpuBuf.sizeBytes == metalBuf.sizeBytes && cpuBuf.data && metalBuf.data) {
            maxDn = 0;
            const auto* a = static_cast<const uint8_t*>(cpuBuf.data);
            const auto* b = static_cast<const uint8_t*>(metalBuf.data);
            for (size_t i = 0; i < cpuBuf.sizeBytes; ++i) maxDn = std::max(maxDn, std::abs(int(a[i]) - int(b[i])));
        }
        checkPass(okCpu && okMetal && maxDn <= 2,
            "BasicV5 shadows/highlights ROI preview CPU vs Metal maxDn=" + std::to_string(maxDn));
    }

    // Whole-image adaptive consistency: bright top half + dark bottom half; cropping or ROI-previewing
    // ONLY the dark bottom half must match the bottom half of the full-image render (and banded/export).
    {
        constexpr int CW = 160, CH = 128;
        std::vector<uint8_t> splitRgb(size_t(CW) * CH * 3u);
        for (int y = 0; y < CH; ++y) {
            for (int x = 0; x < CW; ++x) {
                const float v = (y < CH / 2) ? (0.82f + 0.14f * float(x) / float(CW - 1))
                                             : (0.14f + 0.12f * float(x) / float(CW - 1));
                const size_t idx = (size_t(y) * CW + size_t(x)) * 3u;
                splitRgb[idx + 0] = static_cast<uint8_t>(std::lround(v * 255.0f));
                splitRgb[idx + 1] = static_cast<uint8_t>(std::lround(v * 0.96f * 255.0f));
                splitRgb[idx + 2] = static_cast<uint8_t>(std::lround(v * 0.90f * 255.0f));
            }
        }
        auto makeRo = [&]() {
            sony2fuji::Pipeline::RenderExecutionOptions ro{};
            ro.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            ro.inputPixels = splitRgb.data();
            ro.inputWidth = CW;
            ro.inputHeight = CH;
            ro.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            ro.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            ro.inputIsLinear = false;
            ro.intent = sony2fuji::RenderIntent::Final;
            ro.sizeMode = sony2fuji::RenderSizeMode::Native;
            ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            ro.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            return ro;
        };
        const char* fullJson = R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"highlights":-0.60,"shadows":0.65}}})";
        const char* cropJson = R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"highlights":-0.60,"shadows":0.65},"geometry":{"crop":{"x":0.0,"y":0.5,"width":1.0,"height":0.5}}}})";

        sony2fuji::Pipeline cpuFullPipe, metalFullPipe, cpuCropPipe, metalCropPipe, roiCpuPipe, roiMetalPipe;
        cpuFullPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        metalFullPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        cpuCropPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        metalCropPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        roiCpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        roiMetalPipe.setGpuConfig(sony2fuji::GpuMode::Force);

        sony2fuji::ImageData cpuFull, metalFull, cpuCrop, metalCrop;
        const auto roFull = makeRo();
        checkPass(cpuFullPipe.renderToImageDataWithOptions(roFull, fullJson, cpuFull) == sony2fuji::RenderStatus::Ok &&
                  metalFullPipe.renderToImageDataWithOptions(roFull, fullJson, metalFull) == sony2fuji::RenderStatus::Ok &&
                  metalFullPipe.lastBackend() == kPlatformBackend,
                  "BasicV5 adaptive split-scene full CPU/Metal render");
        checkPass(cpuCropPipe.renderToImageDataWithOptions(roFull, cropJson, cpuCrop) == sony2fuji::RenderStatus::Ok &&
                  metalCropPipe.renderToImageDataWithOptions(roFull, cropJson, metalCrop) == sony2fuji::RenderStatus::Ok &&
                  metalCropPipe.lastBackend() == kPlatformBackend,
                  "BasicV5 adaptive split-scene cropped CPU/Metal render");

        auto bottomHalfMaxDiff = [&](const sony2fuji::ImageData& fullImg, const sony2fuji::ImageData& cropImg) {
            if (cropImg.width != CW || cropImg.height != CH / 2) return 999.0;
            double md = 0.0;
            for (int y = 0; y < CH / 2; ++y) {
                for (int x = 0; x < CW; ++x) {
                    const auto& a = fullImg.at(x, y + CH / 2);
                    const auto& b = cropImg.at(x, y);
                    md = std::max(md, double(std::abs(a.r - b.r)));
                    md = std::max(md, double(std::abs(a.g - b.g)));
                    md = std::max(md, double(std::abs(a.b - b.b)));
                }
            }
            return md;
        };
        const double dCpuCrop = bottomHalfMaxDiff(cpuFull, cpuCrop);
        const double dMetalCrop = bottomHalfMaxDiff(metalFull, metalCrop);
        const double dFullParity = maxImgDiff(cpuFull, metalFull);
        checkPass(dFullParity <= 2e-3 && dCpuCrop <= 2e-3 && dMetalCrop <= 2e-3,
            "BasicV5 adaptive crop uses whole-image stats (full=" + std::to_string(dFullParity) +
            " cpuCrop=" + std::to_string(dCpuCrop) + " metalCrop=" + std::to_string(dMetalCrop) + ")");

        // Export RGB8 buffer vs ROI preview of the dark bottom half (CPU and Metal).
        sony2fuji::OwnedPixelBuffer expBuf, roiCpuBuf, roiMetalBuf;
        sony2fuji::Pipeline::ViewportRoiResult roiCpuRes{}, roiMetalRes{};
        auto roRoi = makeRo();
        roRoi.intent = sony2fuji::RenderIntent::Preview;
        roRoi.viewportRoi.enabled = true;
        roRoi.viewportRoi.normX0 = 0.0;
        roRoi.viewportRoi.normY0 = 0.5;
        roRoi.viewportRoi.normX1 = 1.0;
        roRoi.viewportRoi.normY1 = 1.0;
        roRoi.viewportRoi.maxOutputLongEdge = 256;
        const bool okExp = cpuFullPipe.renderWithOptions(roFull, fullJson, &expBuf, nullptr) == sony2fuji::RenderStatus::Ok;
        const bool okRoiC = roiCpuPipe.renderWithOptions(roRoi, fullJson, &roiCpuBuf, &roiCpuRes) == sony2fuji::RenderStatus::Ok;
        const bool okRoiM = roiMetalPipe.renderWithOptions(roRoi, fullJson, &roiMetalBuf, &roiMetalRes) == sony2fuji::RenderStatus::Ok &&
            roiMetalPipe.lastBackend() == kPlatformBackend;
        int maxRoiVsExpDn = 999, maxRoiMetalDn = 999;
        if (okExp && okRoiC && okRoiM && roiCpuBuf.width == CW && roiCpuBuf.height == CH / 2 &&
            roiMetalBuf.sizeBytes == roiCpuBuf.sizeBytes) {
            maxRoiVsExpDn = 0;
            maxRoiMetalDn = 0;
            const auto* expP = static_cast<const uint8_t*>(expBuf.data);
            const auto* rcP = static_cast<const uint8_t*>(roiCpuBuf.data);
            const auto* rmP = static_cast<const uint8_t*>(roiMetalBuf.data);
            for (int y = 0; y < CH / 2; ++y) {
                for (int x = 0; x < CW; ++x) {
                    const size_t iFull = (size_t(y + CH / 2) * CW + size_t(x)) * 3u;
                    const size_t iRoi = (size_t(y) * CW + size_t(x)) * 3u;
                    for (int c = 0; c < 3; ++c) {
                        maxRoiVsExpDn = std::max(maxRoiVsExpDn, std::abs(int(expP[iFull + c]) - int(rcP[iRoi + c])));
                        maxRoiMetalDn = std::max(maxRoiMetalDn, std::abs(int(rcP[iRoi + c]) - int(rmP[iRoi + c])));
                    }
                }
            }
        }
        checkPass(okExp && okRoiC && okRoiM && maxRoiVsExpDn <= 2 && maxRoiMetalDn <= 2,
            "BasicV5 adaptive ROI dark-half matches full export (roiVsExpDn=" +
            std::to_string(maxRoiVsExpDn) + " roiMetalDn=" + std::to_string(maxRoiMetalDn) + ")");
    }

    // Large-image (>= 1536) F1 regression guard: split, soft horizon, fine vertical stripes across
    // CPU full, Metal resident full, Metal banded, and viewport ROI preview (pixel diff <= 1 DN).
    {
        constexpr int LW = 1536, LH = 1024;
        auto makeScene = [&](int kind) {
            std::vector<uint8_t> rgb(size_t(LW) * LH * 3u);
            for (int y = 0; y < LH; ++y) {
                const float t = std::clamp((float(y) - (float(LH) * 0.5f - 4.0f)) / 8.0f, 0.0f, 1.0f);
                const float s = t * t * (3.0f - 2.0f * t);
                const float hLin = 0.72f * (1.0f - s) + 0.012f * s;
                for (int x = 0; x < LW; ++x) {
                    float r = 0.f, g = 0.f, b = 0.f;
                    if (kind == 0) {
                        const float v = (y < LH / 2) ? (0.82f + 0.14f * float(x) / float(LW - 1))
                                                     : (0.14f + 0.12f * float(x) / float(LW - 1));
                        r = v; g = v * 0.96f; b = v * 0.90f;
                    } else if (kind == 1) {
                        r = g = b = sony2fuji::GammaConverter::applySRGBGamma(hLin);
                    } else {
                        const float lin = ((x % 6) == 2 || (x % 6) == 3) ? 0.70f : 0.010f;
                        r = g = b = sony2fuji::GammaConverter::applySRGBGamma(lin);
                    }
                    const size_t i = (size_t(y) * LW + size_t(x)) * 3u;
                    rgb[i + 0] = static_cast<uint8_t>(std::lround(std::clamp(r, 0.f, 1.f) * 255.f));
                    rgb[i + 1] = static_cast<uint8_t>(std::lround(std::clamp(g, 0.f, 1.f) * 255.f));
                    rgb[i + 2] = static_cast<uint8_t>(std::lround(std::clamp(b, 0.f, 1.f) * 255.f));
                }
            }
            return rgb;
        };
        const char* names[3] = {"split", "soft_horizon", "fine_stripes"};
        const char* json = R"({"schema_version":24,"processing":{"family":"rawlab","version":5,"quality":"standard"},"edits":{"tone":{"highlights":-0.60,"shadows":0.65}}})";
        for (int kind = 0; kind < 3; ++kind) {
            const auto rgb = makeScene(kind);
            sony2fuji::Pipeline::RenderExecutionOptions ro{};
            ro.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            ro.inputPixels = rgb.data();
            ro.inputWidth = LW; ro.inputHeight = LH;
            ro.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            ro.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            ro.inputIsLinear = false;
            ro.intent = sony2fuji::RenderIntent::Final;
            ro.sizeMode = sony2fuji::RenderSizeMode::Native;
            ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            ro.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

            sony2fuji::Pipeline cpuPipe, metalPipe, bandPipe, roiPipe;
            cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
            metalPipe.setGpuConfig(sony2fuji::GpuMode::Force);
            bandPipe.setGpuConfig(sony2fuji::GpuMode::Force);
            roiPipe.setGpuConfig(sony2fuji::GpuMode::Force);
            sony2fuji::OwnedPixelBuffer cpuBuf, metalBuf, bandBuf, roiBuf;
            const bool okC = cpuPipe.renderWithOptions(ro, json, &cpuBuf, nullptr) == sony2fuji::RenderStatus::Ok;
            const bool okM = metalPipe.renderWithOptions(ro, json, &metalBuf, nullptr) == sony2fuji::RenderStatus::Ok &&
                metalPipe.lastBackend() == kPlatformBackend;
            setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16777216", 1);
            const bool okB = bandPipe.renderWithOptions(ro, json, &bandBuf, nullptr) == sony2fuji::RenderStatus::Ok &&
                bandPipe.lastBackend() == kPlatformBackend;
            unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");

            auto roRoi = ro;
            roRoi.intent = sony2fuji::RenderIntent::Preview;
            roRoi.viewportRoi.enabled = true;
            roRoi.viewportRoi.normX0 = 0.0; roRoi.viewportRoi.normY0 = 0.5;
            roRoi.viewportRoi.normX1 = 0.25; roRoi.viewportRoi.normY1 = 0.75;
            roRoi.viewportRoi.maxOutputLongEdge = 384;
            sony2fuji::Pipeline::ViewportRoiResult roiRes{};
            const bool okR = roiPipe.renderWithOptions(roRoi, json, &roiBuf, &roiRes) == sony2fuji::RenderStatus::Ok &&
                roiPipe.lastBackend() == kPlatformBackend;

            int dnM = 999, dnB = 999, dnR = 999;
            if (okC && okM && okB && cpuBuf.sizeBytes == metalBuf.sizeBytes && cpuBuf.sizeBytes == bandBuf.sizeBytes) {
                dnM = 0; dnB = 0;
                const auto* cP = static_cast<const uint8_t*>(cpuBuf.data);
                const auto* mP = static_cast<const uint8_t*>(metalBuf.data);
                const auto* bP = static_cast<const uint8_t*>(bandBuf.data);
                for (size_t i = 0; i < cpuBuf.sizeBytes; ++i) {
                    dnM = std::max(dnM, std::abs(int(cP[i]) - int(mP[i])));
                    dnB = std::max(dnB, std::abs(int(cP[i]) - int(bP[i])));
                }
            }
            if (okC && okR && roiBuf.width == LW / 4 && roiBuf.height == LH / 4) {
                dnR = 0;
                const auto* cP = static_cast<const uint8_t*>(cpuBuf.data);
                const auto* rP = static_cast<const uint8_t*>(roiBuf.data);
                for (int y = 0; y < LH / 4; ++y)
                    for (int x = 0; x < LW / 4; ++x) {
                        const size_t iF = (size_t(y + LH / 2) * LW + size_t(x)) * 3u;
                        const size_t iR = (size_t(y) * (LW / 4) + size_t(x)) * 3u;
                        for (int c = 0; c < 3; ++c)
                            dnR = std::max(dnR, std::abs(int(cP[iF + c]) - int(rP[iR + c])));
                    }
            }
            checkPass(okC && okM && okB && okR && dnM <= 1 && dnB <= 1 && dnR <= 1,
                std::string("BasicV5 large-image 1536x1024 ") + names[kind] +
                " metalDn=" + std::to_string(dnM) + " bandDn=" + std::to_string(dnB) +
                " roiDn=" + std::to_string(dnR));
        }

        // Ordinary image +1 EV -> highlights=-100 highlight recovery + exposure-change cache invalidation.
        sony2fuji::ImageData skyExp(64, 64);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const float v = (y >= 32) ? 0.02f : ((x < 32) ? 0.60f : 0.98f);
                skyExp.at(x, y) = {v, v * 0.92f, v * 0.85f};
            }
        PlatformPhotoRenderer metalSession;
        sony2fuji::RenderParams rp{};
        rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        rp.basicV3 = true;
        rp.basicTone = {-1.0f, 0.0f};
        rp.displayInput = true;
        rp.computeBasicToneFieldOnGpu = true;
        rp.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        rp.basicToneGpuScalarExposure = 1.0f;
        rp.exposureEV = 0.0f;
        rp.intent = sony2fuji::RenderIntent::Final;
        sony2fuji::ImageData warmOut, ev1Cached, ev1Fresh;
        checkPass(metalSession.renderWithOutcome(skyExp, sony2fuji::ColorSpace::sRGB, rp, 64, 64, 901u, warmOut).succeeded(),
            "BasicV5 ordinary Metal session warm-up at 0 EV");
        rp.exposureEV = 1.0f;
        rp.basicToneGpuScalarExposure = 2.0f;
        checkPass(metalSession.renderWithOutcome(skyExp, sony2fuji::ColorSpace::sRGB, rp, 64, 64, 901u, ev1Cached).succeeded(),
            "BasicV5 ordinary Metal session +1 EV after 0 EV");
        PlatformPhotoRenderer freshMetal;
        checkPass(freshMetal.renderWithOutcome(skyExp, sony2fuji::ColorSpace::sRGB, rp, 64, 64, 902u, ev1Fresh).succeeded(),
            "BasicV5 ordinary fresh Metal +1 EV");
        sony2fuji::ImageData cpuRef = skyExp;
        for (auto& px : cpuRef.pixels) px = {px.r * 2.0f, px.g * 2.0f, px.b * 2.0f};
        sony2fuji::applyBasicToneV3(cpuRef, {-1.0f, 0.0f}, 0, 0, sony2fuji::ProcessingVersion::BasicV5, false);
        for (auto& px : cpuRef.pixels) {
            px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                  sony2fuji::GammaConverter::applySRGBGamma(px.g),
                  sony2fuji::GammaConverter::applySRGBGamma(px.b)};
        }
        const double dCache = maxImgDiff(ev1Cached, ev1Fresh);
        const double dCpu = maxImgDiff(ev1Cached, cpuRef);
        const float lRec = ev1Cached.at(12, 12).r, rRec = ev1Cached.at(52, 12).r;
        checkPass(dCache <= 1e-4 && dCpu <= 1e-3 && lRec < 0.99f && rRec < 0.998f && rRec > lRec + 0.004f,
            "BasicV5 ordinary +1 EV highlights=-100 recovery & cache invalidation (cacheDiff=" +
            std::to_string(dCache) + " cpuDiff=" + std::to_string(dCpu) +
            " lRec=" + std::to_string(lRec) + " rRec=" + std::to_string(rRec) + ")");
    }

    // 02e highlight hue correction CPU vs Metal parity on saturated bright colors (RAW + Ordinary,
    // full + banded + ROI, <= 1 DN).
    {
        static const sony2fuji::RGB kPatches[8] = {
            {0.16f, 0.52f, 1.40f}, {2.80f, 0.90f, 0.12f}, {1.40f, 0.22f, 0.12f}, {0.25f, 2.40f, 0.40f},
            {0.15f, 1.80f, 2.50f}, {5.50f, 1.80f, 0.35f}, {1.20f, 0.72f, 0.48f}, {1.50f, 1.50f, 1.50f},
        };
        constexpr int CW = 64, CH = 32;
        sony2fuji::ImageData rawChart(CW, CH), dispChart(CW, CH);
        for (int y = 0; y < CH; ++y) {
            for (int x = 0; x < CW; ++x) {
                const auto& c = kPatches[x / 8];
                rawChart.at(x, y) = c;
                dispChart.at(x, y) = {std::min(c.r * 0.35f, 0.96f), std::min(c.g * 0.35f, 0.96f), std::min(c.b * 0.35f, 0.96f)};
            }
        }
        PlatformPhotoRenderer metalHue;
        for (bool displayIn : {false, true}) {
            const auto& src = displayIn ? dispChart : rawChart;
            sony2fuji::RenderParams rp{};
            rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            rp.basicV3 = true;
            rp.basicTone = {-1.0f, 0.5f};
            rp.displayInput = displayIn;
            rp.computeBasicToneFieldOnGpu = true;
            rp.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
            rp.basicToneGpuScalarExposure = 1.0f;
            rp.intent = sony2fuji::RenderIntent::Final;
            sony2fuji::ImageData metalOut;
            const bool okM = metalHue.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, CW, CH, displayIn ? 951u : 952u, metalOut).succeeded();
            sony2fuji::ImageData cpuRef = src;
            sony2fuji::applyBasicToneV3(cpuRef, {-1.0f, 0.5f}, 0, 0, sony2fuji::ProcessingVersion::BasicV5, !displayIn);
            for (auto& px : cpuRef.pixels) {
                if (displayIn) {
                    px = {sony2fuji::GammaConverter::applySRGBGamma(px.r),
                          sony2fuji::GammaConverter::applySRGBGamma(px.g),
                          sony2fuji::GammaConverter::applySRGBGamma(px.b)};
                } else {
                    const auto c = sony2fuji::compressSceneGamut(px, sony2fuji::TargetGamut::sRGB);
                    px = {sony2fuji::neutralDisplay(c.r), sony2fuji::neutralDisplay(c.g), sony2fuji::neutralDisplay(c.b)};
                }
            }
            const double diff = maxImgDiff(metalOut, cpuRef);
            checkPass(okM && diff <= 2e-3,
                std::string("BasicV5 02e highlight hue CPU vs Metal ") + (displayIn ? "Ordinary" : "RAW") +
                " maxDiff=" + std::to_string(diff));
        }
    }
}

}

int main() {
    const auto* enableGpu = std::getenv("SONY2FUJI_TEST_GPU");
    if (!enableGpu || !*enableGpu) {
        std::cout << "SKIP gpu_photo_tests (set SONY2FUJI_TEST_GPU=1)\n";
        return 77;
    }

    rawlabtest::checkCancelledRendersKeepAnalysis<PlatformPhotoRenderer>(1,
        [](bool ok, const std::string& name) { checkPass(ok, name); });
    checkPass(rawlabtest::hslGpuBoundary([](const sony2fuji::ImageData& input, sony2fuji::RenderParams params,
        const sony2fuji::HslOptions& hsl, sony2fuji::ImageData& output) {
        params.hsl = hsl;
#ifdef SONY2FUJI_ENABLE_D3D11
        sony2fuji::D3D11PhotoRenderer renderer;
        return renderer.render(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, 0, output);
#else
        return sony2fuji::renderPhotoMetal(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, output);
#endif
    }), "HSL out-of-range boundary and active adjustment");

    checkPass(rawlabtest::toneGpuBoundary([](const sony2fuji::ImageData& input, sony2fuji::RenderParams params,
        const sony2fuji::ToneControlsOptions& controls, sony2fuji::ImageData& output) {
        params.toneControls = controls;
#ifdef SONY2FUJI_ENABLE_D3D11
        sony2fuji::D3D11PhotoRenderer renderer;
        return renderer.render(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, 0, output);
#else
        return sony2fuji::renderPhotoMetal(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, output);
#endif
    }), "Tone controls preserve CPU float reference including gamut/zero boundaries");
    checkPass(rawlabtest::gradingGpuBoundary([](const sony2fuji::ImageData& input, sony2fuji::RenderParams params,
        const sony2fuji::ColorGradingOptions& grading, sony2fuji::ImageData& output) {
        params.colorGrading = grading;
#ifdef SONY2FUJI_ENABLE_D3D11
        sony2fuji::D3D11PhotoRenderer renderer;
        return renderer.render(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, 0, output);
#else
        return sony2fuji::renderPhotoMetal(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, output);
#endif
    }),"Color grading matches CPU float reference across regions and gamut boundaries");

    checkPass(rawlabtest::curveGpuBoundary([](const sony2fuji::ImageData& input, sony2fuji::RenderParams params,
        const sony2fuji::ToneCurve& curve, sony2fuji::ImageData& output) {
        params.customCurve = curve;
#ifdef SONY2FUJI_ENABLE_D3D11
        sony2fuji::D3D11PhotoRenderer renderer;
        return renderer.render(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, 0, output);
#else
        return sony2fuji::renderPhotoMetal(input, sony2fuji::ColorSpace::sRGB, params,
            input.width, input.height, output);
#endif
    }),"PCHIP curve matches CPU float reference including 33 points and plateaus");

    const auto lutPath = makePhotoLUT();
    const auto lutUtf8 = lutPath.u8string();
    auto lut = std::shared_ptr<sony2fuji::LUT3D>(
        sony2fuji::LUTParser::loadLUT(lutPath.string())
    );
    checkPass(lut && lut->isValid() && lut->isPhotoLUT(), "custom photo LUT loads");

    sony2fuji_session* session = nullptr;
    sony2fuji_gpu_config cpuConfig{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cpuConfig), SONY2FUJI_GPU_OFF};
    checkPass(
        sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session &&
        sony2fuji_session_set_gpu_config(session, &cpuConfig) == SONY2FUJI_STATUS_OK,
        "CPU comparison session creates"
    );

    const std::vector<unsigned char> pixels = {
        0, 7, 31, 32, 64, 96, 128, 160, 192, 224, 245, 255,
        14, 52, 103, 156, 201, 240, 11, 88, 177, 219, 231, 17
    };
    const auto baseline = baseRequest(pixels, 4, 2);

    {
        auto cancelRequest = baseline;
        cancelRequest.noise_reduction = 0.4f;
        const auto input = toLinearImage(pixels, 4, 2);

        auto renderOnce = [](const sony2fuji::ImageData& image, const sony2fuji_request& request,
                             sony2fuji::ImageData& output) {
            const auto params = toRenderParams(request, nullptr);
#ifdef SONY2FUJI_ENABLE_D3D11
            static sony2fuji::D3D11PhotoRenderer renderer;
            return renderer.render(image, sony2fuji::ColorSpace::sRGB, params,
                request.target_width, request.target_height, 0, output);
#else
            return sony2fuji::renderPhotoMetal(image, sony2fuji::ColorSpace::sRGB, params,
                request.target_width, request.target_height, output);
#endif
        };
        auto countDown = [](std::atomic<int>& remaining) {
            return sony2fuji::ProcessingCancellation{+[](void* context) -> int32_t {
                return static_cast<std::atomic<int>*>(context)->fetch_sub(1) <= 1;
            }, &remaining};
        };

        sony2fuji::ImageData earlyOut;
        bool earlyCancelled = false;
        {
            std::atomic<int> remaining{1};
            sony2fuji::ProcessingCancellationScope cancellation(countDown(remaining));
            try { renderOnce(input, cancelRequest, earlyOut); }
            catch (const sony2fuji::ProcessingCancelled&) { earlyCancelled = true; }
        }
        checkPass(earlyCancelled && earlyOut.pixels.empty(),
              "cancelled photo render escapes the GPU backend instead of reporting a GPU failure");

        const std::vector<unsigned char> tallPixels(size_t(4096) * 480 * 3, 96);
        auto tallRequest = baseRequest(tallPixels, 4096, 480);
        tallRequest.noise_reduction = 0.4f;
        const auto tallInput = toLinearImage(tallPixels, 4096, 480);
        sony2fuji::ImageData midOut;
        bool midCancelled = false;
        {
            std::atomic<int> remaining{2};
            sony2fuji::ProcessingCancellationScope cancellation(countDown(remaining));
            try { renderOnce(tallInput, tallRequest, midOut); }
            catch (const sony2fuji::ProcessingCancelled&) { midCancelled = true; }
        }
        checkPass(midCancelled && midOut.pixels.empty(),
              "photo render cancelled between stages escapes as ProcessingCancelled with no published output");
        sony2fuji::ImageData reused;
        checkPass(renderOnce(tallInput, tallRequest, reused) && !reused.pixels.empty(),
              "photo renderer stays healthy after a cancelled render");
    }

    const float strengths[] = {0.0f, 0.5f, 1.0f, 2.0f};
    for (float strength : strengths) {
        auto request = baseline;
        request.lut_path = lutUtf8.c_str();
        request.lut_strength = strength;
        request.exposure_ev = 0.35f;
        request.brightness = 1.1f;
        request.contrast = 1.2f;
        request.saturation = 0.8f;
        request.highlights = 0.3f;
        request.shadows = -0.2f;
        request.tone_curve = 0.2f;
        request.noise_reduction = 0.4f;
        request.sharpening = 0.6f;
        compareCase(
            session,
            pixels,
            4,
            2,
            request,
            lut,
            4,
            2,
            "all controls, LUT strength " + std::to_string(strength)
        );
    }

    auto neutralRequest = baseline;
    neutralRequest.exposure_ev = -0.25f;
    neutralRequest.brightness = 0.9f;
    neutralRequest.lut_strength = 1.0f;
    compareCase(
        session,
        pixels,
        4,
        2,
        neutralRequest,
        nullptr,
        4,
        2,
        "nullptr LUT keeps the neutral display path"
    );

    const std::vector<unsigned char> oneByN = {
        3, 32, 91, 60, 4, 120, 212, 151, 17, 208, 247, 99
    };
    auto borderRequest = baseRequest(oneByN, 1, 4);
    borderRequest.sharpening = 1.0f;
    borderRequest.noise_reduction = 0.6f;
    borderRequest.lut_path = lutUtf8.c_str();
    borderRequest.lut_strength = 1.0f;
    compareCase(session, oneByN, 1, 4, borderRequest, lut, 1, 4, "3x3 borders on 1xN input");

    auto previewRequest = baseRequest(pixels, 4, 2);
    previewRequest.intent = SONY2FUJI_INTENT_PREVIEW;
    previewRequest.preview_long_edge = 2;
    previewRequest.target_width = 2;
    previewRequest.target_height = 1;
    previewRequest.lut_path = lutUtf8.c_str();
    previewRequest.lut_strength = 0.5f;
    compareCase(session, pixels, 4, 2, previewRequest, lut, 2, 1, "preview resize precedes effects");

    auto finalRequest = previewRequest;
    finalRequest.intent = SONY2FUJI_INTENT_FINAL;
    finalRequest.preview_long_edge = 0;
    finalRequest.noise_reduction = 0.3f;
    compareCase(session, pixels, 4, 2, finalRequest, lut, 2, 1, "final resize follows effects");

    sony2fuji_session* forced = nullptr;
    checkPass(sony2fuji_session_create(&forced) == SONY2FUJI_STATUS_OK, "Force comparison session creates");
    sony2fuji_gpu_config config{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(config), SONY2FUJI_GPU_FORCE};
    sony2fuji_session_set_gpu_config(forced, &config);
    {
        std::vector<unsigned char> detail(16 * 16 * 3);
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x) for (int c = 0; c < 3; ++c)
            detail[(y * 16 + x) * 3 + c] = static_cast<unsigned char>((x * 37 + y * 19 + c * 23) % 220 + 10);
        auto denoiseRequest = baseRequest(detail, 16, 16);
        denoiseRequest.target_width = denoiseRequest.target_height = 8;
        denoiseRequest.noise_reduction = 1.0f;
        denoiseRequest.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_buffer exported{}, preview{};
        const auto exportStatus = sony2fuji_process(session, &denoiseRequest, &exported);
        denoiseRequest.intent = SONY2FUJI_INTENT_PREVIEW;
        denoiseRequest.preview_long_edge = 8;
        const auto previewStatus = sony2fuji_process(forced, &denoiseRequest, &preview);
        size_t maximum = 0;
        bool matched = exportStatus == SONY2FUJI_STATUS_OK && previewStatus == SONY2FUJI_STATUS_OK && preview.data;
        if (matched) {
            const auto* bytes = static_cast<const unsigned char*>(preview.data);
            matched = withinTwoDN(std::vector<unsigned char>(bytes, bytes + preview.size_bytes), exported, &maximum);
        }
        checkPass(matched, "legacy noise reduction keeps GPU preview at source resolution (max DN " +
            std::to_string(maximum) + ")");
        sony2fuji_release_buffer(&exported);
        sony2fuji_release_buffer(&preview);
    }
    std::vector<unsigned char> ramp(17 * 13 * 3);
    for (size_t i=0; i<ramp.size(); ++i) ramp[i] = static_cast<unsigned char>((i*73+i/7)%256);
    for (const auto& inputName : {"FLog", "FLog2", "FLog2C"}) {
        for (const auto& outputName : {"ETERNA", "FLog", "FLog2", "FLog2C"}) {
            const auto path = makePhotoLUT(inputName, outputName);
            const auto utf8 = path.u8string();
            const auto film = sony2fuji::LUTParser::loadLUTCached(utf8);
            auto request = baseRequest(ramp, 17, 13);
            request.lut_path = utf8.c_str();
            for (float strength : strengths) {
                request.lut_strength = strength;
                request.exposure_ev = strength == 0.5f ? -6.0f : 2.0f;
                request.contrast = 1.1f; request.saturation = .9f;
                request.shadows = -.2f; request.highlights = .3f; request.tone_curve = .1f;
                const auto name = std::string(inputName) + " to " + outputName + " strength " + std::to_string(strength);
                compareCase(session, ramp, 17, 13, request, film, 17, 13, name + " shader");
                compareForcedCase(session, forced, request, name);
            }
            std::filesystem::remove(path);
        }
    }
#ifdef SONY2FUJI_ENABLE_METAL
    const auto effectsPath = makePhotoLUT("FLog2", "Effects");
    const auto effectsUtf8 = effectsPath.u8string();
    std::vector<unsigned char> texture(513 * 257 * 3);
    for (size_t i = 0; i < texture.size(); ++i) texture[i] = static_cast<unsigned char>((i * 37 + i / 131) % 256);
    const std::array<sony2fuji_photo_effects_config, 4> effects{{
        {1, sizeof(sony2fuji_photo_effects_config), -100, 0, -100, 0, 100, 0, 25, 50},
        {1, sizeof(sony2fuji_photo_effects_config), 100, 100, 100, 100, 0, 0, 25, 50},
        {1, sizeof(sony2fuji_photo_effects_config), 0, 50, 0, 50, 0, 100, 0, 0},
        {1, sizeof(sony2fuji_photo_effects_config), -65, 35, -37, 60, 80, 100, 100, 100}
    }};
    for (size_t index = 0; index < effects.size(); ++index) {
        checkPass(sony2fuji_session_set_photo_effects(session, &effects[index]) == SONY2FUJI_STATUS_OK &&
              sony2fuji_session_set_photo_effects(forced, &effects[index]) == SONY2FUJI_STATUS_OK, "effects configure both backends");
        for (bool withLUT : {false, true}) for (bool preview : {false, true}) {
            auto request = baseRequest(texture, 513, 257);
            request.lut_path = withLUT ? effectsUtf8.c_str() : nullptr;
            request.lut_strength = withLUT ? 1.2f : 0;
            request.intent = preview ? SONY2FUJI_INTENT_PREVIEW : SONY2FUJI_INTENT_FINAL;
            request.target_width = preview ? 129 : 513;
            request.target_height = preview ? 65 : 257;
            request.contrast = 1.15f; request.saturation = 0.85f;
            request.shadows = 0.2f; request.highlights = -0.25f;
            request.sharpening = withLUT ? 0.7f : 0;
            compareForcedCase(session, forced, request, "photo effects " + std::to_string(index) +
                (withLUT ? " with LUT" : " neutral") + (preview ? " resized preview" : " native final"));
        }
    }
    std::filesystem::remove(effectsPath);
#endif
    sony2fuji_photo_effects_config noEffects{1, sizeof(noEffects), 0, 50, 0, 50, 0, 0, 25, 50};
    for (auto* target : {session, forced}) sony2fuji_session_set_photo_effects(target, &noEffects);
    sony2fuji_hsl_config hsl{SONY2FUJI_HSL_CONFIG_VERSION, sizeof(hsl), {}, {}, {}};
    const auto hslLutPath = makePhotoLUT("FLog2", "HSL");
    const auto hslLutUtf8 = hslLutPath.u8string();
    auto hslRequest = baseRequest(ramp, 17, 13);
    for (size_t axis = 0; axis < 3; ++axis) for (size_t channel = 0; channel < 8; ++channel) {
        hsl = {SONY2FUJI_HSL_CONFIG_VERSION, sizeof(hsl), {}, {}, {}};
        auto* values = axis == 0 ? hsl.hue : axis == 1 ? hsl.saturation : hsl.lightness;
        values[channel] = axis == 0 ? 100 : axis == 1 ? -100 : 25;
        for (auto* target : {session, forced}) sony2fuji_session_set_hsl(target, &hsl);
        compareForcedCase(session, forced, hslRequest, "HSL-only axis " + std::to_string(axis) + " channel " + std::to_string(channel));
    }
    for (size_t channel = 0; channel < 8; ++channel) {
        hsl.hue[channel] = channel % 2 == 0 ? -100 : 100;
        hsl.saturation[channel] = channel % 2 == 0 ? 100 : -100;
        hsl.lightness[channel] = channel % 2 == 0 ? -100 : 100;
    }
    for (auto* target : {session, forced}) sony2fuji_session_set_hsl(target, &hsl);
    const std::vector<unsigned char> wrapPixels{230,20,21, 230,21,20, 220,20,20,
        20,220,220, 20,20,220, 180,20,220, 0,0,0, 128,128,128, 255,255,255};
    compareForcedCase(session, forced, baseRequest(wrapPixels, 9, 1), "HSL red wrap and achromatic pixels");
    const std::vector<unsigned char> nearGrayPixels{230,229,229, 229,230,229,
        229,229,230, 225,224,225};
    auto nearGray = baseRequest(nearGrayPixels, 4, 1);
    nearGray.exposure_ev = 4;
    compareForcedCase(session, forced, nearGray, "HSL near-gray lightness remains stable");
    for (bool film : {false, true}) for (bool preview : {false, true}) {
        hslRequest.lut_path = film ? hslLutUtf8.c_str() : nullptr;
        hslRequest.lut_strength = film ? 1.2f : 0;
        hslRequest.contrast = 1.2f; hslRequest.saturation = .8f;
        hslRequest.intent = preview ? SONY2FUJI_INTENT_PREVIEW : SONY2FUJI_INTENT_FINAL;
        hslRequest.target_width = 9; hslRequest.target_height = 7;
        compareForcedCase(session, forced, hslRequest, "HSL extremes, film " + std::to_string(film) + " preview " + std::to_string(preview));
    }
    for (size_t channel = 0; channel < 8; ++channel) {
        hsl.hue[channel] = channel % 2 == 0 ? -40 : 70;
        hsl.saturation[channel] = channel % 2 == 0 ? 35 : -60;
        hsl.lightness[channel] = channel % 2 == 0 ? -15 : 20;
    }
    sony2fuji_photo_effects_config combinedEffects{1, sizeof(combinedEffects), -65, 35, -37, 60, 80, 70, 25, 50};
    for (auto* target : {session, forced}) {
        sony2fuji_session_set_hsl(target, &hsl);
        sony2fuji_session_set_photo_effects(target, &combinedEffects);
        sony2fuji_session_set_chroma_denoise(target, 2);
    }
    hslRequest.noise_reduction = .4f; hslRequest.sharpening = .7f;
    compareForcedCase(session, forced, hslRequest, "HSL before chroma/detail/effects and final resize");
    sony2fuji_tone_controls_config tone{1,sizeof(tone),.6f,-.4f,.8f};
    for (auto* target : {session,forced}) sony2fuji_session_set_tone_controls(target,&tone);
    compareForcedCase(session,forced,hslRequest,"Tone controls with LUT, HSL, chroma, detail, effects and resize");
    sony2fuji_color_grading_config grading{1,sizeof(grading),220,75,110,35,35,60};
    for (auto* target : {session,forced})checkPass(sony2fuji_session_set_color_grading(target,&grading)==SONY2FUJI_STATUS_OK,"grading combination setter");
    compareForcedCase(session,forced,hslRequest,"Grading with tone, LUT, HSL, chroma, detail, effects and resize");
    sony2fuji_tone_curve_config curve{1,sizeof(curve),SONY2FUJI_CURVE_CUSTOM,4,{{0,0},{.25,.12},{.75,.88},{1,1}}};
    for (auto* target : {session,forced}) sony2fuji_session_set_tone_curve(target,&curve);
    hslRequest.tone_curve=0;
    compareForcedCase(session,forced,hslRequest,"Custom curve with grading, tone, LUT, HSL, chroma, detail, effects and resize");
    curve={1,sizeof(curve),SONY2FUJI_CURVE_LEGACY,0,{}};
    for (auto* target : {session,forced}) sony2fuji_session_set_tone_curve(target,&curve);
    grading={1,sizeof(grading),0,0,0,0,0,0};
    for (auto* target : {session,forced})sony2fuji_session_set_color_grading(target,&grading);
    tone.black_point=tone.white_point=tone.vibrance=0;
    for (auto* target : {session,forced}) sony2fuji_session_set_tone_controls(target,&tone);
    hsl = {SONY2FUJI_HSL_CONFIG_VERSION, sizeof(hsl), {}, {}, {}};
    for (auto* target : {session, forced}) {
        sony2fuji_session_set_hsl(target, &hsl);
        sony2fuji_session_set_photo_effects(target, &noEffects);
        sony2fuji_session_set_chroma_denoise(target, 0);
    }
    compareForcedCase(session, forced, baseline, "HSL reset restores the existing GPU path");

    {
        std::vector<unsigned char> vividPixels = {
            0, 0, 0,
            128, 128, 128,
            255, 255, 255,
            230, 38, 38,
            217, 51, 38,
            30, 210, 90,
            40, 80, 240,
            250, 220, 45
        };
        auto v2Req = baseRequest(vividPixels, 8, 1);
        sony2fuji_tone_curve_set_v2_config v2{};
        v2.version = SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION;
        v2.struct_size = sizeof(v2);
        for (auto& c : v2.curves) {
            c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
            c.struct_size = sizeof(c);
            c.mode = SONY2FUJI_CURVE_LEGACY;
        }
        v2.parametric.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
        v2.parametric.struct_size = sizeof(v2.parametric);
        v2.parametric.split_shadow = 0.25f;
        v2.parametric.split_midtone = 0.50f;
        v2.parametric.split_highlight = 0.75f;

        v2.curves[0].mode = SONY2FUJI_CURVE_CUSTOM;
        v2.curves[0].count = 3;
        v2.curves[0].points[0] = {0.0, 0.12};
        v2.curves[0].points[1] = {0.45, 0.72};
        v2.curves[0].points[2] = {1.0, 0.88};
        v2.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
        v2.curves[1].count = 3;
        v2.curves[1].points[0] = {0.0, 0.04};
        v2.curves[1].points[1] = {0.5, 0.60};
        v2.curves[1].points[2] = {1.0, 0.95};
        v2.curves[3].mode = SONY2FUJI_CURVE_CUSTOM;
        v2.curves[3].count = 3;
        v2.curves[3].points[0] = {0.0, 0.0};
        v2.curves[3].points[1] = {0.5, 0.42};
        v2.curves[3].points[2] = {1.0, 1.0};
        v2.parametric.shadows = 50.0f;
        v2.parametric.darks = -30.0f;
        v2.parametric.lights = 40.0f;
        v2.parametric.highlights = -25.0f;
        v2.apply_to_luminosity = 0;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_tone_curves_v2(target, &v2) == SONY2FUJI_STATUS_OK, "v2 RGB setter");
        }
        compareForcedCase(session, forced, v2Req, "Tone curve v2 unpinned + parametric + R/B channels");

        v2.apply_to_luminosity = 1;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_tone_curves_v2(target, &v2) == SONY2FUJI_STATUS_OK, "v2 Luminosity setter");
        }
        compareForcedCase(session, forced, v2Req, "Tone curve v2 Luminosity mode + gamut clamp + R/B channels");

        sony2fuji_color_grading_v2_config gv2{};
        gv2.version = SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION;
        gv2.struct_size = sizeof(gv2);
        gv2.shadows_hue = 215.0f; gv2.shadows_saturation = 32.0f; gv2.shadows_luminance = -18.0f;
        gv2.midtones_hue = 45.0f; gv2.midtones_saturation = 22.0f; gv2.midtones_luminance = 8.0f;
        gv2.highlights_hue = 320.0f; gv2.highlights_saturation = 28.0f; gv2.highlights_luminance = -12.0f;
        gv2.global_hue = 160.0f; gv2.global_saturation = 18.0f; gv2.global_luminance = 10.0f;
        gv2.blending = 74.0f;
        gv2.balance = -26.0f;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_color_grading_v2(target, &gv2) == SONY2FUJI_STATUS_OK, "grading v2 setter");
        }
        compareForcedCase(session, forced, v2Req, "Combined Tone Curve v2 (Luminosity + Parametric + RGB) + Color Grading v2");
        v2.apply_to_luminosity = 0;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_tone_curves_v2(target, &v2) == SONY2FUJI_STATUS_OK, "v2 RGB combined setter");
        }
        compareForcedCase(session, forced, v2Req, "Combined Tone Curve v2 (RGB + Parametric) + Color Grading v2");
        sony2fuji_color_grading_v2_config resetGv2{SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION, sizeof(resetGv2), 0,0,0, 0,0,0, 0,0,0, 0,0,0, 50.0f, 0.0f};
        for (auto* target : {session, forced}) {
            sony2fuji_session_set_color_grading_v2(target, &resetGv2);
        }

        sony2fuji::ImageData residualInput(4, 1);
        residualInput.pixels = {
            {-0.2f, 0.5f, 1.3f},
            {0.0f, 1e8f, -0.05f},
            {1.5f, -0.3f, 0.8f},
            {0.2f, 0.4f, 0.6f}
        };
        sony2fuji::RenderParams bypassParams;
        bypassParams.brightness = bypassParams.contrast = bypassParams.saturation = 1.0f;
        bypassParams.temperature = 6500.0f;
        bypassParams.intent = sony2fuji::RenderIntent::Final;
        bypassParams.curveApplyToLuminosity = true;
        bypassParams.parametricCurve = {0.f, 0.f, 0.f, 0.f, 0.15f, 0.40f, 0.85f};
        bypassParams.customCurve = sony2fuji::ToneCurve(
            {sony2fuji::ToneCurveMode::Custom, 3, {{{0, 0}, {0.5, 0.5}, {1, 1}}}}, sony2fuji::ToneCurveEndpoints::Free);
        sony2fuji::ImageData bypassOut;
#ifdef SONY2FUJI_ENABLE_D3D11
        sony2fuji::D3D11PhotoRenderer bypassRenderer;
        const bool bypassOk = bypassRenderer.render(residualInput, sony2fuji::ColorSpace::sRGB, bypassParams, 4, 1, 0, bypassOut);
#else
        const bool bypassOk = sony2fuji::renderPhotoMetal(residualInput, sony2fuji::ColorSpace::sRGB, bypassParams, 4, 1, bypassOut);
#endif
        bool bypassExact = bypassOk && bypassOut.pixels.size() == residualInput.pixels.size();
        for (size_t i = 0; bypassExact && i < residualInput.pixels.size(); ++i) {
            const double er = sony2fuji::neutralDisplay(residualInput.pixels[i].r);
            const double eg = sony2fuji::neutralDisplay(residualInput.pixels[i].g);
            const double eb = sony2fuji::neutralDisplay(residualInput.pixels[i].b);
            bypassExact &= std::abs(bypassOut.pixels[i].r - er) <= 1e-5 &&
                           std::abs(bypassOut.pixels[i].g - eg) <= 1e-5 &&
                           std::abs(bypassOut.pixels[i].b - eb) <= 1e-5;
        }
        checkPass(bypassExact, "Tone curve v2 inactive bypass preserves <0 and >1 residuals on GPU");

        sony2fuji_tone_curve_config resetCurve{SONY2FUJI_TONE_CURVE_CONFIG_VERSION, sizeof(resetCurve), SONY2FUJI_CURVE_LEGACY, 0, {}};
        for (auto* target : {session, forced}) sony2fuji_session_set_tone_curve(target, &resetCurve);
    }
    {
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_processing_version(target, SONY2FUJI_PROCESSING_BASIC_V3) == SONY2FUJI_STATUS_OK,
                "BasicV3 session version sets");
        }
        const auto srgbLutPath = makePhotoLUT("sRGB", "Display");
        {
            std::ofstream file(srgbLutPath);
            file << "# Gamma: sRGB to sRGB\n# Gamut: ITUR BT709 to ITUR BT709\n"
                 << "LUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n";
            for (int b = 0; b < 2; ++b) for (int g = 0; g < 2; ++g) for (int r = 0; r < 2; ++r)
                file << (0.04f + 0.92f * r) << ' ' << (0.05f + 0.90f * g) << ' ' << (0.06f + 0.88f * b) << '\n';
        }
        const auto srgbLutUtf8 = srgbLutPath.u8string();
        sony2fuji_tone_controls_config v3Tone{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION, sizeof(v3Tone), -0.3f, 0.4f, 0.5f};
        for (auto* target : {session, forced}) sony2fuji_session_set_tone_controls(target, &v3Tone);
        auto v3Req = baseRequest(ramp, 17, 13);
        v3Req.lut_path = srgbLutUtf8.c_str();
        v3Req.lut_strength = 0.85f;
        v3Req.highlights = -0.4f;
        v3Req.shadows = 0.5f;
        v3Req.contrast = 1.35f;
        v3Req.saturation = 1.15f;
        for (bool preview : {true, false}) {
            v3Req.intent = preview ? SONY2FUJI_INTENT_PREVIEW : SONY2FUJI_INTENT_FINAL;
            v3Req.target_width = preview ? 11 : 9;
            v3Req.target_height = preview ? 9 : 7;
            compareForcedCase(session, forced, v3Req,
                std::string("BasicV3 GPU vs CPU ") + (preview ? "PREVIEW" : "FINAL"));
        }

        sony2fuji_tone_curve_set_v2_config v2{};
        v2.version = SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION;
        v2.struct_size = sizeof(v2);
        for (auto& c : v2.curves) {
            c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
            c.struct_size = sizeof(c);
            c.mode = SONY2FUJI_CURVE_LEGACY;
        }
        v2.curves[0].mode = SONY2FUJI_CURVE_CUSTOM;
        v2.curves[0].count = 3;
        v2.curves[0].points[0] = {0.0, 0.08};
        v2.curves[0].points[1] = {0.5, 0.64};
        v2.curves[0].points[2] = {1.0, 0.92};
        v2.curves[1].mode = SONY2FUJI_CURVE_CUSTOM;
        v2.curves[1].count = 3;
        v2.curves[1].points[0] = {0.0, 0.02};
        v2.curves[1].points[1] = {0.5, 0.56};
        v2.curves[1].points[2] = {1.0, 0.96};
        v2.parametric.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
        v2.parametric.struct_size = sizeof(v2.parametric);
        v2.parametric.shadows = 35.0f;
        v2.parametric.darks = -20.0f;
        v2.parametric.lights = 25.0f;
        v2.parametric.highlights = -15.0f;
        v2.parametric.split_shadow = 0.25f;
        v2.parametric.split_midtone = 0.50f;
        v2.parametric.split_highlight = 0.75f;
        v2.apply_to_luminosity = 1;

        sony2fuji_color_grading_v2_config gv2{};
        gv2.version = SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION;
        gv2.struct_size = sizeof(gv2);
        gv2.shadows_hue = 215.0f; gv2.shadows_saturation = 28.0f; gv2.shadows_luminance = -15.0f;
        gv2.midtones_hue = 45.0f; gv2.midtones_saturation = 20.0f; gv2.midtones_luminance = 6.0f;
        gv2.highlights_hue = 320.0f; gv2.highlights_saturation = 24.0f; gv2.highlights_luminance = -10.0f;
        gv2.global_hue = 160.0f; gv2.global_saturation = 15.0f; gv2.global_luminance = 8.0f;
        gv2.blending = 72.0f;
        gv2.balance = -24.0f;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_tone_curves_v2(target, &v2) == SONY2FUJI_STATUS_OK,
                "combined BasicV3 + v2 curve setter");
            checkPass(sony2fuji_session_set_color_grading_v2(target, &gv2) == SONY2FUJI_STATUS_OK,
                "combined BasicV3 + v2 grading setter");
        }
        v3Req.intent = SONY2FUJI_INTENT_FINAL;
        v3Req.target_width = 17;
        v3Req.target_height = 13;
        compareForcedCase(session, forced, v3Req,
            "Combined BasicV3 + Tone Curve v2 (Luminosity + Parametric + R) + Color Grading v2 GPU vs CPU");

        auto renderCpu = [&](sony2fuji_session* s) {
            sony2fuji_buffer buf{};
            checkPass(sony2fuji_process(s, &v3Req, &buf) == SONY2FUJI_STATUS_OK, "CPU BasicV3 fusion render succeeds");
            std::vector<unsigned char> bytes(buf.size_bytes);
            std::memcpy(bytes.data(), buf.data, buf.size_bytes);
            sony2fuji_release_buffer(&buf);
            return bytes;
        };
        const auto cpuFullV2 = renderCpu(session);

        auto gv1Equiv = gv2;
        gv1Equiv.shadows_luminance = gv1Equiv.midtones_luminance = gv1Equiv.highlights_luminance = 0.0f;
        gv1Equiv.global_hue = gv1Equiv.global_saturation = gv1Equiv.global_luminance = 0.0f;
        gv1Equiv.blending = 50.0f;
        gv1Equiv.balance = 0.0f;
        checkPass(sony2fuji_session_set_color_grading_v2(session, &gv1Equiv) == SONY2FUJI_STATUS_OK,
            "v1-equiv grading setter");
        const auto cpuV1Grading = renderCpu(session);
        checkPass(cpuFullV2 != cpuV1Grading,
            "BasicV3 CPU fusion path applies v2 5-zone Color Grading (global/luminance/blending/balance)");

        checkPass(sony2fuji_session_set_color_grading_v2(session, &gv2) == SONY2FUJI_STATUS_OK,
            "restore v2 grading setter");
        auto v2NoParamNoLum = v2;
        v2NoParamNoLum.apply_to_luminosity = 0;
        v2NoParamNoLum.parametric.shadows = v2NoParamNoLum.parametric.darks = 0.0f;
        v2NoParamNoLum.parametric.lights = v2NoParamNoLum.parametric.highlights = 0.0f;
        checkPass(sony2fuji_session_set_tone_curves_v2(session, &v2NoParamNoLum) == SONY2FUJI_STATUS_OK,
            "no-parametric/no-lum curve setter");
        const auto cpuNoParamNoLum = renderCpu(session);
        checkPass(cpuFullV2 != cpuNoParamNoLum,
            "BasicV3 CPU fusion path applies Parametric + Luminosity Tone Curve v2");

        v2.apply_to_luminosity = 0;
        for (auto* target : {session, forced}) {
            checkPass(sony2fuji_session_set_tone_curves_v2(target, &v2) == SONY2FUJI_STATUS_OK,
                "combined BasicV3 + v2 RGB curve setter");
        }
        compareForcedCase(session, forced, v3Req,
            "Combined BasicV3 + Tone Curve v2 (RGB + Parametric) + Color Grading v2 GPU vs CPU");

        sony2fuji_tone_curve_set_v2_config resetV2{};
        resetV2.version = SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION;
        resetV2.struct_size = sizeof(resetV2);
        for (auto& c : resetV2.curves) {
            c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
            c.struct_size = sizeof(c);
            c.mode = SONY2FUJI_CURVE_LEGACY;
        }
        resetV2.parametric.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
        resetV2.parametric.struct_size = sizeof(resetV2.parametric);
        resetV2.parametric.split_shadow = 0.25f;
        resetV2.parametric.split_midtone = 0.50f;
        resetV2.parametric.split_highlight = 0.75f;
        sony2fuji_color_grading_v2_config resetGv2{SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION, sizeof(resetGv2), 0,0,0, 0,0,0, 0,0,0, 0,0,0, 50.0f, 0.0f};
        v3Tone.black_point = v3Tone.white_point = v3Tone.vibrance = 0;
        for (auto* target : {session, forced}) {
            sony2fuji_session_set_tone_curves_v2(target, &resetV2);
            sony2fuji_session_set_color_grading_v2(target, &resetGv2);
            sony2fuji_session_set_tone_controls(target, &v3Tone);
            sony2fuji_session_set_processing_version(target, SONY2FUJI_PROCESSING_LEGACY);
        }
        {
            auto renderBytes = [](sony2fuji_session* s, sony2fuji_processing_version pv, const sony2fuji_request& req) {
                checkPass(sony2fuji_session_set_processing_version(s, pv) == SONY2FUJI_STATUS_OK,
                    "set processing version for v4/v5 contrast test");
                sony2fuji_buffer buf{};
                checkPass(sony2fuji_process(s, &req, &buf) == SONY2FUJI_STATUS_OK, "render succeeds");
                std::vector<unsigned char> out(buf.size_bytes);
                std::memcpy(out.data(), buf.data, buf.size_bytes);
                sony2fuji_release_buffer(&buf);
                return out;
            };
            auto cReq = baseRequest(ramp, 17, 13);
            cReq.intent = SONY2FUJI_INTENT_FINAL;
            cReq.target_width = 17;
            cReq.target_height = 13;
            cReq.contrast = 1.0f;
            const auto v4Zero = renderBytes(session, SONY2FUJI_PROCESSING_FRONTEND_V4, cReq);
            const auto v5Zero = renderBytes(session, SONY2FUJI_PROCESSING_BASIC_V5, cReq);
            checkPass(v4Zero == v5Zero, "v4 and v5 are pixel-identical when contrast == 0 (1.0)");

            for (float contrastVal : {1.5f, 0.5f}) {
                cReq.contrast = contrastVal;
                const auto v3Out = renderBytes(session, SONY2FUJI_PROCESSING_BASIC_V3, cReq);
                const auto v4Out = renderBytes(session, SONY2FUJI_PROCESSING_FRONTEND_V4, cReq);
                const auto v5Out = renderBytes(session, SONY2FUJI_PROCESSING_BASIC_V5, cReq);
                checkPass(v4Out != v5Out, "v4 and v5 differ when contrast != 0");
                // Display buffer input bypasses scene gamut compression, so v3 and v4 contrast must match bit-for-bit
                // and agree with basicContrastV3, while v5 agrees with basicContrastV5.
                auto dispReq = cReq;
                dispReq.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
                dispReq.input_is_linear = 0;
                const auto v3Disp = renderBytes(session, SONY2FUJI_PROCESSING_BASIC_V3, dispReq);
                const auto v4Disp = renderBytes(session, SONY2FUJI_PROCESSING_FRONTEND_V4, dispReq);
                const auto v5Disp = renderBytes(session, SONY2FUJI_PROCESSING_BASIC_V5, dispReq);
                bool v3MatchesRef = v3Disp.size() == ramp.size();
                bool v5MatchesRef = v5Disp.size() == ramp.size();
                for (size_t i = 0; i + 2 < ramp.size() && v3MatchesRef && v5MatchesRef; i += 3) {
                    const sony2fuji::RGB in(ramp[i] / 255.0f, ramp[i + 1] / 255.0f, ramp[i + 2] / 255.0f);
                    const float amt = contrastVal - 1.0f;
                    const sony2fuji::RGB refV3(
                        sony2fuji::basicContrastV3(in.r, amt),
                        sony2fuji::basicContrastV3(in.g, amt),
                        sony2fuji::basicContrastV3(in.b, amt));
                    const sony2fuji::RGB refV5 = sony2fuji::basicContrastV5Color(in, amt);
                    const int expV3[3] = {
                        static_cast<int>(std::lround(std::clamp(refV3.r, 0.0f, 1.0f) * 255.0f)),
                        static_cast<int>(std::lround(std::clamp(refV3.g, 0.0f, 1.0f) * 255.0f)),
                        static_cast<int>(std::lround(std::clamp(refV3.b, 0.0f, 1.0f) * 255.0f))};
                    const int expV5[3] = {
                        static_cast<int>(std::lround(std::clamp(refV5.r, 0.0f, 1.0f) * 255.0f)),
                        static_cast<int>(std::lround(std::clamp(refV5.g, 0.0f, 1.0f) * 255.0f)),
                        static_cast<int>(std::lround(std::clamp(refV5.b, 0.0f, 1.0f) * 255.0f))};
                    for (int c = 0; c < 3; ++c) {
                        v3MatchesRef &= std::abs(static_cast<int>(v3Disp[i + c]) - expV3[c]) <= 1;
                        v5MatchesRef &= std::abs(static_cast<int>(v5Disp[i + c]) - expV5[c]) <= 1;
                    }
                }
                checkPass(v3Disp == v4Disp && v3MatchesRef && v5MatchesRef && v4Disp != v5Disp,
                    "v3 and v4 keep legacy contrast while v5 uses the new contrast curve");
                (void)v3Out;

                for (auto* target : {session, forced}) {
                    checkPass(sony2fuji_session_set_processing_version(target, SONY2FUJI_PROCESSING_BASIC_V5) == SONY2FUJI_STATUS_OK,
                        "BasicV5 session version sets");
                }
                for (bool preview : {true, false}) {
                    cReq.intent = preview ? SONY2FUJI_INTENT_PREVIEW : SONY2FUJI_INTENT_FINAL;
                    cReq.target_width = preview ? 11 : 17;
                    cReq.target_height = preview ? 9 : 13;
                    compareForcedCase(session, forced, cReq,
                        std::string("BasicV5 contrast GPU vs CPU ") + (preview ? "PREVIEW" : "FINAL"));
                }
            }
            for (auto* target : {session, forced}) {
                sony2fuji_session_set_processing_version(target, SONY2FUJI_PROCESSING_LEGACY);
            }
            testBasicV5ExportGamutParity();
            testBasicV5ShadowsHighlightsParity();
        }
        std::filesystem::remove(srgbLutPath);
    }
    std::filesystem::remove(hslLutPath);
    sony2fuji_session_destroy(forced);

#if defined(SONY2FUJI_ENABLE_METAL)
    {
        const std::string rawFixture =
            (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
        sony2fuji::Pipeline gpuPipe;
        sony2fuji::Pipeline cpuPipe;
        gpuPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        gpuPipe.setViewportPreview(true);
        cpuPipe.setViewportPreview(true);
        gpuPipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV3);
        cpuPipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV3);

        sony2fuji::PhotoEffectsOptions fx{};
        fx.vignetteAmount = -25.0f;
        fx.grainAmount = 18.0f;
        sony2fuji::FilmOpticsOptions fo{};
        fo.halationAmount = 35.0f;
        fo.halationRadius = 40.0f;
        fo.bloomAmount = 25.0f;
        fo.bloomRadius = 35.0f;
        sony2fuji::AtmosphereOptions atm{};
        atm.texture = 0.35f;
        sony2fuji::SharpenV2Options sv2{};
        sv2.luminanceV2 = true;
        sv2.radius = 1.4f;
        sv2.masking = 0.25f;

        for (auto* p : {&gpuPipe, &cpuPipe}) {
            p->setPhotoEffects(fx);
            p->setFilmOptics(fo);
            p->setAtmosphere(atm);
            p->setSharpenV2(sv2);
        }

        sony2fuji::RenderParams rp{};
        rp.inputType = sony2fuji::RenderInputType::Raw;
        rp.inputPath = rawFixture;
        rp.wbMode = sony2fuji::RenderWhiteBalanceMode::Camera;
        rp.exposureEV = 0.3f;
        rp.contrast = 1.1f;
        rp.sharpening = 0.6f;
        rp.intent = sony2fuji::RenderIntent::Preview;
        rp.sizeMode = sony2fuji::RenderSizeMode::LimitLongEdge;
        rp.previewLongEdge = 24;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

        auto maxByteDiff = [](const sony2fuji::OwnedPixelBuffer& a, const sony2fuji::OwnedPixelBuffer& b) -> int {
            if (a.width != b.width || a.height != b.height || a.sizeBytes != b.sizeBytes || !a.data || !b.data) return 999;
            const auto* pa = static_cast<const uint8_t*>(a.data);
            const auto* pb = static_cast<const uint8_t*>(b.data);
            int m = 0;
            for (size_t i = 0; i < a.sizeBytes; ++i) {
                m = std::max(m, std::abs(int(pa[i]) - int(pb[i])));
            }
            return m;
        };

        sony2fuji::OwnedPixelBuffer gpuOut1, cpuOut1;
        checkPass(gpuPipe.process(rp, &gpuOut1) == sony2fuji::RenderStatus::Ok,
            "T1-A Metal resident full-stack (FilmOptics+Texture+SharpenV2+Effects) first render succeeds");
        checkPass(cpuPipe.process(rp, &cpuOut1) == sony2fuji::RenderStatus::Ok,
            "T1-A CPU reference first render succeeds");
        const int diff1 = maxByteDiff(gpuOut1, cpuOut1);
        checkPass(diff1 <= 2,
            "T1-A Metal resident full-stack matches CPU reference (maxDiff=" + std::to_string(diff1) + ")");
        checkPass(gpuPipe.metalLastRenderResident(),
            "T1-A Metal full-stack render executes on GPU-resident path");
        checkPass(gpuPipe.viewportResizeBuilds() == 1,
            "T1-A first viewport render builds 1 viewport downsample");
        checkPass(gpuPipe.metalSourceUploads() == 1,
            "T1-A first viewport render performs 1 Metal source upload");
        checkPass(gpuPipe.metalCommandBuffers() == 1,
            "T1-A full-stack incl. Halation+Bloom+Texture+SharpenV2+Effects commits exactly 1 MTLCommandBuffer");

        rp.exposureEV = 0.7f;
        rp.contrast = 1.2f;
        fo.halationAmount = 55.0f;
        fo.bloomAmount = 40.0f;
        fx.vignetteAmount = -40.0f;
        for (auto* p : {&gpuPipe, &cpuPipe}) {
            p->setFilmOptics(fo);
            p->setPhotoEffects(fx);
        }
        sony2fuji::OwnedPixelBuffer gpuOut2, cpuOut2;
        checkPass(gpuPipe.process(rp, &gpuOut2) == sony2fuji::RenderStatus::Ok,
            "T1-A Metal resident second slider render succeeds");
        checkPass(cpuPipe.process(rp, &cpuOut2) == sony2fuji::RenderStatus::Ok,
            "T1-A CPU reference second slider render succeeds");
        const int diff2 = maxByteDiff(gpuOut2, cpuOut2);
        checkPass(diff2 <= 2,
            "T1-A Metal resident cached-source render matches CPU reference (maxDiff=" + std::to_string(diff2) + ")");
        checkPass(gpuPipe.viewportResizeBuilds() == 1,
            "T1-A slider edit reuses cached viewport downsample (0 extra resizeBilinear)");
        checkPass(gpuPipe.metalSourceUploads() == 1,
            "T1-A slider edit reuses cached Metal source buffer (0 extra GPU uploads)");
        checkPass(gpuPipe.metalCommandBuffers() == 2,
            "T1-A slider edit commits exactly 1 additional MTLCommandBuffer");

        atm.dehaze = 0.45f;
        atm.clarity = 0.35f;
        for (auto* p : {&gpuPipe, &cpuPipe}) p->setAtmosphere(atm);
        sony2fuji::OwnedPixelBuffer gpuOut3, cpuOut3;
        checkPass(gpuPipe.process(rp, &gpuOut3) == sony2fuji::RenderStatus::Ok,
            "T1-A Metal resident Dehaze+Clarity+FilmOptics render succeeds");
        checkPass(cpuPipe.process(rp, &cpuOut3) == sony2fuji::RenderStatus::Ok,
            "T1-A CPU reference Dehaze+Clarity+FilmOptics render succeeds");
        const int diff3 = maxByteDiff(gpuOut3, cpuOut3);
        checkPass(diff3 <= 2,
            "T1-A Metal resident Dehaze+Clarity+FilmOptics matches CPU reference (maxDiff=" + std::to_string(diff3) + ")");
        checkPass(gpuPipe.metalLastRenderResident() && gpuPipe.metalSourceUploads() == 1,
            "T1-A Dehaze+Clarity stays GPU-resident with 0 extra source uploads");
        checkPass(gpuPipe.dehazeAnalysisBuilds() == 1,
            "T1-A Dehaze builds 1 DehazeAnalysis directly over shared Metal buffer");

        atm.dehaze = 0.70f;
        for (auto* p : {&gpuPipe, &cpuPipe}) p->setAtmosphere(atm);
        sony2fuji::OwnedPixelBuffer gpuOut4;
        checkPass(gpuPipe.process(rp, &gpuOut4) == sony2fuji::RenderStatus::Ok && gpuPipe.dehazeAnalysisBuilds() == 1,
            "T1-A Dehaze slider tweak reuses DehazeAnalysis cache on resident Metal path");

        rp.previewLongEdge = 16;
        sony2fuji::OwnedPixelBuffer gpuOut5, cpuOut5;
        checkPass(gpuPipe.process(rp, &gpuOut5) == sony2fuji::RenderStatus::Ok &&
                  cpuPipe.process(rp, &cpuOut5) == sony2fuji::RenderStatus::Ok,
            "T1-A viewport size change renders cleanly on GPU and CPU");
        const int diff5 = maxByteDiff(gpuOut5, cpuOut5);
        checkPass(diff5 <= 2 && gpuPipe.viewportResizeBuilds() == 2 && gpuPipe.metalSourceUploads() == 2,
            "T1-A viewport size change invalidates and rebuilds viewport & Metal source caches (maxDiff=" +
                std::to_string(diff5) + ")");

        {
            sony2fuji::Pipeline b1Cpu, b1Auto, b1Force;
            b1Cpu.setGpuConfig(sony2fuji::GpuMode::Off);
            b1Auto.setGpuConfig(sony2fuji::GpuMode::Auto);
            b1Force.setGpuConfig(sony2fuji::GpuMode::Force);
            for (auto* p : {&b1Cpu, &b1Auto, &b1Force}) {
                p->setProcessingVersion(sony2fuji::ProcessingVersion::BasicV3);
                p->setInteractivePreview(true);
                p->setViewportPreview(true);
            }
            sony2fuji::RenderParams b1p;
            b1p.inputType = sony2fuji::RenderInputType::Raw;
            b1p.inputPath = rawFixture;
            b1p.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            b1p.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
            b1p.intent = sony2fuji::RenderIntent::Preview;
            b1p.sizeMode = sony2fuji::RenderSizeMode::Native;
            b1p.previewLongEdge = 64;
            b1p.highlights = -0.35f;
            b1p.shadows = 0.25f;

            sony2fuji::OwnedPixelBuffer b1CpuOut, b1AutoOut, b1ForceOut;
            const auto stCpu = b1Cpu.process(b1p, &b1CpuOut);
            const auto stAuto = b1Auto.process(b1p, &b1AutoOut);
            const auto stForce = b1Force.process(b1p, &b1ForceOut);
            checkPass(stCpu == sony2fuji::RenderStatus::Ok &&
                      stAuto == sony2fuji::RenderStatus::Ok &&
                      stForce == sony2fuji::RenderStatus::Ok,
                "B1 BasicV3 interactive half-size viewport without extra downsample succeeds in Off/Auto/Force");
            checkPass(b1Auto.lastBackend() == sony2fuji::RenderBackend::Metal &&
                      b1Force.lastBackend() == sony2fuji::RenderBackend::Metal,
                "B1 BasicV3 interactive half-size viewport executes on Metal GPU");
            const int b1DiffAuto = maxByteDiff(b1AutoOut, b1CpuOut);
            const int b1DiffForce = maxByteDiff(b1ForceOut, b1CpuOut);
            checkPass(b1DiffAuto <= 2 && b1DiffForce <= 2,
                "B1 BasicV3 interactive half-size viewport GPU parity <= 2 DN (auto=" +
                    std::to_string(b1DiffAuto) + ", force=" + std::to_string(b1DiffForce) + ")");
        }

        {
            checkPass(gpuPipe.metalSourceCacheBytes() > 0 && gpuPipe.metalWorkspaceBytes() > 0,
                "B2 preview render populates Metal source cache and workspace before export");
            sony2fuji::RenderParams finalRp = rp;
            finalRp.intent = sony2fuji::RenderIntent::Final;
            finalRp.previewLongEdge = 0;
            finalRp.sizeMode = sony2fuji::RenderSizeMode::Native;
            sony2fuji::OwnedPixelBuffer finalGpuOut, finalCpuOut;
            checkPass(gpuPipe.process(finalRp, &finalGpuOut) == sony2fuji::RenderStatus::Ok &&
                      cpuPipe.process(finalRp, &finalCpuOut) == sony2fuji::RenderStatus::Ok,
                "B2 Final export render succeeds on Metal GPU and CPU");
            checkPass(maxByteDiff(finalGpuOut, finalCpuOut) <= 2,
                "B2 Final export render matches CPU within 2 DN");
            checkPass(gpuPipe.metalSourceCacheBytes() == 0 && gpuPipe.metalWorkspaceBytes() == 0,
                "B2 Final export reclaims Metal source cache and workspace buffers");

            sony2fuji::OwnedPixelBuffer prevAgainOut;
            checkPass(gpuPipe.process(rp, &prevAgainOut) == sony2fuji::RenderStatus::Ok &&
                      gpuPipe.metalSourceCacheBytes() > 0 && gpuPipe.metalWorkspaceBytes() > 0,
                "B2 subsequent RAW preview repopulates Metal source cache and workspace");
            const uint64_t decodesBeforeSwitch = gpuPipe.rawDecodeCount();
            std::vector<unsigned char> switchPixels(16u * 16u * 3u, 128u);
            sony2fuji::RenderParams bufRp;
            bufRp.inputType = sony2fuji::RenderInputType::Buffer;
            bufRp.inputPixels = switchPixels.data();
            bufRp.inputWidth = 16;
            bufRp.inputHeight = 16;
            bufRp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            bufRp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            bufRp.inputIsLinear = false;
            bufRp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            bufRp.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
            bufRp.sizeMode = sony2fuji::RenderSizeMode::Native;
            bufRp.intent = sony2fuji::RenderIntent::Preview;
            sony2fuji::OwnedPixelBuffer bufOut;
            checkPass(gpuPipe.process(bufRp, &bufOut) == sony2fuji::RenderStatus::Ok,
                "B2 switching RAW session to Buffer input succeeds");
            sony2fuji::OwnedPixelBuffer rawAfterSwitchOut;
            checkPass(gpuPipe.process(rp, &rawAfterSwitchOut) == sony2fuji::RenderStatus::Ok &&
                      gpuPipe.rawDecodeCount() == decodesBeforeSwitch + 1,
                "B2 switching RAW session to Buffer releases prior RAW cache before next RAW load");
        }
    }
#endif
    {
        constexpr uint32_t kW = 64, kH = 48;
        std::vector<unsigned char> hazePixels(size_t(kW) * kH * 3);
        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                const size_t idx = (size_t(y) * kW + x) * 3;
                hazePixels[idx + 0] = static_cast<unsigned char>(40 + (x * 160) / kW);
                hazePixels[idx + 1] = static_cast<unsigned char>(50 + (y * 140) / kH);
                hazePixels[idx + 2] = static_cast<unsigned char>(70 + ((x + y) * 110) / (kW + kH));
            }
        }
        sony2fuji::Pipeline gpuPipe;
        gpuPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        gpuPipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV3);
        sony2fuji::Pipeline cpuPipe;
        cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        cpuPipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV3);

        sony2fuji::RenderParams rp;
        rp.inputType = sony2fuji::RenderInputType::Buffer;
        rp.inputPixels = hazePixels.data();
        rp.inputWidth = kW;
        rp.inputHeight = kH;
        rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        rp.inputIsLinear = false;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
        rp.sizeMode = sony2fuji::RenderSizeMode::Native;
        rp.intent = sony2fuji::RenderIntent::Final;

        sony2fuji::OwnedPixelBuffer gpuOut1, gpuOut2, gpuOut3, cpuOut2;
        gpuPipe.setAtmosphere(sony2fuji::AtmosphereOptions{0.0f, 0.45f, 0.0f});
        checkPass(gpuPipe.process(rp, &gpuOut1) == sony2fuji::RenderStatus::Ok &&
                  gpuPipe.lastBackend() != sony2fuji::RenderBackend::Cpu,
                  "GPU Force dehaze first render succeeds on hardware backend");
        checkPass(gpuPipe.dehazeAnalysisBuilds() == 1,
                  "GPU dehaze first render records 1 DehazeAnalysis build");

        gpuPipe.setAtmosphere(sony2fuji::AtmosphereOptions{0.0f, 0.85f, 0.0f});
        rp.contrast = 1.25f;
        checkPass(gpuPipe.process(rp, &gpuOut2) == sony2fuji::RenderStatus::Ok &&
                  gpuPipe.lastBackend() != sony2fuji::RenderBackend::Cpu,
                  "GPU Force dehaze second render with changed dehaze/contrast succeeds");
        checkPass(gpuPipe.dehazeAnalysisBuilds() == 1,
                  "GPU dehaze reuses Pipeline::dehazeAnalysis_ cache across dehaze/post-stage edits");

        cpuPipe.setAtmosphere(sony2fuji::AtmosphereOptions{0.0f, 0.85f, 0.0f});
        checkPass(cpuPipe.process(rp, &cpuOut2) == sony2fuji::RenderStatus::Ok,
                  "CPU dehaze reference render succeeds");
        int maxDiff = 0;
        const auto* gBytes = static_cast<const unsigned char*>(gpuOut2.data);
        const auto* cBytes = static_cast<const unsigned char*>(cpuOut2.data);
        for (size_t i = 0; i < gpuOut2.sizeBytes; ++i) {
            maxDiff = std::max(maxDiff, std::abs(int(gBytes[i]) - int(cBytes[i])));
        }
        checkPass(maxDiff <= 2,
                  "Cached GPU dehaze output matches CPU reference within 2 RGB8 codes (maxDiff=" + std::to_string(maxDiff) + ")");

        rp.exposureEV = 0.8f;
        checkPass(gpuPipe.process(rp, &gpuOut3) == sony2fuji::RenderStatus::Ok &&
                  gpuPipe.lastBackend() != sony2fuji::RenderBackend::Cpu,
                  "GPU Force dehaze third render with changed pre-dehaze exposure succeeds");
        checkPass(gpuPipe.dehazeAnalysisBuilds() == 2,
                  "GPU dehaze invalidates and rebuilds cache when pre-dehaze exposure changes");
    }

    // 03: BasicV5 Dehaze — CPU vs Metal, Metal A vs CPU A <= 0.004, 100% mask vs whole (Ordinary & RAW),
    // cache build counts, ROI parity, banded parity, and wide-gamut cache isolation.
    {
        constexpr int kW = 192, kH = 128;
        std::vector<unsigned char> ordBytes(size_t(kW) * kH * 3);
        for (int y = 0; y < kH; ++y) for (int x = 0; x < kW; ++x) {
            const float fx = float(x) / float(kW - 1), fy = float(y) / float(kH - 1);
            float r = 0.35f + 0.45f * fx, g = 0.50f + 0.35f * fy, b = 0.78f - 0.35f * fx * fy;
            if (y == 48 || y == 49) { r = g = b = 0.0f; }
            else if (y > 96 && x < 48) { r = 0.88f; g = 0.32f; b = 0.16f; }
            const size_t o = (size_t(y) * kW + x) * 3;
            ordBytes[o] = static_cast<unsigned char>(std::lround(std::clamp(r, 0.0f, 1.0f) * 255.0f));
            ordBytes[o + 1] = static_cast<unsigned char>(std::lround(std::clamp(g, 0.0f, 1.0f) * 255.0f));
            ordBytes[o + 2] = static_cast<unsigned char>(std::lround(std::clamp(b, 0.0f, 1.0f) * 255.0f));
        }
        auto makeFullMask = [](float dz) {
            sony2fuji::LocalMaskStackOptions st;
            sony2fuji::LocalMaskLayer l;
            l.id = "full_dz"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
            l.adjustments.dehaze = dz;
            st.layers.push_back(l);
            return st;
        };
        auto maxBufDn = [](const sony2fuji::OwnedPixelBuffer& a, const sony2fuji::OwnedPixelBuffer& b) {
            int m = 0;
            const auto *pa = static_cast<const unsigned char*>(a.data), *pb = static_cast<const unsigned char*>(b.data);
            for (size_t i = 0; i < a.sizeBytes; ++i) m = std::max(m, std::abs(int(pa[i]) - int(pb[i])));
            return m;
        };
        sony2fuji::Pipeline gpuV5, cpuV5;
        gpuV5.setGpuConfig(sony2fuji::GpuMode::Force);
        cpuV5.setGpuConfig(sony2fuji::GpuMode::Off);
        gpuV5.setRetainCachesAcrossExactRender(true);
        cpuV5.setRetainCachesAcrossExactRender(true);
        auto makeEdit = [](float wholeDz, const sony2fuji::LocalMaskStackOptions& masks,
                           sony2fuji::ExportColorSpace cs = sony2fuji::ExportColorSpace::sRGB) {
            sony2fuji::CanonicalEditState st;
            st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            st.atmosphere.dehaze = wholeDz;
            st.localMasks = masks;
            st.exportColorSpace = cs;
            return st;
        };
        sony2fuji::Pipeline::RenderExecutionOptions ro;
        ro.inputType = sony2fuji::RenderInputType::Buffer;
        ro.inputPixels = ordBytes.data(); ro.inputWidth = kW; ro.inputHeight = kH;
        ro.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        ro.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        ro.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        ro.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
        ro.sizeMode = sony2fuji::RenderSizeMode::Native;
        ro.intent = sony2fuji::RenderIntent::Final;

        // Zero whole + zero mask builds 0 analyses.
        sony2fuji::OwnedPixelBuffer zOut;
        checkPass(gpuV5.applyEditState(makeEdit(0.0f, {})) == sony2fuji::RenderStatus::Ok &&
                  gpuV5.renderWithOptions(ro, nullptr, &zOut) == sony2fuji::RenderStatus::Ok &&
                  gpuV5.dehazeAnalysisBuilds() == 0,
                  "BasicV5 zero whole+mask dehaze builds 0 analyses");

        for (float s : {-0.5f, -0.25f, 0.25f, 0.5f, 1.0f}) {
            sony2fuji::OwnedPixelBuffer gWhole, cWhole, gMask, cMask;
            checkPass(gpuV5.applyEditState(makeEdit(s, {})) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.applyEditState(makeEdit(s, {})) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.renderWithOptions(ro, nullptr, &gWhole) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.renderWithOptions(ro, nullptr, &cWhole) == sony2fuji::RenderStatus::Ok,
                      "BasicV5 whole dehaze CPU & Metal render");
            const int cpuGpuDn = maxBufDn(gWhole, cWhole);
            checkPass(cpuGpuDn <= 1, "BasicV5 whole dehaze CPU vs Metal <= 1 DN (s=" + std::to_string(s) +
                      ", maxDn=" + std::to_string(cpuGpuDn) + ")");
            checkPass(gpuV5.applyEditState(makeEdit(0.0f, makeFullMask(s))) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.applyEditState(makeEdit(0.0f, makeFullMask(s))) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.renderWithOptions(ro, nullptr, &gMask) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.renderWithOptions(ro, nullptr, &cMask) == sony2fuji::RenderStatus::Ok,
                      "BasicV5 100% mask dehaze CPU & Metal render");
            checkPass(maxBufDn(gMask, gWhole) <= 2 && maxBufDn(cMask, cWhole) <= 2 && maxBufDn(gMask, cMask) <= 1,
                      "BasicV5 100% mask matches whole dehaze <= 2 DN and CPU vs Metal <= 1 DN");
        }
        checkPass(gpuV5.dehazeAnalysisBuilds() == 1 && cpuV5.dehazeAnalysisBuilds() == 1,
                  "BasicV5 whole+mask dehaze slider drags reuse single analysis (gpu=" +
                  std::to_string(gpuV5.dehazeAnalysisBuilds()) + ", cpu=" + std::to_string(cpuV5.dehazeAnalysisBuilds()) + ")");

        // Gamut switch invalidates cache and stays CPU vs Metal <= 1 DN.
        for (sony2fuji::ExportColorSpace cs : {sony2fuji::ExportColorSpace::DisplayP3, sony2fuji::ExportColorSpace::AdobeRGB}) {
            sony2fuji::RenderParams rpG;
            rpG.inputType = sony2fuji::RenderInputType::Buffer;
            rpG.inputPixels = ordBytes.data(); rpG.inputWidth = kW; rpG.inputHeight = kH;
            rpG.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            rpG.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            rpG.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rpG.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
            rpG.sizeMode = sony2fuji::RenderSizeMode::Native;
            rpG.intent = sony2fuji::RenderIntent::Final;
            rpG.exportColorSpace = cs;
            rpG.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            rpG.atmosphere.dehaze = 0.6f;
            sony2fuji::OwnedPixelBuffer gG, cG;
            checkPass(gpuV5.applyEditState(makeEdit(0.6f, {}, cs)) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.applyEditState(makeEdit(0.6f, {}, cs)) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.process(rpG, &gG) == sony2fuji::RenderStatus::Ok &&
                      cpuV5.process(rpG, &cG) == sony2fuji::RenderStatus::Ok &&
                      maxBufDn(gG, cG) <= 1,
                      "BasicV5 wide-gamut dehaze CPU vs Metal <= 1 DN");
        }
        checkPass(gpuV5.dehazeAnalysisBuilds() == 3, "BasicV5 wide-gamut switches rebuild dehaze analysis");

        // RAW DNG 100% mask vs whole parity + CPU vs Metal parity across s = +/-0.25, +/-0.5, +1.0.
        {
            const auto dngU8 = (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
            const std::string dngPath(dngU8.begin(), dngU8.end());
            sony2fuji::Pipeline gpuRaw, cpuRaw;
            gpuRaw.setGpuConfig(sony2fuji::GpuMode::Force);
            cpuRaw.setGpuConfig(sony2fuji::GpuMode::Off);
            gpuRaw.setRetainCachesAcrossExactRender(true);
            cpuRaw.setRetainCachesAcrossExactRender(true);
            sony2fuji::Pipeline::RenderExecutionOptions rawRo;
            rawRo.inputType = sony2fuji::RenderInputType::Raw;
            rawRo.inputPath = dngPath;
            rawRo.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rawRo.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
            rawRo.sizeMode = sony2fuji::RenderSizeMode::Native;
            rawRo.intent = sony2fuji::RenderIntent::Final;
            for (float s : {-0.5f, -0.25f, 0.25f, 0.5f, 1.0f}) {
                sony2fuji::OwnedPixelBuffer gW, cW, gM, cM;
                checkPass(gpuRaw.applyEditState(makeEdit(s, {})) == sony2fuji::RenderStatus::Ok &&
                          cpuRaw.applyEditState(makeEdit(s, {})) == sony2fuji::RenderStatus::Ok &&
                          gpuRaw.renderWithOptions(rawRo, nullptr, &gW) == sony2fuji::RenderStatus::Ok &&
                          cpuRaw.renderWithOptions(rawRo, nullptr, &cW) == sony2fuji::RenderStatus::Ok &&
                          gpuRaw.applyEditState(makeEdit(0.0f, makeFullMask(s))) == sony2fuji::RenderStatus::Ok &&
                          cpuRaw.applyEditState(makeEdit(0.0f, makeFullMask(s))) == sony2fuji::RenderStatus::Ok &&
                          gpuRaw.renderWithOptions(rawRo, nullptr, &gM) == sony2fuji::RenderStatus::Ok &&
                          cpuRaw.renderWithOptions(rawRo, nullptr, &cM) == sony2fuji::RenderStatus::Ok,
                          "BasicV5 RAW dehaze whole & 100% mask CPU & Metal render");
                checkPass(maxBufDn(gW, cW) <= 1 && maxBufDn(gM, cM) <= 1 &&
                          maxBufDn(gM, gW) <= 2 && maxBufDn(cM, cW) <= 2,
                          "BasicV5 RAW 100% mask matches whole <= 2 DN and CPU vs Metal <= 1 DN");
            }
            checkPass(gpuRaw.dehazeAnalysisBuilds() == 1 && cpuRaw.dehazeAnalysisBuilds() == 1,
                      "BasicV5 RAW whole+mask dehaze drags reuse single analysis");
        }

        // Verify Metal airlight A vs CPU airlight A <= 0.004 directly via renderPhotoMetal + DehazeAnalysis sync.
        {
            sony2fuji::ImageData linImg(kW, kH);
            for (int i = 0; i < kW * kH; ++i) {
                linImg.pixels[i] = {
                    sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3] / 255.0f),
                    sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3 + 1] / 255.0f),
                    sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3 + 2] / 255.0f)};
            }
            sony2fuji::DehazeAnalysis gpuDa{};
            sony2fuji::RenderParams mp{};
            mp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
            mp.displayInput = true;
            mp.atmosphere.dehaze = 0.6f;
            mp.intent = sony2fuji::RenderIntent::Final;
            mp.dehazeCache = &gpuDa;
            sony2fuji::ImageData mOut;
            checkPass(PlatformPhotoRenderer{}.renderWithOutcome(linImg, sony2fuji::ColorSpace::sRGB, mp, kW, kH, 0, mOut).succeeded(),
                      "Metal BasicV5 dehaze airlight sync render");
            sony2fuji::ImageData encImg(kW, kH);
            for (int i = 0; i < kW * kH; ++i) {
                encImg.pixels[i] = {ordBytes[i * 3] / 255.0f, ordBytes[i * 3 + 1] / 255.0f, ordBytes[i * 3 + 2] / 255.0f};
            }
            const sony2fuji::DehazeAnalysis cpuDa = sony2fuji::buildDehazeAnalysis(
                encImg, 0, 0, sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
            const float airErr = std::max({std::abs(gpuDa.airlight.r - cpuDa.airlight.r),
                                           std::abs(gpuDa.airlight.g - cpuDa.airlight.g),
                                           std::abs(gpuDa.airlight.b - cpuDa.airlight.b)});
            checkPass(airErr <= 0.004f, "Metal BasicV5 airlight A matches CPU A within 0.004 (err=" + std::to_string(airErr) + ")");
        }

        // ROI preview parity on BasicV5 whole + 100% mask dehaze (Metal).
        {
            sony2fuji::Pipeline::RenderExecutionOptions roFull = ro;
            roFull.intent = sony2fuji::RenderIntent::Final;
            roFull.viewportRoi = {};
            sony2fuji::Pipeline::RenderExecutionOptions roRoi = ro;
            roRoi.intent = sony2fuji::RenderIntent::Preview;
            roRoi.viewportRoi = {true, 0.25, 0.25, 0.75, 0.75, 192};
            sony2fuji::OwnedPixelBuffer fullRef, roiWhole, roiMask;
            checkPass(gpuV5.applyEditState(makeEdit(0.55f, {})) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.renderWithOptions(roFull, nullptr, &fullRef) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.renderWithOptions(roRoi, nullptr, &roiWhole) == sony2fuji::RenderStatus::Ok,
                      "BasicV5 ROI whole dehaze render");
            checkPass(gpuV5.applyEditState(makeEdit(0.0f, makeFullMask(0.55f))) == sony2fuji::RenderStatus::Ok &&
                      gpuV5.renderWithOptions(roRoi, nullptr, &roiMask) == sony2fuji::RenderStatus::Ok,
                      "BasicV5 ROI 100% mask dehaze render");
            int maxRoiWhole = 0, maxRoiMask = 0;
            const auto* fPtr = static_cast<const unsigned char*>(fullRef.data);
            const auto* wPtr = static_cast<const unsigned char*>(roiWhole.data);
            const auto* mPtr = static_cast<const unsigned char*>(roiMask.data);
            for (int y = 0; y < roiWhole.height; ++y) {
                const int fy = y + kH / 4;
                for (int x = 0; x < roiWhole.width; ++x) {
                    const int fx = x + kW / 4;
                    for (int c = 0; c < 3; ++c) {
                        const int fv = fPtr[(size_t(fy) * kW + fx) * 4 + c];
                        maxRoiWhole = std::max(maxRoiWhole, std::abs(fv - int(wPtr[(size_t(y) * roiWhole.width + x) * 4 + c])));
                        maxRoiMask = std::max(maxRoiMask, std::abs(fv - int(mPtr[(size_t(y) * roiMask.width + x) * 4 + c])));
                    }
                }
            }
            checkPass(maxRoiWhole <= 1 && maxRoiMask <= 2,
                      "BasicV5 ROI whole/mask matches full frame (whole=" + std::to_string(maxRoiWhole) +
                      ", mask=" + std::to_string(maxRoiMask) + ")");
        }

        // 03b F3: Metal Preview downscale with ONLY BasicV5 mask dehaze or mask contrast must NOT earlyResize.
        {
            sony2fuji::ImageData srcImg(128, 96);
            std::fill(srcImg.pixels.begin(), srcImg.pixels.end(), sony2fuji::RGB{0.35f, 0.30f, 0.25f});
            for (bool isContrast : {false, true}) {
                PlatformPhotoRenderer mr;
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                sony2fuji::LocalMaskLayer l; l.id = "m"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                if (isContrast) l.adjustments.contrast = 0.5f; else l.adjustments.dehaze = 0.5f;
                rp.localMasks.layers = {l};
                sony2fuji::ImageData out;
                const bool ok = mr.renderWithOutcome(srcImg, sony2fuji::ColorSpace::sRGB, rp, 64, 48, 0, out).succeeded();
                const auto rep = mr.lastExecutionReport();
                checkPass(ok && rep.workWidth == 128u && rep.workHeight == 96u,
                    std::string("03b F3 Metal Preview downscale with BasicV5 mask ") +
                    (isContrast ? "contrast" : "dehaze") + " disables earlyResize (work=" +
                    std::to_string(rep.workWidth) + "x" + std::to_string(rep.workHeight) + ")");
            }
        }

        // 04-1: BasicV5 vibrance CPU vs Metal parity across sRGB, DisplayP3, AdobeRGB, and mask-contrast+vibrance split.
        {
            const int vw = 64, vh = 48;
            sony2fuji::ImageData vImg(vw, vh);
            for (int y = 0; y < vh; ++y) {
                for (int x = 0; x < vw; ++x) {
                    const float fx = float(x) / float(vw - 1), fy = float(y) / float(vh - 1);
                    vImg.at(x, y) = sony2fuji::RGB{
                        0.05f + 0.90f * fx,
                        0.05f + 0.85f * fy,
                        0.05f + 0.85f * (1.0f - 0.5f * (fx + fy))
                    };
                }
            }
            for (sony2fuji::ExportColorSpace ecs : {
                     sony2fuji::ExportColorSpace::sRGB,
                     sony2fuji::ExportColorSpace::DisplayP3,
                     sony2fuji::ExportColorSpace::AdobeRGB}) {
                for (float vib : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                    for (bool withMaskContrast : {false, true}) {
                        if (withMaskContrast && ecs != sony2fuji::ExportColorSpace::sRGB) continue;
                        PlatformPhotoRenderer mr;
                        sony2fuji::RenderParams rp{};
                        rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        rp.basicV3 = true; rp.displayInput = true;
                        rp.exportColorSpace = ecs;
                        rp.toneControls.vibrance = vib;
                        rp.intent = sony2fuji::RenderIntent::Final;
                        if (withMaskContrast) {
                            sony2fuji::LocalMaskLayer l; l.id = "mc"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                            l.adjustments.contrast = 0.4f;
                            rp.localMasks.layers = {l};
                        }
                        sony2fuji::ImageData gpuOut;
                        const bool okG = mr.renderWithOutcome(vImg, sony2fuji::ColorSpace::sRGB, rp, vw, vh, 0, gpuOut).succeeded();
                        const auto tg = sony2fuji::targetGamutFromExportColorSpace(ecs);
                        sony2fuji::ImageData cpuOut = vImg;
                        for (auto& px : cpuOut.pixels) {
                            const auto linTgt = (tg == sony2fuji::TargetGamut::sRGB) ? px
                                : sony2fuji::applyGamutMat3(px, sony2fuji::srgbToTargetMatrix(tg));
                            px = {sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.r)),
                                  sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.g)),
                                  sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, linTgt.b))};
                            if (withMaskContrast) px = sony2fuji::basicContrastV5Color(px, 0.4f, tg);
                            px = sony2fuji::basicVibranceV5(px, vib, tg);
                        }
                        const bool okC = true;
                        int maxDn = 0;
                        if (okG && okC && gpuOut.pixels.size() == cpuOut.pixels.size()) {
                            for (size_t i = 0; i < gpuOut.pixels.size(); ++i) {
                                auto q = [](float v) { return int(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                                maxDn = std::max(maxDn, std::abs(q(gpuOut.pixels[i].r) - q(cpuOut.pixels[i].r)));
                                maxDn = std::max(maxDn, std::abs(q(gpuOut.pixels[i].g) - q(cpuOut.pixels[i].g)));
                                maxDn = std::max(maxDn, std::abs(q(gpuOut.pixels[i].b) - q(cpuOut.pixels[i].b)));
                            }
                        }
                        checkPass(okG && okC && maxDn <= 1,
                            "04-1 BasicV5 vibrance CPU vs Metal ecs=" + std::to_string(int(ecs)) +
                            " vib=" + std::to_string(vib) + " maskC=" + std::to_string(int(withMaskContrast)) +
                            " maxDN=" + std::to_string(maxDn));
                    }
                }
            }
        }

        // 04-2: BasicV5 texture CPU vs Metal (sRGB/DisplayP3/AdobeRGB), 100% mask == whole (Ord + RAW),
        // non-s-multiple ROI parity, 1/2 & 1/4 preview scale invariance (<= 10%), and mask-texture earlyResize.
        {
            auto makeTexEdit = [](float wholeTex, const sony2fuji::LocalMaskStackOptions& masks) {
                sony2fuji::CanonicalEditState st;
                st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                st.atmosphere.texture = wholeTex;
                st.localMasks = masks;
                return st;
            };
            auto makeTexMask = [](float maskTex) {
                sony2fuji::LocalMaskStackOptions ms;
                sony2fuji::LocalMaskLayer l; l.id = "tmask"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                l.adjustments.texture = maskTex;
                ms.layers = {l};
                return ms;
            };
            for (float tv : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                sony2fuji::OwnedPixelBuffer gW, cW, gM, cM;
                checkPass(gpuV5.applyEditState(makeTexEdit(tv, {})) == sony2fuji::RenderStatus::Ok &&
                          cpuV5.applyEditState(makeTexEdit(tv, {})) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.renderWithOptions(ro, nullptr, &gW) == sony2fuji::RenderStatus::Ok &&
                          cpuV5.renderWithOptions(ro, nullptr, &cW) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.applyEditState(makeTexEdit(0.0f, makeTexMask(tv))) == sony2fuji::RenderStatus::Ok &&
                          cpuV5.applyEditState(makeTexEdit(0.0f, makeTexMask(tv))) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.renderWithOptions(ro, nullptr, &gM) == sony2fuji::RenderStatus::Ok &&
                          cpuV5.renderWithOptions(ro, nullptr, &cM) == sony2fuji::RenderStatus::Ok,
                          "04-2 BasicV5 Ord texture whole & 100% mask CPU & Metal render");
                const int dGC = maxBufDn(gW, cW), dMGC = maxBufDn(gM, cM), dMGW = maxBufDn(gM, gW), dMCW = maxBufDn(cM, cW);
                checkPass(dGC <= 1 && dMGC <= 1 && dMGW <= 2 && dMCW <= 2,
                    "04-2 BasicV5 Ord texture t=" + std::to_string(tv) + " cpuVsMetal=" + std::to_string(dGC) +
                    " maskCpuVsMetal=" + std::to_string(dMGC) + " maskVsWholeG=" + std::to_string(dMGW) +
                    " maskVsWholeC=" + std::to_string(dMCW));
            }
            // Wide gamut CPU vs Metal parity on DisplayP3 and AdobeRGB.
            for (sony2fuji::ExportColorSpace ecs : {sony2fuji::ExportColorSpace::DisplayP3, sony2fuji::ExportColorSpace::AdobeRGB}) {
                sony2fuji::ImageData linImg(kW, kH);
                for (int i = 0; i < kW * kH; ++i) {
                    linImg.pixels[i] = {
                        sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3] / 255.0f),
                        sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3 + 1] / 255.0f),
                        sony2fuji::decodeSrgbWorkingTrc(ordBytes[i * 3 + 2] / 255.0f)};
                }
                sony2fuji::RenderParams mp{};
                mp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                mp.basicV3 = true; mp.displayInput = true;
                mp.exportColorSpace = ecs;
                mp.atmosphere.texture = 0.75f;
                mp.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::ImageData gOut;
                const bool okG = PlatformPhotoRenderer{}.renderWithOutcome(linImg, sony2fuji::ColorSpace::sRGB, mp, kW, kH, 0, gOut).succeeded();
                const auto tg = sony2fuji::targetGamutFromExportColorSpace(ecs);
                sony2fuji::ImageData cOut = linImg;
                for (auto& px : cOut.pixels) {
                    const auto lt = sony2fuji::applyGamutMat3(px, sony2fuji::srgbToTargetMatrix(tg));
                    px = {sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.r)),
                          sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.g)),
                          sony2fuji::encodeSrgbWorkingTrc(std::max(0.0f, lt.b))};
                }
                sony2fuji::applyTextureV5(cOut, 0.75f, kW, kH, {}, tg, nullptr);
                int maxDn = 0;
                for (size_t i = 0; okG && i < gOut.pixels.size(); ++i) {
                    auto q = [](float v) { return int(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                    maxDn = std::max({maxDn, std::abs(q(gOut.pixels[i].r) - q(cOut.pixels[i].r)),
                                      std::abs(q(gOut.pixels[i].g) - q(cOut.pixels[i].g)),
                                      std::abs(q(gOut.pixels[i].b) - q(cOut.pixels[i].b))});
                }
                checkPass(okG && maxDn <= 1, "04-2 BasicV5 texture wide-gamut CPU vs Metal ecs=" +
                    std::to_string(int(ecs)) + " maxDN=" + std::to_string(maxDn));
            }
            // RAW (bayer-demosaic.dng) whole & 100% mask texture CPU vs Metal.
            {
                const auto dngU8 = (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
                const std::string dngPath(dngU8.begin(), dngU8.end());
                if (std::filesystem::exists(dngPath)) {
                    sony2fuji::Pipeline gpuRaw, cpuRaw;
                    gpuRaw.setGpuConfig(sony2fuji::GpuMode::Force);
                    cpuRaw.setGpuConfig(sony2fuji::GpuMode::Off);
                    sony2fuji::Pipeline::RenderExecutionOptions rawRo;
                    rawRo.inputType = sony2fuji::RenderInputType::Raw;
                    rawRo.inputPath = dngPath;
                    rawRo.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                    rawRo.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
                    rawRo.sizeMode = sony2fuji::RenderSizeMode::Native;
                    rawRo.intent = sony2fuji::RenderIntent::Final;
                    for (float tv : {-0.5f, 0.5f, 1.0f}) {
                        sony2fuji::OwnedPixelBuffer gW, cW, gM, cM;
                        checkPass(gpuRaw.applyEditState(makeTexEdit(tv, {})) == sony2fuji::RenderStatus::Ok &&
                                  cpuRaw.applyEditState(makeTexEdit(tv, {})) == sony2fuji::RenderStatus::Ok &&
                                  gpuRaw.renderWithOptions(rawRo, nullptr, &gW) == sony2fuji::RenderStatus::Ok &&
                                  cpuRaw.renderWithOptions(rawRo, nullptr, &cW) == sony2fuji::RenderStatus::Ok &&
                                  gpuRaw.applyEditState(makeTexEdit(0.0f, makeTexMask(tv))) == sony2fuji::RenderStatus::Ok &&
                                  cpuRaw.applyEditState(makeTexEdit(0.0f, makeTexMask(tv))) == sony2fuji::RenderStatus::Ok &&
                                  gpuRaw.renderWithOptions(rawRo, nullptr, &gM) == sony2fuji::RenderStatus::Ok &&
                                  cpuRaw.renderWithOptions(rawRo, nullptr, &cM) == sony2fuji::RenderStatus::Ok,
                                  "04-2 BasicV5 RAW texture render");
                        checkPass(maxBufDn(gW, cW) <= 1 && maxBufDn(gM, cM) <= 1 && maxBufDn(gM, gW) <= 2 && maxBufDn(cM, cW) <= 2,
                                  "04-2 BasicV5 RAW texture parity t=" + std::to_string(tv));
                    }
                }
            }
            // Non-s-multiple ROI Metal parity (origin ~ 29/192, 41/192 -> non-multiple of s=4).
            {
                sony2fuji::Pipeline::RenderExecutionOptions roFull = ro;
                roFull.intent = sony2fuji::RenderIntent::Final; roFull.viewportRoi = {};
                sony2fuji::Pipeline::RenderExecutionOptions roRoi = ro;
                roRoi.intent = sony2fuji::RenderIntent::Preview;
                roRoi.viewportRoi = {true, 29.0 / kW, 41.0 / kH, 149.0 / kW, 121.0 / kH, 120};
                sony2fuji::OwnedPixelBuffer fullRef, roiWhole, roiMask;
                checkPass(gpuV5.applyEditState(makeTexEdit(0.8f, {})) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.renderWithOptions(roFull, nullptr, &fullRef) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.renderWithOptions(roRoi, nullptr, &roiWhole) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.applyEditState(makeTexEdit(0.0f, makeTexMask(0.8f))) == sony2fuji::RenderStatus::Ok &&
                          gpuV5.renderWithOptions(roRoi, nullptr, &roiMask) == sony2fuji::RenderStatus::Ok &&
                          roiWhole.width > 0 && roiWhole.height > 0 && roiMask.width == roiWhole.width && roiMask.height == roiWhole.height,
                          "04-2 BasicV5 non-s-multiple ROI texture render");
                int maxRW = 0, maxRM = 0;
                const auto* fPtr = static_cast<const unsigned char*>(fullRef.data);
                const auto* wPtr = static_cast<const unsigned char*>(roiWhole.data);
                const auto* mPtr = static_cast<const unsigned char*>(roiMask.data);
                for (int y = 0; y < roiWhole.height; ++y) {
                    const int fy = y + 41;
                    for (int x = 0; x < roiWhole.width; ++x) {
                        const int fx = x + 29;
                        for (int c = 0; c < 3; ++c) {
                            const int fv = fPtr[(size_t(fy) * kW + fx) * 4 + c];
                            maxRW = std::max(maxRW, std::abs(fv - int(wPtr[(size_t(y) * roiWhole.width + x) * 4 + c])));
                            maxRM = std::max(maxRM, std::abs(fv - int(mPtr[(size_t(y) * roiMask.width + x) * 4 + c])));
                        }
                    }
                }
                checkPass(maxRW <= 1 && maxRM <= 2, "04-2 BasicV5 non-s-multiple ROI whole=" +
                    std::to_string(maxRW) + " mask=" + std::to_string(maxRM));
            }
            // Scale invariance (1/2 & 1/4 Preview vs full-res downscaled) <= 10%.
            {
                const int sW = 2400, sH = 256;
                std::vector<uint8_t> sBytes(size_t(sW) * sH * 3);
                for (int y = 0; y < sH; ++y)
                    for (int x = 0; x < sW; ++x) {
                        const float v = std::clamp(0.45f + 0.16f * std::sin(2.0f * 3.14159265f * float(x) / 48.0f), 0.0f, 1.0f);
                        const uint8_t u8 = static_cast<uint8_t>(std::lround(v * 255.0f));
                        const size_t i = (size_t(y) * sW + x) * 3;
                        sBytes[i] = u8; sBytes[i + 1] = u8; sBytes[i + 2] = u8;
                    }
                auto renderScale = [&](int longEdge, float tex) {
                    sony2fuji::Pipeline pl;
                    pl.setGpuConfig(sony2fuji::GpuMode::Force);
                    sony2fuji::CanonicalEditState st;
                    st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    st.atmosphere.texture = tex;
                    pl.applyEditState(st);
                    sony2fuji::Pipeline::RenderExecutionOptions opt;
                    opt.inputType = sony2fuji::RenderInputType::Buffer;
                    opt.inputPixels = sBytes.data(); opt.inputWidth = sW; opt.inputHeight = sH;
                    opt.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
                    opt.inputColorSpace = sony2fuji::ColorSpace::sRGB;
                    opt.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                    opt.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
                    opt.intent = (longEdge > 0) ? sony2fuji::RenderIntent::Preview : sony2fuji::RenderIntent::Final;
                    opt.viewportPreview = (longEdge > 0);
                    opt.sizeMode = (longEdge > 0) ? sony2fuji::RenderSizeMode::FitLongEdge : sony2fuji::RenderSizeMode::Native;
                    opt.previewLongEdge = longEdge;
                    sony2fuji::OwnedPixelBuffer out;
                    pl.renderWithOptions(opt, nullptr, &out);
                    return out;
                };
                auto rowStd = [](const sony2fuji::OwnedPixelBuffer& b) {
                    const auto* p = static_cast<const uint8_t*>(b.data);
                    const int y0 = b.height / 4, y1 = 3 * b.height / 4, x0 = b.width / 8, x1 = 7 * b.width / 8;
                    double sum = 0, sum2 = 0; size_t n = 0;
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x) {
                            const double v = p[(size_t(y) * b.width + x) * 4] / 255.0;
                            sum += v; sum2 += v * v; ++n;
                        }
                    const double m = sum / n;
                    return std::sqrt(std::max(0.0, sum2 / n - m * m));
                };
                auto dsBuf = [](const sony2fuji::OwnedPixelBuffer& src, int f) {
                    sony2fuji::OwnedPixelBuffer d;
                    d.width = src.width / f; d.height = src.height / f;
                    d.sizeBytes = size_t(d.width) * d.height * 4;
                    d.data = static_cast<uint8_t*>(std::malloc(d.sizeBytes));
                    const auto* s = static_cast<const uint8_t*>(src.data);
                    auto* o = static_cast<uint8_t*>(d.data);
                    for (int y = 0; y < d.height; ++y)
                        for (int x = 0; x < d.width; ++x)
                            for (int c = 0; c < 4; ++c) {
                                int acc = 0;
                                for (int dy = 0; dy < f; ++dy)
                                    for (int dx = 0; dx < f; ++dx)
                                        acc += s[(size_t(y * f + dy) * src.width + (x * f + dx)) * 4 + c];
                                o[(size_t(y) * d.width + x) * 4 + c] = static_cast<uint8_t>(acc / (f * f));
                            }
                    return d;
                };
                const auto fullBase = renderScale(0, 0.0f), fullTex = renderScale(0, 0.8f);
                for (int factor : {2, 4}) {
                    const auto refBase = dsBuf(fullBase, factor), refTex = dsBuf(fullTex, factor);
                    const auto prevBase = renderScale(sW / factor, 0.0f), prevTex = renderScale(sW / factor, 0.8f);
                    const double gainRef = (rowStd(refTex) - rowStd(refBase)) / std::max(1e-6, rowStd(refBase));
                    const double gainPrev = (rowStd(prevTex) - rowStd(prevBase)) / std::max(1e-6, rowStd(prevBase));
                    const double relErr = std::abs(gainPrev - gainRef) / std::max(1e-6, std::abs(gainRef));
                    checkPass(relErr <= 0.10, "04-2 BasicV5 texture scale invariance 1/" + std::to_string(factor) +
                        " gainRef=" + std::to_string(gainRef) + " gainPrev=" + std::to_string(gainPrev) +
                        " relErr=" + std::to_string(relErr * 100.0) + "%");
                }
            }
            // Metal Preview downscale with mask-texture-only disables earlyResize.
            {
                sony2fuji::ImageData srcImg(128, 96);
                std::fill(srcImg.pixels.begin(), srcImg.pixels.end(), sony2fuji::RGB{0.35f, 0.30f, 0.25f});
                PlatformPhotoRenderer mr;
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                rp.localMasks = makeTexMask(0.5f);
                sony2fuji::ImageData out;
                const bool ok = mr.renderWithOutcome(srcImg, sony2fuji::ColorSpace::sRGB, rp, 64, 48, 0, out).succeeded();
                const auto rep = mr.lastExecutionReport();
                checkPass(ok && rep.workWidth == 128u && rep.workHeight == 96u,
                    "04-2 Metal Preview downscale mask-texture-only disables earlyResize");
            }
            // 04b F1 GPU (Metal): sequentially vary exposure, contrast, saturation, clarity, dehaze,
            // mask exposure, mask selection, crop (geometry + viewportRoi), and exportColorSpace -> each matches fresh <= 1 DN.
            {
                sony2fuji::Pipeline persistent;
                persistent.setGpuConfig(sony2fuji::GpuMode::Force);
                auto roPrev = ro;
                roPrev.intent = sony2fuji::RenderIntent::Preview;
                roPrev.viewportRoi = {};

                sony2fuji::CanonicalEditState st{};
                st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                st.atmosphere.texture = 0.8f;

                auto verifyStep = [&](const char* label, const sony2fuji::Pipeline::RenderExecutionOptions& opt) {
                    sony2fuji::Pipeline fresh;
                    fresh.setGpuConfig(sony2fuji::GpuMode::Force);
                    sony2fuji::OwnedPixelBuffer bPers, bFresh;
                    const bool ok = persistent.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                    persistent.renderWithOptions(opt, nullptr, &bPers) == sony2fuji::RenderStatus::Ok &&
                                    fresh.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                    fresh.renderWithOptions(opt, nullptr, &bFresh) == sony2fuji::RenderStatus::Ok;
                    const int dn = ok ? maxBufDn(bPers, bFresh) : 999;
                    checkPass(ok && dn <= 1, std::string("04b F1 Metal ") + label + " maxDn=" + std::to_string(dn));
                };

                verifyStep("base", roPrev);
                st.exposureEv = 0.7f; verifyStep("exposure", roPrev);
                st.contrast = 1.35f; verifyStep("contrast", roPrev);
                st.saturation = 1.35f; verifyStep("saturation", roPrev);
                st.atmosphere.clarity = 0.6f; verifyStep("clarity", roPrev);
                st.atmosphere.dehaze = 0.5f; verifyStep("dehaze", roPrev);
                sony2fuji::LocalMaskLayer ml; ml.id = "m1"; ml.enabled = true; ml.amount = 100.0f;
                sony2fuji::MaskComponent mc; mc.id = "c1"; mc.kind = sony2fuji::MaskComponentKind::RadialGradient;
                mc.radial = {{0.30f, 0.40f}, 0.20f, 0.25f, 0.0f, 20.0f, 50.0f};
                ml.components = {mc}; ml.adjustments.exposureEv = 0.8f;
                st.localMasks.layers = {ml}; verifyStep("mask_exposure", roPrev);
                st.localMasks.layers[0].components[0].radial.center = {0.70f, 0.60f}; verifyStep("mask_selection", roPrev);
                st.geometry.crop_x = 0.10f; st.geometry.crop_y = 0.10f;
                st.geometry.crop_width = 0.75f; st.geometry.crop_height = 0.75f; verifyStep("crop_geometry", roPrev);
                st.geometry = {};
                auto roCrop = roPrev; roCrop.viewportRoi = {true, 0.15, 0.15, 0.80, 0.80, 192}; verifyStep("crop_roi", roCrop);
                st.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3; verifyStep("export_p3", roPrev);
                st.exportColorSpace = sony2fuji::ExportColorSpace::AdobeRGB; verifyStep("export_adobergb", roPrev);
            }
            // 04b F2 GPU (Metal): whole-texture drag alone, mask-texture drag alone, and mask-texture drag with clarity != 0
            // build texV5Field exactly ONCE across two consecutive Preview frames (both Ordinary and RAW).
            {
                const auto dngU8 = (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
                const std::string dngPath(dngU8.begin(), dngU8.end());
                sony2fuji::Pipeline::RenderExecutionOptions roOrd = ro;
                roOrd.intent = sony2fuji::RenderIntent::Preview;
                roOrd.viewportRoi = {};
                sony2fuji::Pipeline::RenderExecutionOptions roRaw{};
                roRaw.inputType = sony2fuji::RenderInputType::Raw;
                roRaw.inputPath = dngPath;
                roRaw.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                roRaw.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
                roRaw.sizeMode = sony2fuji::RenderSizeMode::Native;
                roRaw.intent = sony2fuji::RenderIntent::Preview;

                auto runF2Suite = [&](const char* kind, const sony2fuji::Pipeline::RenderExecutionOptions& opt) {
                    // 1) Whole texture drag alone
                    {
                        sony2fuji::Pipeline p; p.setGpuConfig(sony2fuji::GpuMode::Force);
                        sony2fuji::OwnedPixelBuffer b1, b2;
                        checkPass(p.applyEditState(makeTexEdit(0.4f, {})) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b1) == sony2fuji::RenderStatus::Ok &&
                                  p.applyEditState(makeTexEdit(0.8f, {})) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b2) == sony2fuji::RenderStatus::Ok &&
                                  p.textureV5FieldBuilds() == 1 && maxBufDn(b1, b2) > 0,
                            std::string("04b F2 Metal ") + kind + " whole-texture drag builds=" + std::to_string(p.textureV5FieldBuilds()));
                    }
                    // 2) Mask texture drag alone
                    {
                        sony2fuji::Pipeline p; p.setGpuConfig(sony2fuji::GpuMode::Force);
                        sony2fuji::OwnedPixelBuffer b1, b2;
                        checkPass(p.applyEditState(makeTexEdit(0.0f, makeTexMask(0.4f))) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b1) == sony2fuji::RenderStatus::Ok &&
                                  p.applyEditState(makeTexEdit(0.0f, makeTexMask(0.8f))) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b2) == sony2fuji::RenderStatus::Ok &&
                                  p.textureV5FieldBuilds() == 1 && maxBufDn(b1, b2) > 0,
                            std::string("04b F2 Metal ") + kind + " mask-texture drag builds=" + std::to_string(p.textureV5FieldBuilds()));
                    }
                    // 3) Mask texture drag with clarity != 0
                    {
                        sony2fuji::Pipeline p; p.setGpuConfig(sony2fuji::GpuMode::Force);
                        auto st1 = makeTexEdit(0.0f, makeTexMask(0.4f)); st1.atmosphere.clarity = 0.5f;
                        auto st2 = makeTexEdit(0.0f, makeTexMask(0.8f)); st2.atmosphere.clarity = 0.5f;
                        sony2fuji::OwnedPixelBuffer b1, b2;
                        checkPass(p.applyEditState(st1) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b1) == sony2fuji::RenderStatus::Ok &&
                                  p.applyEditState(st2) == sony2fuji::RenderStatus::Ok &&
                                  p.renderWithOptions(opt, nullptr, &b2) == sony2fuji::RenderStatus::Ok &&
                                  p.textureV5FieldBuilds() == 1 && p.clarityFieldBuilds() == 1 && maxBufDn(b1, b2) > 0,
                            std::string("04b F2 Metal ") + kind + " clarity+mask-texture drag texBuilds=" +
                            std::to_string(p.textureV5FieldBuilds()) + " clarityBuilds=" + std::to_string(p.clarityFieldBuilds()));
                    }
                };
                runF2Suite("Ordinary", roOrd);
                runF2Suite("RAW", roRaw);
            }
            // 05/0.5 Metal: same heap address with modified precomputedDehaze/precomputedClarity content must invalidate
            // clarityKey / texKey; zero fingerprint must disable caching for that frame.
            {
                const int w = 128, h = 96;
                sony2fuji::ImageData src(w, h);
                sony2fuji::ImageData alt(w, h);
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < w; ++x) {
                        const float u = static_cast<float>(x) / static_cast<float>(w - 1);
                        const float v = static_cast<float>(y) / static_cast<float>(h - 1);
                        src.pixels[size_t(y) * w + x] = sony2fuji::RGB(0.25f + 0.5f * u, 0.2f + 0.4f * v, 0.35f + 0.3f * u * v);
                        alt.pixels[size_t(y) * w + x] = sony2fuji::RGB(0.75f - 0.5f * u, 0.65f - 0.4f * v, 0.15f + 0.6f * v);
                    }
                }
                PlatformPhotoRenderer r;
                auto preDehaze = std::make_shared<sony2fuji::DehazeAnalysis>(
                    sony2fuji::buildDehazeAnalysis(src, w, h, sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB));
                auto preClarity = std::make_shared<sony2fuji::ClarityField>(
                    sony2fuji::buildClarityField(src, w, h, sony2fuji::ProcessingVersion::BasicV5));
                sony2fuji::RenderParams rp{};
                rp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                rp.basicV3 = true; rp.displayInput = true;
                rp.intent = sony2fuji::RenderIntent::Preview;
                rp.atmosphere.dehaze = 0.6f;
                rp.atmosphere.clarity = 0.5f;
                rp.atmosphere.texture = 0.6f;
                rp.precomputedDehaze = preDehaze;
                rp.precomputedClarity = preClarity;
                sony2fuji::ImageData o1, o2, oRef;
                const void* const dehazeAddr = preDehaze.get();
                const void* const clarityAddr = preClarity.get();
                checkPass(r.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, w, h, 777u, o1).succeeded() && r.textureV5FieldBuilds() == 1,
                    "05/0.5 Metal precomputed initial build");
                // In-place overwrite at the exact same heap addresses with updated content, fingerprint, and builds.
                *preDehaze = sony2fuji::buildDehazeAnalysis(alt, w, h, sony2fuji::ProcessingVersion::BasicV5, sony2fuji::TargetGamut::sRGB);
                preDehaze->builds = 2;
                *preClarity = sony2fuji::buildClarityField(alt, w, h, sony2fuji::ProcessingVersion::BasicV5);
                preClarity->builds = 2;
                checkPass(preDehaze.get() == dehazeAddr && preClarity.get() == clarityAddr, "05/0.5 Metal same heap address");
                checkPass(r.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, w, h, 777u, o2).succeeded() && r.textureV5FieldBuilds() == 2,
                    "05/0.5 Metal same-address content change must rebuild texV5Field");
                PlatformPhotoRenderer fresh;
                checkPass(fresh.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, w, h, 777u, oRef).succeeded(), "05/0.5 Metal fresh ref");
                float maxErr = 0.0f;
                for (size_t i = 0; i < o2.pixels.size(); ++i) {
                    maxErr = std::max(maxErr, std::abs(o2.pixels[i].r - oRef.pixels[i].r));
                    maxErr = std::max(maxErr, std::abs(o2.pixels[i].g - oRef.pixels[i].g));
                    maxErr = std::max(maxErr, std::abs(o2.pixels[i].b - oRef.pixels[i].b));
                }
                checkPass(maxErr < 1e-4f, "05/0.5 Metal same-address rebuild matches fresh renderer (err=" + std::to_string(maxErr) + ")");
                // Zero fingerprint disables cache for that frame (two identical frames both rebuild).
                preClarity->fingerprint = 0;
                sony2fuji::ImageData o3, o4;
                checkPass(r.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, w, h, 777u, o3).succeeded() &&
                          r.renderWithOutcome(src, sony2fuji::ColorSpace::sRGB, rp, w, h, 777u, o4).succeeded() &&
                          r.textureV5FieldBuilds() == 4,
                    "05/0.5 Metal zero precomputedClarity fingerprint must disable cache (builds=" + std::to_string(r.textureV5FieldBuilds()) + ")");
            }
            // 07 BasicV5 clarity: Ordinary (>384) & RAW, sRGB & DisplayP3, ±0.5/±1.0,
            // Resident/Banded/ROI, 100% mask == whole, whole+mask, 2-layer stacked masks (incl. ColorRange Stage 6 weight),
            // cache hit/invalidation, and v3/v4 halo & bit-exact parity.
            {
                const auto dngU8 = (std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng").u8string();
                const std::string dngPath(dngU8.begin(), dngU8.end());
                const int cw = 480, ch = 360;
                std::vector<uint8_t> ordRgb(size_t(cw) * ch * 3u);
                for (int y = 0; y < ch; ++y) {
                    for (int x = 0; x < cw; ++x) {
                        float r = 0.45f, g = 0.45f, b = 0.45f;
                        if (y < 120) {
                            const int per = (x < 240) ? 10 : 28;
                            r = g = b = ((x % per) < (per / 2)) ? 0.75f : 0.22f;
                        } else if (y < 240) {
                            r = (x < 240) ? 0.12f : 0.88f;
                            g = (x < 240) ? 0.18f : 0.78f;
                            b = (x < 240) ? 0.25f : 0.30f;
                        } else {
                            const float u = float(x) / float(cw - 1);
                            r = (x < 80) ? 0.0f : (x > 400 ? 1.0f : (0.15f + 0.75f * u));
                            g = (x < 80) ? 0.0f : (x > 400 ? 1.0f : (0.30f + 0.50f * u));
                            b = (x < 80) ? 0.0f : (x > 400 ? 1.0f : (0.85f - 0.65f * u));
                        }
                        const size_t i = (size_t(y) * cw + x) * 3u;
                        ordRgb[i] = uint8_t(std::lround(r * 255.0f));
                        ordRgb[i + 1u] = uint8_t(std::lround(g * 255.0f));
                        ordRgb[i + 2u] = uint8_t(std::lround(b * 255.0f));
                    }
                }
                sony2fuji::Pipeline::RenderExecutionOptions roOrd07{};
                roOrd07.inputType = sony2fuji::RenderInputType::Buffer;
                roOrd07.inputPixels = ordRgb.data();
                roOrd07.inputWidth = cw;
                roOrd07.inputHeight = ch;
                roOrd07.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
                roOrd07.inputColorSpace = sony2fuji::ColorSpace::sRGB;
                roOrd07.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                roOrd07.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
                roOrd07.sizeMode = sony2fuji::RenderSizeMode::Native;
                roOrd07.intent = sony2fuji::RenderIntent::Final;
                sony2fuji::Pipeline::RenderExecutionOptions roRaw07{};
                roRaw07.inputType = sony2fuji::RenderInputType::Raw;
                roRaw07.inputPath = dngPath;
                roRaw07.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                roRaw07.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
                roRaw07.sizeMode = sony2fuji::RenderSizeMode::Native;
                roRaw07.intent = sony2fuji::RenderIntent::Final;

                auto makeClarityMask = [](float cl) {
                    sony2fuji::LocalMaskStackOptions lm;
                    sony2fuji::LocalMaskLayer l; l.id = "fullCl"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
                    l.adjustments.clarity = cl;
                    lm.layers.push_back(l);
                    return lm;
                };
                // Halo check: BasicV5 clarity-only mask has 0 halo, FrontEndV4 has >0 halo.
                {
                    const auto clM = makeClarityMask(0.8f);
                    const int hV5 = sony2fuji::computeLocalMaskRoiHalo(clM, 1000, 1000, true);
                    const int hV4 = sony2fuji::computeLocalMaskRoiHalo(clM, 1000, 1000, false);
                    checkPass(hV5 == 0 && hV4 > 0, "07 BasicV5 clarity mask halo=0 vs v4 halo=" + std::to_string(hV4));
                }
                auto renderCpuGpu = [&](const sony2fuji::CanonicalEditState& st, const sony2fuji::Pipeline::RenderExecutionOptions& opt,
                                        sony2fuji::OwnedPixelBuffer& outC, sony2fuji::OwnedPixelBuffer& outG) {
                    sony2fuji::Pipeline pc, pg;
                    pc.setGpuConfig(sony2fuji::GpuMode::Off);
                    pg.setGpuConfig(sony2fuji::GpuMode::Force);
                    return pc.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                           pc.renderWithOptions(opt, nullptr, &outC) == sony2fuji::RenderStatus::Ok &&
                           pg.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                           pg.renderWithOptions(opt, nullptr, &outG) == sony2fuji::RenderStatus::Ok;
                };
                // Whole & 100% mask parity (Ordinary & RAW × sRGB & DisplayP3 × ±0.5, ±1.0)
                for (bool isRaw : {false, true}) {
                    const auto& opt = isRaw ? roRaw07 : roOrd07;
                    for (auto ecs : {sony2fuji::ExportColorSpace::sRGB, sony2fuji::ExportColorSpace::DisplayP3}) {
                        for (float amt : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                            sony2fuji::CanonicalEditState sw{}, sm{};
                            sw.processingVersion = sm.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            sw.exportColorSpace = sm.exportColorSpace = ecs;
                            sw.atmosphere.clarity = amt;
                            sm.localMasks = makeClarityMask(amt);
                            sony2fuji::OwnedPixelBuffer wc, wg, mc, mg;
                            const bool okW = renderCpuGpu(sw, opt, wc, wg);
                            const bool okM = renderCpuGpu(sm, opt, mc, mg);
                            const int dW = okW ? maxBufDn(wc, wg) : 999;
                            const int dM = okM ? maxBufDn(mc, mg) : 999;
                            const int dMWC = (okW && okM) ? maxBufDn(wc, mc) : 999;
                            const int dMWG = (okW && okM) ? maxBufDn(wg, mg) : 999;
                            checkPass(okW && okM && dW <= 1 && dM <= 1 && dMWC <= 1 && dMWG <= 1,
                                std::string("07 Metal ") + (isRaw ? "RAW" : "Ord") + " ecs=" + std::to_string(int(ecs)) +
                                " cl=" + std::to_string(amt) + " dW=" + std::to_string(dW) + " dM=" + std::to_string(dM) +
                                " mVsWC=" + std::to_string(dMWC) + " mVsWG=" + std::to_string(dMWG));
                        }
                    }
                }
                // Whole + mask simultaneously, 2 stacked masks (ColorRange Stage 6 sat=-1 + Stage 8 clarity=+0.8 + Radial clarity=-0.6),
                // across Resident, Banded (simulated small VRAM), and ROI Preview tile.
                {
                    sony2fuji::CanonicalEditState st{};
                    st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    st.atmosphere.clarity = 0.5f;
                    sony2fuji::LocalMaskLayer l1; l1.id = "cr"; l1.enabled = true; l1.amount = 100.0f;
                    sony2fuji::MaskComponent c1; c1.id = "c1"; c1.kind = sony2fuji::MaskComponentKind::ColorRange;
                    c1.colorRange = {205.0f, 0.55f, 0.50f, 65.0f, 50.0f, 50.0f, 50.0f};
                    l1.components = {c1}; l1.adjustments.saturation = -1.0f; l1.adjustments.clarity = 0.8f;
                    sony2fuji::LocalMaskLayer l2; l2.id = "rad"; l2.enabled = true; l2.amount = 100.0f;
                    sony2fuji::MaskComponent c2; c2.id = "c2"; c2.kind = sony2fuji::MaskComponentKind::RadialGradient;
                    c2.radial = {{0.5f, 0.5f}, 0.35f, 0.35f, 0.0f, 30.0f, 50.0f};
                    l2.components = {c2}; l2.adjustments.clarity = -0.6f;
                    st.localMasks.layers = {l1, l2};
                    sony2fuji::OwnedPixelBuffer bc, bg, bgBand;
                    const bool okRes = renderCpuGpu(st, roOrd07, bc, bg);
                    const int dRes = okRes ? maxBufDn(bc, bg) : 999;
                    setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16384", 1);
                    sony2fuji::Pipeline pBand; pBand.setGpuConfig(sony2fuji::GpuMode::Force);
                    const bool okBand = pBand.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                        pBand.renderWithOptions(roOrd07, nullptr, &bgBand) == sony2fuji::RenderStatus::Ok;
                    unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
                    const int dBand = okBand ? maxBufDn(bc, bgBand) : 999;
                    auto roRoi = roOrd07;
                    roRoi.intent = sony2fuji::RenderIntent::Preview;
                    roRoi.viewportRoi = {true, 0.15, 0.20, 0.70, 0.65, 256};
                    sony2fuji::OwnedPixelBuffer rc, rg;
                    const bool okRoi = renderCpuGpu(st, roRoi, rc, rg);
                    const int dRoi = okRoi ? maxBufDn(rc, rg) : 999;
                    checkPass(okRes && okBand && okRoi && dRes <= 1 && dBand <= 1 && dRoi <= 1,
                        "07 Metal whole+2-layer masks dRes=" + std::to_string(dRes) +
                        " dBand=" + std::to_string(dBand) + " dRoi=" + std::to_string(dRoi));
                }
                // Metal cache hit on clarity drag (builds == 1) and rebuild on exposure / gamut / version change.
                {
                    sony2fuji::Pipeline p; p.setGpuConfig(sony2fuji::GpuMode::Force);
                    auto optPrev = roOrd07; optPrev.intent = sony2fuji::RenderIntent::Preview;
                    sony2fuji::CanonicalEditState st{};
                    st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    st.atmosphere.clarity = 0.4f;
                    sony2fuji::OwnedPixelBuffer b1, b2, b3, b4, b5, bRef;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b1) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1,
                        "07 Metal clarity cache initial build=1");
                    st.atmosphere.clarity = 0.85f;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b2) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && maxBufDn(b1, b2) > 0,
                        "07 Metal clarity drag hits cache (builds=" + std::to_string(p.clarityFieldBuilds()) + ")");
                    st.atmosphere.clarity = -0.6f;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b3) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && maxBufDn(b2, b3) > 0,
                        "07 Metal clarity neg drag hits cache (builds=" + std::to_string(p.clarityFieldBuilds()) + ")");
                    st.exposureEv = 0.6f;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b4) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 2,
                        "07 Metal exposure change rebuilds clarity field (builds=" + std::to_string(p.clarityFieldBuilds()) + ")");
                    // Final DisplayP3 gamut change rebuilds and matches fresh.
                    st.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3;
                    sony2fuji::Pipeline pFresh; pFresh.setGpuConfig(sony2fuji::GpuMode::Force);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(roOrd07, nullptr, &b5) == sony2fuji::RenderStatus::Ok &&
                              pFresh.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              pFresh.renderWithOptions(roOrd07, nullptr, &bRef) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 3 && maxBufDn(b5, bRef) == 0,
                        "07 Metal gamut change rebuilds clarity field and matches fresh (builds=" +
                        std::to_string(p.clarityFieldBuilds()) + ")");
                    // Version change v5 -> v4 resets/rebuilds and matches fresh v4 bit-exact.
                    st.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
                    sony2fuji::Pipeline pFreshV4; pFreshV4.setGpuConfig(sony2fuji::GpuMode::Force);
                    sony2fuji::OwnedPixelBuffer bV4, bV4Ref;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(roOrd07, nullptr, &bV4) == sony2fuji::RenderStatus::Ok &&
                              pFreshV4.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              pFreshV4.renderWithOptions(roOrd07, nullptr, &bV4Ref) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && maxBufDn(bV4, bV4Ref) == 0 && maxBufDn(bV4, b5) > 0,
                        "07 Metal version change v5->v4 rebuilds (builds=" + std::to_string(p.clarityFieldBuilds()) +
                        ") and matches fresh bit-exact (dn=" + std::to_string(maxBufDn(bV4, bV4Ref)) + ")");
                }
                // 07b: simultaneous whole clarity (0.4) + mask clarity (0.5) independent cache slots (CPU & Metal).
                for (auto mode : {sony2fuji::GpuMode::Off, sony2fuji::GpuMode::Force}) {
                    const std::string tag = (mode == sony2fuji::GpuMode::Force) ? "Metal" : "CPU";
                    sony2fuji::Pipeline p; p.setGpuConfig(mode);
                    auto optPrev = roOrd07; optPrev.intent = sony2fuji::RenderIntent::Preview;
                    sony2fuji::CanonicalEditState st{};
                    st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                    st.atmosphere.clarity = 0.4f;
                    st.localMasks = makeClarityMask(0.5f);
                    sony2fuji::OwnedPixelBuffer b1, b2, b3, b4, b5, b6, bRef;
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b1) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && p.maskClarityFieldBuilds() == 1,
                        "07b " + tag + " whole+mask clarity initial builds=(1,1) got=(" +
                        std::to_string(p.clarityFieldBuilds()) + "," + std::to_string(p.maskClarityFieldBuilds()) + ")");
                    // Drag mask clarity (+0.5 -> +0.85 -> -0.6): neither whole nor mask field rebuilds.
                    st.localMasks = makeClarityMask(0.85f);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b2) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && p.maskClarityFieldBuilds() == 1 && maxBufDn(b1, b2) > 0,
                        "07b " + tag + " mask clarity drag +0.85 hits both caches (" +
                        std::to_string(p.clarityFieldBuilds()) + "," + std::to_string(p.maskClarityFieldBuilds()) + ")");
                    st.localMasks = makeClarityMask(-0.6f);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b3) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && p.maskClarityFieldBuilds() == 1 && maxBufDn(b2, b3) > 0,
                        "07b " + tag + " mask clarity drag -0.6 hits both caches (" +
                        std::to_string(p.clarityFieldBuilds()) + "," + std::to_string(p.maskClarityFieldBuilds()) + ")");
                    // Drag whole clarity (0.4 -> 0.8): whole field stays 1; mask field rebuilds for new post-clarity image, then caches.
                    st.atmosphere.clarity = 0.8f;
                    sony2fuji::Pipeline pFresh; pFresh.setGpuConfig(mode);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b4) == sony2fuji::RenderStatus::Ok &&
                              pFresh.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              pFresh.renderWithOptions(optPrev, nullptr, &bRef) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && p.maskClarityFieldBuilds() == 2 && maxBufDn(b4, bRef) == 0,
                        "07b " + tag + " whole clarity drag keeps whole=1, updates mask=2, matches fresh");
                    st.localMasks = makeClarityMask(0.7f);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(optPrev, nullptr, &b5) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 1 && p.maskClarityFieldBuilds() == 2 && maxBufDn(b4, b5) > 0,
                        "07b " + tag + " subsequent mask drag hits both caches (" +
                        std::to_string(p.clarityFieldBuilds()) + "," + std::to_string(p.maskClarityFieldBuilds()) + ")");
                    // Gamut change rebuilds both; releaseWorkspaces frees GPU workspace bytes.
                    st.exportColorSpace = sony2fuji::ExportColorSpace::DisplayP3;
                    sony2fuji::Pipeline pP3; pP3.setGpuConfig(mode);
                    checkPass(p.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              p.renderWithOptions(roOrd07, nullptr, &b6) == sony2fuji::RenderStatus::Ok &&
                              pP3.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                              pP3.renderWithOptions(roOrd07, nullptr, &bRef) == sony2fuji::RenderStatus::Ok &&
                              p.clarityFieldBuilds() == 2 && p.maskClarityFieldBuilds() == 3 && maxBufDn(b6, bRef) == 0,
                        "07b " + tag + " gamut change rebuilds both fields and matches fresh");
                    p.releaseWorkspaces();
                    if (mode == sony2fuji::GpuMode::Force) {
                        checkPass(p.metalWorkspaceBytes() == 0,
                            "07b Metal releaseWorkspaces clears maskClarityFieldBuf (bytes=" +
                            std::to_string(p.metalWorkspaceBytes()) + ")");
                    }
                }
                // Version 3 & 4 whole + mask clarity CPU vs Metal parity unchanged.
                for (auto pv : {sony2fuji::ProcessingVersion::BasicV3, sony2fuji::ProcessingVersion::FrontEndV4}) {
                    sony2fuji::CanonicalEditState st{};
                    st.processingVersion = pv;
                    st.atmosphere.clarity = 0.65f;
                    st.localMasks = makeClarityMask(-0.45f);
                    sony2fuji::OwnedPixelBuffer bc, bg;
                    const bool ok = renderCpuGpu(st, roOrd07, bc, bg);
                    const int dn = ok ? maxBufDn(bc, bg) : 999;
                    checkPass(ok && dn <= 1, "07 v" + std::to_string(int(pv)) + " whole+mask clarity CPU vs Metal maxDN=" + std::to_string(dn));
                }
                // 08: BasicV5 continuous area-average downscale (CPU vs Metal, Resident & Banded, checkerboard, geometry, denoise, v4 unchanged).
                {
                    // 1px checkerboard 512x512 -> 96x96 (5.33x) in Preview & Final: BasicV5 -> mean gray, v4 -> aliased bilinear; CPU == Metal.
                    std::vector<uint8_t> cbPx(512u * 512u * 3u);
                    for (int y = 0; y < 512; ++y)
                        for (int x = 0; x < 512; ++x) {
                            const uint8_t v = ((x + y) & 1) ? 255u : 0u;
                            const size_t i = (size_t(y) * 512u + size_t(x)) * 3u;
                            cbPx[i] = v; cbPx[i + 1] = v; cbPx[i + 2] = v;
                        }
                    auto makeOpt = [&](int sw, int sh, const uint8_t* ptr, int dw, int dh, sony2fuji::RenderIntent intent) {
                        sony2fuji::Pipeline::RenderExecutionOptions o = roOrd07;
                        o.inputPixels = ptr; o.inputWidth = uint32_t(sw); o.inputHeight = uint32_t(sh);
                        o.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
                        o.intent = intent; o.sizeMode = sony2fuji::RenderSizeMode::Exact;
                        o.targetWidth = uint32_t(dw); o.targetHeight = uint32_t(dh);
                        return o;
                    };
                    for (auto intent : {sony2fuji::RenderIntent::Preview, sony2fuji::RenderIntent::Final}) {
                        auto roCb = makeOpt(512, 512, cbPx.data(), 96, 96, intent);
                        sony2fuji::CanonicalEditState stV5{}; stV5.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        sony2fuji::OwnedPixelBuffer bc, bg, bgBand;
                        const bool okRes = renderCpuGpu(stV5, roCb, bc, bg);
                        const int dRes = okRes ? maxBufDn(bc, bg) : 999;
                        // Check mean gray (186..189 in linear-preview sRGB encode of 0.5, or 126..129 in display-final sRGB) -> uniform across pixels!
                        int cMin = 255, cMax = 0, gMin = 255, gMax = 0;
                        if (okRes) {
                            const auto* pc = static_cast<const uint8_t*>(bc.data);
                            const auto* pg = static_cast<const uint8_t*>(bg.data);
                            for (size_t i = 0; i < bc.sizeBytes; i += 4) {
                                cMin = std::min(cMin, int(pc[i])); cMax = std::max(cMax, int(pc[i]));
                                gMin = std::min(gMin, int(pg[i])); gMax = std::max(gMax, int(pg[i]));
                            }
                        }
                        // Banded Metal parity (tight VRAM budget forcing banded execution on 5.33x shrink).
                        setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "131072", 1);
                        sony2fuji::Pipeline pBand; pBand.setGpuConfig(sony2fuji::GpuMode::Force);
                        const bool okBand = pBand.applyEditState(stV5) == sony2fuji::RenderStatus::Ok &&
                                            pBand.renderWithOptions(roCb, nullptr, &bgBand) == sony2fuji::RenderStatus::Ok;
                        unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
                        const int dBand = okBand ? maxBufDn(bc, bgBand) : 999;
                        checkPass(okRes && okBand && dRes <= 1 && dBand <= 1 && (cMax - cMin) <= 6 && (gMax - gMin) <= 6,
                            std::string("08 Metal checkerboard ") + (intent == sony2fuji::RenderIntent::Preview ? "Preview" : "Final") +
                            " dRes=" + std::to_string(dRes) + " dBand=" + std::to_string(dBand) +
                            " cSpan=" + std::to_string(cMax - cMin) + " gSpan=" + std::to_string(gMax - gMin));
                        // FrontEndV4 unchanged bilinear: strong aliasing (span > 150) and CPU == Metal.
                        sony2fuji::CanonicalEditState stV4{}; stV4.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
                        sony2fuji::OwnedPixelBuffer bc4, bg4;
                        const bool okV4 = renderCpuGpu(stV4, roCb, bc4, bg4);
                        const int dV4 = okV4 ? maxBufDn(bc4, bg4) : 999;
                        int v4Min = 255, v4Max = 0;
                        if (okV4) {
                            const auto* p4 = static_cast<const uint8_t*>(bg4.data);
                            for (size_t i = 0; i < bg4.sizeBytes; i += 4) { v4Min = std::min(v4Min, int(p4[i])); v4Max = std::max(v4Max, int(p4[i])); }
                        }
                        checkPass(okV4 && dV4 <= 1 && (v4Max - v4Min) > 150,
                            std::string("08 v4 bilinear unchanged ") + (intent == sony2fuji::RenderIntent::Preview ? "Preview" : "Final") +
                            " d=" + std::to_string(dV4) + " span=" + std::to_string(v4Max - v4Min));
                    }
                    // Non-integer, single-axis shrink, crop+rotate+shrink, denoise ON + shrink: CPU vs Metal <= 1 DN.
                    struct ShapeCase { int dw, dh; bool geom; bool denoise; const char* name; };
                    const ShapeCase shapeCases[] = {
                        {93, 61, false, false, "non-integer"},
                        {93, 360, false, false, "shrink X only"},
                        {480, 61, false, false, "shrink Y only"},
                        {120, 80, true, false, "crop+rotate+shrink"},
                        {120, 90, false, true, "denoise+shrink"},
                    };
                    for (const auto& sc : shapeCases) {
                        auto ro = roOrd07;
                        ro.sizeMode = sony2fuji::RenderSizeMode::Exact;
                        ro.targetWidth = uint32_t(sc.dw); ro.targetHeight = uint32_t(sc.dh);
                        sony2fuji::CanonicalEditState st{}; st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        if (sc.geom) { st.geometry.crop_x = 0.1f; st.geometry.crop_y = 0.1f; st.geometry.crop_width = 0.8f; st.geometry.crop_height = 0.8f; st.geometry.straighten_degrees = 3.5f; }
                        if (sc.denoise) { st.chromaDenoise = 1; st.wavelet = {true, 35.0f, 40.0f, 30.0f, sony2fuji::ProcessingVersion::BasicV5}; }
                        sony2fuji::OwnedPixelBuffer bc, bg;
                        const bool ok = renderCpuGpu(st, ro, bc, bg);
                        const int dn = ok ? maxBufDn(bc, bg) : 999;
                        checkPass(ok && dn <= 1, std::string("08 Metal ") + sc.name + " CPU vs Metal maxDN=" + std::to_string(dn));
                    }
                }
                // 10: BasicV5 ordinary display-input exposure, temperature, tint & local masks GPU parity (Metal / D3D11).
                {
                    auto roOrd10 = roOrd07;
                    roOrd10.inputType = sony2fuji::RenderInputType::DisplayBuffer;
                    struct ExpCase { float ev, u, v, hi, sh; const char* name; };
                    const ExpCase expCases[] = {
                        {1.5f, 0.0f, 0.0f, 0.0f, 0.0f, "exp+1.5"},
                        {-1.25f, 0.0f, 0.0f, 0.0f, 0.0f, "exp-1.25"},
                        {0.0f, 60.0f, -40.0f, 0.0f, 0.0f, "wb+60/-40"},
                        {1.2f, -50.0f, 45.0f, 0.0f, 0.0f, "combo"},
                        {1.2f, 45.0f, -30.0f, -1.0f, 0.5f, "combo+HS"},
                    };
                    for (const auto& ec : expCases) {
                        sony2fuji::CanonicalEditState st{};
                        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
                        st.exposureEv = ec.ev;
                        st.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(ec.u);
                        st.tint = ec.v;
                        st.highlights = ec.hi;
                        st.shadows = ec.sh;
                        sony2fuji::OwnedPixelBuffer bc, bg;
                        const bool ok = renderCpuGpu(st, roOrd10, bc, bg);
                        const int dn = ok ? maxBufDn(bc, bg) : 999;
                        checkPass(ok && dn <= 1, std::string("10 GPU ") + ec.name + " CPU vs GPU maxDN=" + std::to_string(dn));
                    }
                    // Warm GPU session EV drag with highlights=-100/shadows=+50 updates stats & matches fresh GPU/CPU
                    {
                        sony2fuji::Pipeline gpuWarm, gpuFresh, cpuFresh;
                        gpuWarm.setGpuConfig(sony2fuji::GpuMode::Force);
                        gpuFresh.setGpuConfig(sony2fuji::GpuMode::Force);
                        cpuFresh.setGpuConfig(sony2fuji::GpuMode::Off);
                        sony2fuji::CanonicalEditState st{};
                        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
                        st.highlights = -1.0f; st.shadows = 0.5f;
                        sony2fuji::OwnedPixelBuffer o0, oW, oF, oC;
                        const bool ok0 = gpuWarm.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                         gpuWarm.renderWithOptions(roOrd10, nullptr, &o0) == sony2fuji::RenderStatus::Ok;
                        st.exposureEv = 1.5f;
                        st.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(40.0);
                        st.tint = -25.0f;
                        const bool ok1 = gpuWarm.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                         gpuWarm.renderWithOptions(roOrd10, nullptr, &oW) == sony2fuji::RenderStatus::Ok &&
                                         gpuFresh.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                         gpuFresh.renderWithOptions(roOrd10, nullptr, &oF) == sony2fuji::RenderStatus::Ok &&
                                         cpuFresh.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                                         cpuFresh.renderWithOptions(roOrd10, nullptr, &oC) == sony2fuji::RenderStatus::Ok;
                        const int dWF = (ok0 && ok1) ? maxBufDn(oW, oF) : 999;
                        const int dWC = (ok0 && ok1) ? maxBufDn(oW, oC) : 999;
                        checkPass(ok0 && ok1 && gpuWarm.lastBackend() == kPlatformBackend && dWF <= 1 && dWC <= 1,
                            "10 GPU warm EV drag with HS dWarmVsFresh=" + std::to_string(dWF) + " dWarmVsCpu=" + std::to_string(dWC));
                    }
                    // 100% mask == full-image, 2-layer stacked mask resident & banded, plus ROI parity
                    {
                        sony2fuji::CanonicalEditState sw{}, sm{}, s2{};
                        sw.processingVersion = sm.processingVersion = s2.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                        sw.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
                        sw.exposureEv = 1.1f; sw.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(45.0); sw.tint = -30.0f;
                        sony2fuji::LocalMaskLayer lmFull{};
                        lmFull.id = "f10"; lmFull.enabled = true; lmFull.inverted = true; lmFull.amount = 100.0f;
                        lmFull.adjustments.exposureEv = 1.1f; lmFull.adjustments.temperature = 45.0f; lmFull.adjustments.tint = -30.0f;
                        sm.localMasks.layers = {lmFull};
                        sony2fuji::OwnedPixelBuffer wc, wg, mc, mg;
                        const bool okW = renderCpuGpu(sw, roOrd10, wc, wg);
                        const bool okM = renderCpuGpu(sm, roOrd10, mc, mg);
                        const int dWG = (okW && okM) ? maxBufDn(wg, mg) : 999;
                        const int dMG = (okM) ? maxBufDn(mc, mg) : 999;
                        checkPass(okW && okM && dWG <= 1 && dMG <= 1,
                            "10 GPU 100% mask == whole dWG=" + std::to_string(dWG) + " dMG=" + std::to_string(dMG));

                        sony2fuji::LocalMaskLayer l1{}, l2{};
                        l1.id = "l1"; l1.enabled = true; l1.amount = 100.0f;
                        sony2fuji::MaskComponent c1{}; c1.id = "c1"; c1.kind = sony2fuji::MaskComponentKind::LinearGradient;
                        c1.linear = {{0.1f, 0.1f}, {0.9f, 0.9f}, 60.0f};
                        l1.components = {c1}; l1.adjustments.exposureEv = 1.2f; l1.adjustments.temperature = 50.0f; l1.adjustments.tint = -20.0f;
                        l2.id = "l2"; l2.enabled = true; l2.amount = 85.0f;
                        sony2fuji::MaskComponent c2{}; c2.id = "c2"; c2.kind = sony2fuji::MaskComponentKind::RadialGradient;
                        c2.radial = {{0.5f, 0.5f}, 0.4f, 0.4f, 0.0f, 50.0f, 50.0f};
                        l2.components = {c2}; l2.adjustments.exposureEv = -0.6f; l2.adjustments.temperature = -30.0f; l2.adjustments.tint = 40.0f;
                        s2.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
                        s2.exposureEv = 0.5f; s2.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(25.0);
                        s2.highlights = -1.0f; s2.shadows = 0.5f;
                        s2.localMasks.layers = {l1, l2};
                        sony2fuji::OwnedPixelBuffer b2c, b2g, b2Band;
                        const bool ok2 = renderCpuGpu(s2, roOrd10, b2c, b2g);
                        setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16384", 1);
                        sony2fuji::Pipeline pBand; pBand.setGpuConfig(sony2fuji::GpuMode::Force);
                        const bool ok2B = pBand.applyEditState(s2) == sony2fuji::RenderStatus::Ok &&
                                          pBand.renderWithOptions(roOrd10, nullptr, &b2Band) == sony2fuji::RenderStatus::Ok;
                        unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
                        const int d2Res = ok2 ? maxBufDn(b2c, b2g) : 999;
                        const int d2Band = (ok2 && ok2B) ? maxBufDn(b2c, b2Band) : 999;
                        checkPass(ok2 && ok2B && d2Res <= 1 && d2Band <= 1,
                            "10 GPU 2-layer mask + HS resident=" + std::to_string(d2Res) + " banded=" + std::to_string(d2Band));

                        auto roRoi10 = roOrd10;
                        roRoi10.intent = sony2fuji::RenderIntent::Preview;
                        roRoi10.viewportRoi = {true, 0.25f, 0.25f, 0.75f, 0.75f, 240u};
                        sony2fuji::OwnedPixelBuffer roiC, roiG;
                        const bool okRoi = renderCpuGpu(s2, roRoi10, roiC, roiG);
                        const int dRoi = okRoi ? maxBufDn(roiC, roiG) : 999;
                        checkPass(okRoi && dRoi <= 1, "10 GPU ROI 2-layer mask + HS CPU vs GPU maxDN=" + std::to_string(dRoi));

                        // 10b-1: Pre-exposure saved weights for color-reading masks (resident & banded).
                        auto check10bMask = [&](const char* label, const sony2fuji::LocalMaskStackOptions& lm) {
                            sony2fuji::CanonicalEditState st10b{};
                            st10b.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            st10b.localMasks = lm;
                            sony2fuji::OwnedPixelBuffer bc, bg, bb;
                            const bool okRG = renderCpuGpu(st10b, roOrd10, bc, bg);
                            setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16384", 1);
                            sony2fuji::Pipeline pb; pb.setGpuConfig(sony2fuji::GpuMode::Force);
                            const bool okB = pb.applyEditState(st10b) == sony2fuji::RenderStatus::Ok &&
                                             pb.renderWithOptions(roOrd10, nullptr, &bb) == sony2fuji::RenderStatus::Ok;
                            unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
                            const int dRes = okRG ? maxBufDn(bc, bg) : 999;
                            const int dBand = (okRG && okB) ? maxBufDn(bc, bb) : 999;
                            checkPass(okRG && okB && dRes <= 1 && dBand <= 1,
                                std::string("10b GPU ") + label + " res=" + std::to_string(dRes) + " band=" + std::to_string(dBand));
                        };
                        {
                            sony2fuji::MaskComponent lum{};
                            lum.id = "lum10b"; lum.enabled = true; lum.kind = sony2fuji::MaskComponentKind::LuminanceRange;
                            lum.luminanceRange = {0.0f, 0.35f, 0.03f, 0.03f};
                            sony2fuji::LocalMaskLayer la{}; la.id = "la"; la.enabled = true; la.amount = 100.0f;
                            la.components = {lum}; la.adjustments.exposureEv = 1.5f; la.adjustments.saturation = -1.0f;
                            sony2fuji::LocalMaskStackOptions stA; stA.layers = {la};
                            check10bMask("luma+exp+sat", stA);

                            sony2fuji::LocalMaskLayer lb{}; lb.id = "lb"; lb.enabled = true; lb.amount = 100.0f;
                            sony2fuji::MaskComponent bc{}; bc.id = "bc10b"; bc.enabled = true; bc.kind = sony2fuji::MaskComponentKind::Brush;
                            sony2fuji::BrushStroke bs{}; bs.radius = 0.25f; bs.feather = 20.0f; bs.autoMask = true; bs.points = {{0.5f, 0.5f}};
                            bc.brush.strokes = {bs}; lb.components = {bc}; lb.adjustments.exposureEv = 2.0f; lb.adjustments.highlights = -0.8f;
                            sony2fuji::LocalMaskStackOptions stB; stB.layers = {lb};
                            check10bMask("autoMask+exp+hl", stB);

                            sony2fuji::LocalMaskLayer lc0{}; lc0.id = "lc0"; lc0.enabled = true; lc0.amount = 100.0f;
                            lc0.components = {lum}; lc0.adjustments.saturation = -1.0f;
                            sony2fuji::LocalMaskLayer lc1{}; lc1.id = "lc1"; lc1.enabled = true; lc1.inverted = true; lc1.amount = 100.0f;
                            lc1.adjustments.exposureEv = -1.5f;
                            sony2fuji::LocalMaskStackOptions stC; stC.layers = {lc0, lc1};
                            check10bMask("L0-luma-sat+L1-exp", stC);

                            sony2fuji::LocalMaskLayer ld = la; ld.id = "ld";
                            ld.adjustments.saturation = 0.0f; ld.adjustments.denoise = 0.8f; ld.adjustments.sharpening = 0.6f;
                            sony2fuji::LocalMaskStackOptions stD; stD.layers = {ld};
                            check10bMask("luma+exp+spatial", stD);
                        }

                        // 10b-5: Saturated yellow + EV=-1, temp=+30, tint=-25 + mask/whole clarity +0.4:
                        // CPU == Metal (resident & banded) <= 1 DN, and full mask clarity == whole clarity.
                        {
                            const int yw = 96, yh = 96;
                            std::vector<uint8_t> yRgb(size_t(yw) * yh * 3u);
                            for (int y = 0; y < yh; ++y) {
                                for (int x = 0; x < yw; ++x) {
                                    const bool yel = (x >= 20 && x < yw - 20 && y >= 20 && y < yh - 20);
                                    const size_t idx = (size_t(y) * yw + x) * 3u;
                                    yRgb[idx + 0] = yel ? 250 : 60;
                                    yRgb[idx + 1] = yel ? 235 : 55;
                                    yRgb[idx + 2] = yel ? 5 : 50;
                                }
                            }
                            auto roY = roOrd10;
                            roY.inputType = sony2fuji::RenderInputType::DisplayBuffer;
                            roY.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
                            roY.inputPixels = yRgb.data();
                            roY.inputWidth = static_cast<uint32_t>(yw);
                            roY.inputHeight = static_cast<uint32_t>(yh);
                            roY.inputColorSpace = sony2fuji::ColorSpace::sRGB;
                            roY.inputIsLinear = false;

                            sony2fuji::CanonicalEditState stW{}, stM{};
                            stW.processingVersion = stM.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
                            stW.whiteBalanceMode = stM.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
                            stW.exposureEv = stM.exposureEv = -1.0f;
                            stW.temperatureKelvin = stM.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(30.0);
                            stW.tint = stM.tint = -25.0f;
                            stW.atmosphere.clarity = 0.4f;
                            sony2fuji::LocalMaskLayer lm5{};
                            lm5.id = "cl5"; lm5.enabled = true; lm5.inverted = true; lm5.amount = 100.0f;
                            lm5.adjustments.clarity = 0.4f;
                            stM.localMasks.layers = {lm5};

                            sony2fuji::OwnedPixelBuffer wc, wg, wb, mc, mg, mb;
                            const bool okW = renderCpuGpu(stW, roY, wc, wg);
                            const bool okM = renderCpuGpu(stM, roY, mc, mg);
                            setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16384", 1);
                            sony2fuji::Pipeline pb; pb.setGpuConfig(sony2fuji::GpuMode::Force);
                            const bool okWB = pb.applyEditState(stW) == sony2fuji::RenderStatus::Ok &&
                                              pb.renderWithOptions(roY, nullptr, &wb) == sony2fuji::RenderStatus::Ok;
                            const bool okMB = pb.applyEditState(stM) == sony2fuji::RenderStatus::Ok &&
                                              pb.renderWithOptions(roY, nullptr, &mb) == sony2fuji::RenderStatus::Ok;
                            unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
                            const int dW = okW ? maxBufDn(wc, wg) : 999;
                            const int dWB = (okW && okWB) ? maxBufDn(wc, wb) : 999;
                            const int dM = okM ? maxBufDn(mc, mg) : 999;
                            const int dMB = (okM && okMB) ? maxBufDn(mc, mb) : 999;
                            const int dMWc = (okW && okM) ? maxBufDn(wc, mc) : 999;
                            const int dMWg = (okW && okM) ? maxBufDn(wg, mg) : 999;
                            checkPass(okW && okM && okWB && okMB &&
                                      dW <= 1 && dWB <= 1 && dM <= 1 && dMB <= 1 && dMWc <= 1 && dMWg <= 1,
                                "10b-5 GPU yellow clarity negative sRGB dW=" + std::to_string(dW) +
                                " dWB=" + std::to_string(dWB) + " dM=" + std::to_string(dM) +
                                " dMB=" + std::to_string(dMB) + " dMWc=" + std::to_string(dMWc) +
                                " dMWg=" + std::to_string(dMWg));
                        }
                    }
                }
            }
        }
    }

    sony2fuji_session_destroy(session);
    std::error_code error;
    std::filesystem::remove(lutPath, error);
    return rawlab::test::exitCode();
}
