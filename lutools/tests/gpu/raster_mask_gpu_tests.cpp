#if defined(SONY2FUJI_FAKE_EGL_GLES)
#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "tests/gles_spirv_vm.h"
#endif
#include "tests/test_harness.h"

#include "backends/gpu/common/photo_gpu.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/raster_mask_codec.h"
#include "domain/recipe/render_params.h"
#include "sony2fuji/color_converter.h"
#if defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/d3d11/d3d11_photo.h"
#elif defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using rawlab::test::check;
using rawlab::test::require;

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
namespace {

using namespace sony2fuji;

#if defined(SONY2FUJI_ENABLE_METAL)
using Renderer = MetalPhotoRenderer;
bool rendererReady(Renderer&) { return queryMetalPhotoCapabilities(64u, 64u).ready; }
#elif defined(SONY2FUJI_ENABLE_D3D11)
using Renderer = D3D11PhotoRenderer;
bool rendererReady(Renderer& renderer) { return renderer.isReadyForQuery(); }
#elif defined(SONY2FUJI_ENABLE_GLES)
using Renderer = GlesPhotoRenderer;
bool rendererReady(Renderer& renderer) { return renderer.isReadyForQuery(); }
#endif

RasterMask encodeMask(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height, float feather = 0.0f,
                      const std::array<float, 4>& rect = kRasterMaskWholePhoto) {
    std::string data;
    require(encodeRasterMask(pixels.data(), width, height, width, data) == RasterMaskEncodeStatus::Ok, "encode mask");
    RasterMask mask;
    mask.image = decodeRasterMask(width, height, data, nullptr, feather, rect);
    require(mask.image != nullptr, "decode mask");
    return mask;
}

RasterMask makeMask(uint32_t width, uint32_t height, uint32_t seed, float feather = 0.0f,
                    const std::array<float, 4>& rect = kRasterMaskWholePhoto) {
    // 硬边块 + 斜坡 + 稀疏噪点；边缘落在 1 个蒙版像素内，采样位置差半个像素就会超出容差。
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height);
    uint32_t noise = seed;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            noise = noise * 1664525u + 1013904223u;
            const bool block = ((x * 5u / width) + (y * 4u / height)) % 2u == 0u;
            uint32_t value = block ? 255u : x * 200u / width;
            if (width < 512u && (noise >> 24) < 16u) value = 255u - value;
            pixels[static_cast<size_t>(y) * width + x] = static_cast<uint8_t>(value);
        }
    }
    return encodeMask(pixels, width, height, feather, rect);
}

MaskComponent raster(RasterMask mask, MaskBooleanOp op = MaskBooleanOp::Add) {
    MaskComponent component;
    component.kind = MaskComponentKind::Raster;
    component.op = op;
    component.raster = std::move(mask);
    return component;
}

// 覆盖：笔刷点在前时的字偏移、同层两张不同尺寸的蒙版、反选/不透明度、只存一块的蒙版、带空间算子的图层。
LocalMaskStackOptions makeStack() {
    LocalMaskStackOptions stack;
    LocalMaskLayer mixed;
    mixed.id = "mixed";
    MaskComponent brush;
    brush.kind = MaskComponentKind::Brush;
    BrushStroke stroke;
    stroke.radius = 0.2f;
    stroke.feather = 40.0f;
    stroke.points = {{0.2f, 0.3f}, {0.8f, 0.6f}};
    brush.brush.strokes.push_back(stroke);
    MaskComponent faded = raster(makeMask(23, 31, 5u, 0.0f, {0.1f, 0.0f, 0.77f, 0.9f}), MaskBooleanOp::Subtract);
    faded.inverted = true;
    faded.opacity = 60.0f;
    mixed.components = {brush, raster(makeMask(37, 29, 9u)), faded};
    mixed.adjustments.exposureEv = 0.7f;
    mixed.adjustments.saturation = 0.2f;
    stack.layers.push_back(mixed);

    LocalMaskLayer spatial;
    spatial.id = "spatial";
    spatial.components = {raster(makeMask(41, 17, 3u, 40.0f, {0.3f, 0.2f, 1.0f, 0.8f}))};
    spatial.adjustments.exposureEv = -0.6f;
    spatial.adjustments.clarity = 0.3f;
    spatial.adjustments.denoise = 0.3f;
    stack.layers.push_back(spatial);
    return stack;
}

