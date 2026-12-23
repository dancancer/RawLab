#include "tests/test_harness.h"

#include "domain/effects/photo_local_masks.h"
#include "domain/effects/raster_mask_codec.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_raster_mask.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(condition, message) rawlab::test::check((condition), (message), __FILE__, __LINE__)
#define REQUIRE(condition, message) rawlab::test::require((condition), (message), __FILE__, __LINE__)

namespace {

using namespace sony2fuji;

// 这些 data 由 Python zlib + base64 生成，不经过被测编码器。
constexpr const char* k2x1 = "eNpj+A8AAQEBAA==";       // 0 255
constexpr const char* k2x2 = "eNpj+N/gAAAEQQHA";       // 0 255 / 128 64
constexpr const char* k3x3Dot = "eNpjYGBg+A/EDAAFBAEA";  // 仅中心为 255
constexpr const char* k4x3 = "eNpjEFQy1rD0ig5ILGoGAA4CAxM=";

std::vector<uint8_t> noisePixels(size_t count, uint32_t seed) {
    std::vector<uint8_t> out(count);
    uint32_t state = seed;
    for (auto& value : out) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        value = static_cast<uint8_t>(state >> 11);
    }
    return out;
}

RasterMask makeRaster(uint32_t width, uint32_t height, const std::string& data, const std::string& source = {}) {
    RasterMask mask;
    const char* error = nullptr;
    mask.image = decodeRasterMask(width, height, data, &error);
    REQUIRE(mask.image != nullptr, std::string("decode fixture: ") + (error ? error : ""));
    mask.source = source;
    return mask;
}

std::string encode(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) {
    std::string data;
    REQUIRE(encodeRasterMask(pixels.data(), width, height, width, data) == RasterMaskEncodeStatus::Ok, "encode mask");
    return data;
}

MaskComponent rasterComponent(RasterMask mask, MaskBooleanOp op = MaskBooleanOp::Add) {
    MaskComponent component;
    component.kind = MaskComponentKind::Raster;
    component.op = op;
    component.raster = std::move(mask);
    return component;
}

LocalMaskStackOptions stackOf(std::vector<MaskComponent> components) {
    LocalMaskLayer layer;
    layer.id = "subject";
    layer.components = std::move(components);
    layer.adjustments.exposureEv = 0.75f;
    LocalMaskStackOptions stack;
    stack.layers.push_back(std::move(layer));
    return stack;
}

ImageData grayImage(int width, int height) {
    ImageData image;
    image.width = width;
    image.height = height;
    image.pixels.assign(static_cast<size_t>(width) * height, RGB(0.2f, 0.25f, 0.3f));
    return image;
}

std::vector<float> weights(const LocalMaskStackOptions& stack, int width, int height, const SubRectMap& roi = {}) {
    std::vector<float> out;
    REQUIRE(evaluateLocalMaskOverlayWeights(grayImage(width, height), stack, 0, nullptr, roi, nullptr, out),
            "evaluate mask weights");
    return out;
}

bool closeTo(const std::vector<float>& actual, const std::vector<float>& expected, float tolerance = 1e-5f) {
    if (actual.size() != expected.size()) return false;
    for (size_t i = 0; i < actual.size(); ++i) {
        if (std::abs(actual[i] - expected[i]) > tolerance) {
            std::cerr << "  [" << i << "] actual " << actual[i] << " expected " << expected[i] << '\n';
            return false;
        }
    }
    return true;
}

void testCodec() {
    const auto image = makeRaster(4, 3, k4x3).image;
    CHECK((image->pixels == std::vector<uint8_t>{0, 17, 34, 51, 40, 57, 74, 91, 80, 97, 114, 131}),
          "decoded rows must be top-down and row-major");

    const auto rejects = [](uint32_t width, uint32_t height, const std::string& data) {
        const char* error = nullptr;
        return decodeRasterMask(width, height, data, &error) == nullptr && error != nullptr;
    };
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAAA="), "bytes after the zlib stream must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEB"), "a truncated zlib stream must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAQ=="), "a wrong checksum must be rejected");
    CHECK(rejects(2, 1, "Y/gPAA=="), "raw deflate without the zlib header must be rejected");
    CHECK(rejects(2, 1, "ePkBAQEAY/gPAAEBAQA="), "a preset dictionary must be rejected");
    CHECK(rejects(3, 1, k2x1) && rejects(1, 1, k2x1), "inflated length must equal width*height");
    CHECK(rejects(2, 1, ""), "empty data must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAA"), "missing padding must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAB=="), "non-zero padding bits must be rejected");
    CHECK(rejects(2, 1, "eNpj-A8AAQEBAA=="), "the URL-safe alphabet must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8A AQEBAA="), "whitespace must be rejected");
    CHECK(rejects(2, 1, "eNpj+A8AAQEBAA==eNpj"), "padding inside data must be rejected");
    CHECK(rejects(0, 1, k2x1) && rejects(2049, 1, k2x1) && rejects(1, 2049, k2x1), "dimensions must be in [1, 2048]");
    CHECK(rejects(2, 1, std::string(kRasterMaskMaxDataChars + 4u, 'A')), "data over the limit must be rejected");

    const std::string zeros = encode(std::vector<uint8_t>(2048u * 2048u), 2048, 2048);
    CHECK(rejects(1, 1, zeros) && rejects(2048, 2047, zeros), "a stream larger than the declared size must be rejected");
}

void testCAbi() {
    const std::vector<uint8_t> padded = {1, 2, 3, 99, 4, 5, 6, 99};
    char* data = nullptr;
    REQUIRE(sony2fuji_raster_mask_encode(padded.data(), 3, 2, 4, &data) == SONY2FUJI_STATUS_OK && data, "encode with stride");
    std::vector<uint8_t> out(7, 0xEE);
    CHECK(sony2fuji_raster_mask_decode(data, 3, 2, out.data(), 6) == SONY2FUJI_STATUS_OK, "decode encoded data");
    CHECK((out == std::vector<uint8_t>{1, 2, 3, 4, 5, 6, 0xEE}), "row padding must be dropped and out stay tightly packed");
    CHECK(sony2fuji_raster_mask_decode(data, 3, 2, out.data(), 5) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "short out buffer");
    CHECK(sony2fuji_raster_mask_decode(data, 2, 2, out.data(), 7) == SONY2FUJI_STATUS_PROCESSING_ERROR, "size mismatch");
    CHECK(sony2fuji_raster_mask_decode(nullptr, 3, 2, out.data(), 7) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null data");
    sony2fuji_raster_mask_free(data);
    sony2fuji_raster_mask_free(nullptr);

    char* failed = reinterpret_cast<char*>(1);
    CHECK(sony2fuji_raster_mask_encode(padded.data(), 3, 2, 2, &failed) == SONY2FUJI_STATUS_INVALID_ARGUMENT && !failed,
          "row_bytes below width must fail and clear the output");
    failed = reinterpret_cast<char*>(1);
    const auto noise = noisePixels(512u * 512u, 7u);
    CHECK(sony2fuji_raster_mask_encode(noise.data(), 512, 512, 512, &failed) == SONY2FUJI_STATUS_UNSUPPORTED && !failed,
          "a mask that does not fit one component must be reported, not truncated");
}

void testSampling() {
    // 2x1 蒙版 0,255；4 个输出像素中心 u = 1/8, 3/8, 5/8, 7/8。
    CHECK(closeTo(weights(stackOf({rasterComponent(makeRaster(2, 1, k2x1))}), 4, 1), {0.0f, 0.25f, 0.75f, 1.0f}),
          "sampling must be pixel-centred bilinear and clamp at the edges");
    CHECK(closeTo(weights(stackOf({rasterComponent(makeRaster(2, 2, k2x2))}), 2, 2), {0.0f, 1.0f, 128.0f / 255.0f, 64.0f / 255.0f}),
          "an aligned grid must read texels exactly, top row first");
    CHECK(closeTo(weights(stackOf({rasterComponent(makeRaster(2, 2, k2x2))}), 1, 1), {(0.0f + 255.0f + 128.0f + 64.0f) / 4.0f / 255.0f}),
          "the centre of a 2x2 mask is the mean of all four texels");

    const auto image = makeRaster(2, 1, k2x1).image;
    CHECK(image->sample(-0.001f, 0.5f) == 0.0f && image->sample(1.001f, 0.5f) == 0.0f &&
          image->sample(1.0f, -0.001f) == 0.0f && image->sample(1.0f, 1.001f) == 0.0f &&
          image->sample(1.0f, 1.0f) == 1.0f,
          "weight must be 0 outside the source frame and 1 on its edge");

    auto component = rasterComponent(makeRaster(2, 1, k2x1));
    component.inverted = true;
    CHECK(closeTo(weights(stackOf({component}), 4, 1), {1.0f, 0.75f, 0.25f, 0.0f}), "inverted must flip the sampled weight");
    component.inverted = false;
    component.opacity = 40.0f;
    CHECK(closeTo(weights(stackOf({component}), 4, 1), {0.0f, 0.1f, 0.3f, 0.4f}), "opacity must scale the sampled weight");

    // 2x2 的列权重与 2x1 相乘/相减，期望值按既有布尔规则手算。
    const auto left = rasterComponent(makeRaster(2, 1, k2x1));
    const auto add = weights(stackOf({left}), 2, 2);
    const auto both = weights(stackOf({left, rasterComponent(makeRaster(2, 2, k2x2), MaskBooleanOp::Intersect)}), 2, 2);
    CHECK(closeTo(add, {0.0f, 1.0f, 0.0f, 1.0f}), "row stretch");
    CHECK(closeTo(both, {0.0f, 1.0f, 0.0f, 64.0f / 255.0f}), "intersect with a raster component");
    const auto minus = weights(stackOf({left, rasterComponent(makeRaster(2, 2, k2x2), MaskBooleanOp::Subtract)}), 2, 2);
    CHECK(closeTo(minus, {0.0f, 0.0f, 0.0f, 191.0f / 255.0f}), "subtract a raster component");
}

void testSparseMaskAndRegions() {
    // 只有中心像素非零：紧包围盒不能裁掉双线性过渡区。
    const auto dot = stackOf({rasterComponent(makeRaster(3, 3, k3x3Dot))});
    ImageData full = grayImage(30, 30);
    const ImageData original = full;
    applyLocalMasks(full, dot);
    const auto expected = weights(dot, 30, 30);
    size_t touched = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        const bool changed = full.pixels[i].g != original.pixels[i].g;
        if (changed != (expected[i] > 0.0f)) CHECK(false, "pixel " + std::to_string(i) + " must change exactly where the weight is non-zero");
        touched += changed;
    }
    CHECK(touched == 400u, "a single texel spreads over the 20x20 pixels around it, got " + std::to_string(touched));

    std::vector<uint8_t> shape(64u * 48u);
    for (size_t y = 0; y < 48u; ++y) {
        for (size_t x = 0; x < 64u; ++x) shape[y * 64u + x] = static_cast<uint8_t>((x * 7u + y * 13u) % 256u);
    }
    const auto stack = stackOf({rasterComponent(makeRaster(64, 48, encode(shape, 64, 48)))});
    ImageData whole = grayImage(90, 70);
    applyLocalMasks(whole, stack);
    const auto wholeWeights = weights(stack, 90, 70);
    const auto checkRegion = [&](int x0, int y0, int width, int height, const char* name) {
        const SubRectMap map{90, 70, double(x0), double(y0), double(width), double(height)};
        ImageData part = grayImage(width, height);
        applyLocalMasks(part, stack, map, nullptr);
        const auto partWeights = weights(stack, width, height, map);
        float worstPixel = 0.0f, worstWeight = 0.0f;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t p = static_cast<size_t>(y) * width + x;
                const size_t w = static_cast<size_t>(y + y0) * 90u + x + x0;
                worstPixel = std::max(worstPixel, std::abs(part.pixels[p].g - whole.pixels[w].g));
                worstWeight = std::max(worstWeight, std::abs(partWeights[p] - wholeWeights[w]));
            }
        }
        CHECK(worstPixel < 1e-5f && worstWeight < 1e-5f, std::string(name) + " must match the full frame");
    };
    checkRegion(0, 0, 90, 23, "first band");
    checkRegion(0, 23, 90, 47, "second band");
    checkRegion(31, 17, 20, 29, "inner region");

    std::vector<uint8_t> empty(16u);
    ImageData untouched = grayImage(8, 8);
    applyLocalMasks(untouched, stackOf({rasterComponent(makeRaster(4, 4, encode(empty, 4, 4)))}));
    CHECK(std::equal(untouched.pixels.begin(), untouched.pixels.end(), grayImage(8, 8).pixels.begin(),
                     [](const RGB& a, const RGB& b) { return a.r == b.r && a.g == b.g && a.b == b.b; }),
          "an all-zero mask must not change any pixel");
}