LocalMaskStackOptions singleLayer(RasterMask mask) {
    LocalMaskLayer layer;
    layer.id = "single";
    layer.components = {raster(std::move(mask))};
    layer.adjustments.exposureEv = 0.8f;
    LocalMaskStackOptions stack;
    stack.layers.push_back(std::move(layer));
    return stack;
}

ImageData makeInput(int width, int height) {
    ImageData image(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float u = (x + 0.5f) / float(width), v = (y + 0.5f) / float(height);
            image.at(x, y) = RGB(0.10f + 0.25f * u, 0.12f + 0.20f * v, 0.10f + 0.22f * (1.0f - u));
        }
    }
    return image;
}

RenderParams makeParams(LocalMaskStackOptions stack) {
    RenderParams params{};
    params.intent = RenderIntent::Final;
    params.displayInput = true;
    params.processingVersion = ProcessingVersion::C5V2;
    params.localMasks = std::move(stack);
    return params;
}

ImageData renderCpu(ImageData image, const RenderParams& params) {
    applyLocalMasks(image, params.localMasks, params.roiMap, nullptr);
    for (auto& pixel : image.pixels) {
        pixel = {GammaConverter::applySRGBGamma(pixel.r), GammaConverter::applySRGBGamma(pixel.g),
                 GammaConverter::applySRGBGamma(pixel.b)};
    }
    return image;
}

ImageData renderGpu(Renderer& renderer, const ImageData& input, const RenderParams& params, const std::string& label) {
    ImageData output;
    const auto outcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, params, uint32_t(input.width), uint32_t(input.height), 0u, output);
    require(outcome.succeeded(), label + " failed: " + outcome.message);
    return output;
}

int maxDn(const ImageData& a, const ImageData& b) {
    require(a.pixels.size() == b.pixels.size() && !a.pixels.empty(), "image sizes match");
    const auto toU8 = [](float v) { return int(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    int worst = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        const RGB& p = a.pixels[i];
        const RGB& q = b.pixels[i];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) return 255;
        worst = std::max({worst, std::abs(toU8(p.r) - toU8(q.r)), std::abs(toU8(p.g) - toU8(q.g)),
                          std::abs(toU8(p.b) - toU8(q.b))});
    }
    return worst;
}

void checkParity(const ImageData& actual, const ImageData& expected, const std::string& label) {
    const int worst = maxDn(actual, expected);
    std::cout << label << " maxDn=" << worst << '\n';
    check(worst <= 2, label + " must stay within the local mask tolerance of 2 DN", __FILE__, __LINE__);
}

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_FAKE_EGL_GLES)
// 压低显存/SSBO 上限，迫使渲染走分条带路径。
class TightMemory {
public:
#if defined(SONY2FUJI_FAKE_EGL_GLES)
    static constexpr int kWidth = 64, kHeight = 128;
    TightMemory() : saved_(rawlabtest::glesVmConfig()) { rawlabtest::glesVmConfig().maxSsboBytes = 64u * 1024u; }
    ~TightMemory() { rawlabtest::glesVmConfig() = saved_; }
private:
    std::remove_reference_t<decltype(rawlabtest::glesVmConfig())> saved_;
#else
    static constexpr int kWidth = 1024, kHeight = 1400;
    TightMemory() { setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "201326592", 1); }
    ~TightMemory() { unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES"); }
#endif
};

void testBandedMatchesResidentAndCpu() {
    const ImageData input = makeInput(TightMemory::kWidth, TightMemory::kHeight);
    const RenderParams params = makeParams(makeStack());
    ImageData resident;
    {
        Renderer renderer;
        resident = renderGpu(renderer, input, params, "resident reference");
        require(renderer.lastRenderResident(), "reference must run resident");
    }
    TightMemory tight;
    Renderer renderer;
    const ImageData banded = renderGpu(renderer, input, params, "banded render");
    require(!renderer.lastRenderResident(), "tight memory must run banded");
    checkParity(banded, resident, "banded vs resident");
    checkParity(banded, renderCpu(input, params), "banded vs CPU");
}
#endif

void testResidentAndRoi(Renderer& renderer) {
    const ImageData input = makeInput(60, 44);
    const RenderParams params = makeParams(makeStack());
    checkParity(renderGpu(renderer, input, params, "resident render"), renderCpu(input, params), "resident vs CPU");

    // 去掉空间算子，只比较蒙版本身在局部视口里的取样位置。
    RenderParams roi = params;
    roi.localMasks.layers.pop_back();
    RenderParams whole = roi;
    const ImageData full = renderCpu(input, whole);
    const int x0 = 17, y0 = 9, width = 30, height = 25;
    roi.roiMap = SubRectMap{60, 44, double(x0), double(y0), double(width), double(height)};
    ImageData tile(width, height), expected(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            tile.at(x, y) = input.at(x0 + x, y0 + y);
            expected.at(x, y) = full.at(x0 + x, y0 + y);
        }
    }
    checkParity(renderGpu(renderer, tile, roi, "ROI render"), expected, "ROI vs full CPU frame");
}

void testMaskSwitchUpdatesDescriptor(Renderer& renderer) {
    // 同尺寸不同内容：描述符结构字完全相同，只有像素不同，复用缓存就会画出旧蒙版。
    const ImageData input = makeInput(60, 44);
    const RenderParams first = makeParams(singleLayer(makeMask(37, 29, 1u)));
    const RenderParams second = makeParams(singleLayer(makeMask(37, 29, 2u)));
    const ImageData expectedFirst = renderCpu(input, first), expectedSecond = renderCpu(input, second);
    require(maxDn(expectedFirst, expectedSecond) > 20, "the two masks must differ visibly");
    checkParity(renderGpu(renderer, input, first, "first mask"), expectedFirst, "first mask");
    checkParity(renderGpu(renderer, input, second, "second mask"), expectedSecond, "second mask after switching");
}

// 同一个选区，存整张和只存有内容的一块，画出来必须相同。
// 边长是 2 的幂时每个坐标都能精确表示，要求每个浮点数相等；其他边长只差舍入。
void testRectMatchesWholeMask(Renderer& renderer, uint32_t width, uint32_t height, float tolerance) {
    const ImageData input = makeInput(61, 45);
    float worst = 0.0f;
    // 一块在中间；一块贴着右下角，选到照片边上。
    for (const auto& [x0, y0, x1, y1] : {std::array<uint32_t, 4>{40, 14, 90, 44}, {80, 30, width, height}}) {
        std::vector<uint8_t> whole(size_t(width) * height), part;
        for (uint32_t y = y0; y < y1; ++y) {
            for (uint32_t x = x0; x < x1; ++x) {
                const bool margin = x < x0 + 2u || y < y0 + 2u || (x1 < width && x + 2u >= x1) || (y1 < height && y + 2u >= y1);
                const uint8_t value = margin ? 0u : uint8_t(x % 9u < 6u ? 255u : 60u + y);
                whole[size_t(y) * width + x] = value;
                part.push_back(value);
            }
        }
        for (const float feather : {0.0f, 35.0f, 100.0f}) {
            for (const bool inverted : {false, true}) {
                RenderParams wholeParams = makeParams(singleLayer(encodeMask(whole, width, height, feather)));
                RenderParams partParams = makeParams(singleLayer(encodeMask(part, x1 - x0, y1 - y0, feather,
                    {float(x0) / width, float(y0) / height, float(x1) / width, float(y1) / height})));
                for (RenderParams* params : {&wholeParams, &partParams}) {
                    params->localMasks.layers[0].amount = 80.0f;
                    params->localMasks.layers[0].components[0].inverted = inverted;
                }
                const std::string label = "rect at " + std::to_string(x0) + " feather " + std::to_string(int(feather)) + (inverted ? " inverted" : "");
                const ImageData expected = renderGpu(renderer, input, wholeParams, label + " whole");
                const ImageData actual = renderGpu(renderer, input, partParams, label);
                require(maxDn(actual, renderCpu(input, makeParams({}))) > 10, label + " must be visible");
                float difference = 0.0f;
                for (size_t i = 0; i < actual.pixels.size(); ++i) {
                    difference = std::max(difference, std::abs(actual.pixels[i].g - expected.pixels[i].g));
                }
                worst = std::max(worst, difference);
                check(difference <= tolerance, label + " differs from the whole mask by " + std::to_string(difference), __FILE__, __LINE__);
                checkParity(actual, renderCpu(input, partParams), label + " vs CPU");
            }
        }
    }
    std::cout << "rect vs whole mask on a " << width << "x" << height << " grid: largest difference " << worst << '\n';
}