void testIdentity() {
    const auto a = stackOf({rasterComponent(makeRaster(2, 2, k2x2, "apple-vision/subject/1"))});
    const auto relabelled = stackOf({rasterComponent(makeRaster(2, 2, k2x2, "other/1"))});
    const std::string column = encode({0, 255}, 1, 2);
    const std::string row = encode({0, 255}, 2, 1);
    REQUIRE(column == row, "same bytes, different shape");
    CHECK(hashLocalMaskStack(a) == hashLocalMaskStack(relabelled), "source must not take part in the render hash");
    CHECK(!(a == relabelled), "source is still part of the saved edit");
    CHECK(hashLocalMaskStack(stackOf({rasterComponent(makeRaster(1, 2, column))})) !=
          hashLocalMaskStack(stackOf({rasterComponent(makeRaster(2, 1, row))})),
          "mask dimensions must take part in the render hash");
    CHECK(hashLocalMaskStack(a) != hashLocalMaskStack(stackOf({rasterComponent(makeRaster(2, 2, encode({0, 255, 128, 65}, 2, 2)))})),
          "mask content must take part in the render hash");
    CHECK(a == stackOf({rasterComponent(makeRaster(2, 2, k2x2, "apple-vision/subject/1"))}),
          "separately decoded copies of the same mask are equal");
    const auto copy = a;
    CHECK(copy.layers[0].components[0].raster.image == a.layers[0].components[0].raster.image,
          "copying an edit must share the decoded pixels");
}

}

int main() {
    try {
        testCodec();
        testCAbi();
        testSampling();
        testSparseMaskAndRegions();
        testIdentity();
    } catch (const std::exception& error) {
        std::cerr << "raster_mask_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "raster_mask_tests: " << rawlab::test::checkCount() << " checks, "
              << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