#if defined(SONY2FUJI_FAKE_EGL_GLES)
void testDescriptorOverDeviceLimit() {
    TightMemory tight;
    Renderer renderer;
    const ImageData input = makeInput(TightMemory::kWidth, TightMemory::kHeight);
    ImageData output;
    const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB,
        makeParams(singleLayer(makeMask(320, 320, 1u))), uint32_t(input.width), uint32_t(input.height), 0u, output);
    check(!outcome.succeeded() && outcome.failure == GpuFailureKind::Unsupported,
          "a mask larger than the device buffer limit must be reported as unsupported so Auto can use the CPU",
          __FILE__, __LINE__);
}
#else
void testLargestStack(Renderer& renderer) {
    LocalMaskStackOptions stack = singleLayer(makeMask(2048, 2048, 1u));
    stack.layers[0].components.push_back(raster(makeMask(2048, 2048, 2u), MaskBooleanOp::Intersect));
    require(stack.valid(), "two 2048x2048 masks are the documented maximum");
    const ImageData input = makeInput(300, 200);
    const RenderParams params = makeParams(stack);
    checkParity(renderGpu(renderer, input, params, "largest stack"), renderCpu(input, params), "largest stack vs CPU");
}
#endif

}

int main() {
    try {
        Renderer renderer;
        if (!rendererReady(renderer)) {
            std::cout << "SKIP raster_mask_gpu: no usable GPU backend\n";
            return 77;
        }
        // D3D11 和 GLES 第一次渲染才去找显卡：只有明确没有显卡才跳过，其他失败仍由下面的测试报错。
        ImageData probe;
        const GpuBackendFault fault = renderer.renderWithOutcome(
            makeInput(8, 8), ColorSpace::sRGB, makeParams(singleLayer(makeMask(8, 8, 1u))), 8u, 8u, 0u, probe).fault;
        if (fault == GpuBackendFault::NoAdapter || fault == GpuBackendFault::GpuDisabled) {
            std::cout << "SKIP raster_mask_gpu: no hardware adapter\n";
            return 77;
        }
        testResidentAndRoi(renderer);
        testMaskSwitchUpdatesDescriptor(renderer);
        testRectMatchesWholeMask(renderer, 128, 64, 0.0f);
        testRectMatchesWholeMask(renderer, 113, 75, 0.25f / 255.0f);
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_FAKE_EGL_GLES)
        testBandedMatchesResidentAndCpu();
#endif
#if defined(SONY2FUJI_FAKE_EGL_GLES)
        testDescriptorOverDeviceLimit();
#else
        testLargestStack(renderer);
#endif
    } catch (const std::exception& error) {
        std::cerr << "raster_mask_gpu_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "raster_mask_gpu_tests: " << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
#else
int main() {
    std::cout << "SKIP raster_mask_gpu: built without a GPU backend\n";
    return 77;
}
#endif
