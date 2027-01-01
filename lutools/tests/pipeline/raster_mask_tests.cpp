#include "tests/test_harness.h"

#include "domain/effects/photo_local_masks.h"
#include "domain/effects/raster_mask_codec.h"
#include "domain/recipe/adjustment_transfer.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/local_masks_recipe.h"
#include "domain/recipe/params_binary_tlv.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_raster_mask.h"

#include <algorithm>
#include <array>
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

RasterMask makeRaster(uint32_t width, uint32_t height, const std::string& data, const std::string& source = {}, float feather = 0.0f,
                      const std::array<float, 4>& rect = kRasterMaskWholePhoto) {
    RasterMask mask;
    const char* error = nullptr;
    mask.image = decodeRasterMask(width, height, data, &error, feather, rect);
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

// 左半边全选。羽化应当以边缘为中心两侧对称，画面边上不变淡。
void testFeather() {
    constexpr uint32_t width = 1000, height = 600;
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = i % width < width / 2 ? 255 : 0;
    const std::string data = encode(pixels, width, height);
    const auto image = [&](float feather) { return makeRaster(width, height, data, {}, feather).image; };
    CHECK(image(0.0f)->pixels == pixels, "no feather leaves the mask as stored");

    // 100 对应 sigma = 长边的 3%，边缘外 1 个 sigma 处应剩 15.87%。
    const auto soft = image(100.0f);
    const auto at = [&](const RasterMaskImage& mask, size_t x, size_t y) { return mask.pixels[y * width + x] / 255.0f; };
    CHECK(std::abs(at(*soft, 499, 300) + at(*soft, 500, 300) - 1.0f) < 0.01f, "the edge stays where it was");
    CHECK(std::abs(at(*soft, 529, 300) - 0.1587f) < 0.02f && std::abs(at(*soft, 470, 300) - 0.8413f) < 0.02f,
          "feather 100 spreads the edge by 3% of the long edge on both sides");
    CHECK(soft->pixels[0] == 255 && soft->pixels[width * (height - 1u)] == 255 && at(*soft, 999, 0) == 0.0f,
          "a mask that touches the frame stays solid there");
    CHECK(at(*soft, 470, 0) == at(*soft, 470, 300) && soft->data == data, "rows match and the stored data is unchanged");
    CHECK(soft->bounds[2] > image(0.0f)->bounds[2] + 0.05f && soft->bounds[2] < 0.7f, "the render bounds grow with the soft edge");

    float previous = at(*image(0.0f), 500, 300);
    for (const float feather : {0.5f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 10.0f, 30.0f, 100.0f}) {
        const float now = at(*image(feather), 500, 300);
        CHECK(now > previous && now < 0.5f, "every step makes the edge softer: " + std::to_string(feather));
        previous = now;
    }

    std::vector<uint8_t> dot(9, 0);
    dot[4] = 255;
    const auto tiny = makeRaster(3, 3, encode(dot, 3, 3), {}, 100.0f).image;
    CHECK(tiny->pixels[4] > 0 && tiny->pixels[4] <= 255, "a 3x3 mask can be feathered");

    const auto stack = [&](float feather) { return stackOf({rasterComponent(makeRaster(width, height, data, "a/1", feather))}); };
    CHECK(hashLocalMaskStack(stack(0.0f)) != hashLocalMaskStack(stack(10.0f)) &&
          hashLocalMaskStack(stack(10.0f)) != hashLocalMaskStack(stack(10.5f)) && !(stack(10.0f) == stack(10.5f)),
          "feather takes part in the render hash and in equality");
    for (const float bad : {-0.1f, 100.1f, std::nanf("")}) {
        CHECK(!decodeRasterMask(width, height, data, nullptr, bad), "feather outside 0..100 is rejected");
    }
}

struct Block {
    const char* name;
    uint32_t x0, y0, x1, y1;
};

// 整张照片的蒙版里只有这一块有内容；碰到照片边的一侧选到边上，其余各侧留 2 个 0。
std::vector<uint8_t> blockMask(const Block& block, uint32_t width, uint32_t height) {
    const uint32_t left = block.x0 ? block.x0 + 2u : 0u, right = block.x1 < width ? block.x1 - 2u : width;
    const uint32_t top = block.y0 ? block.y0 + 2u : 0u, bottom = block.y1 < height ? block.y1 - 2u : height;
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height);
    for (uint32_t y = top; y < bottom; ++y) {
        for (uint32_t x = left; x < right; ++x) {
            pixels[static_cast<size_t>(y) * width + x] = (x / 6u + y / 5u) % 3u ? 255 : static_cast<uint8_t>(40u + x % 150u);
        }
    }
    return pixels;
}

RasterMask cropMask(const std::vector<uint8_t>& whole, uint32_t width, uint32_t height, const Block& block, float feather) {
    const uint32_t w = block.x1 - block.x0, h = block.y1 - block.y0;
    std::vector<uint8_t> pixels;
    for (uint32_t y = block.y0; y < block.y1; ++y) {
        const auto row = whole.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(y) * width);
        pixels.insert(pixels.end(), row + block.x0, row + block.x1);
    }
    const auto at = [](uint32_t value, uint32_t size) { return static_cast<float>(value) / static_cast<float>(size); };
    return makeRaster(w, h, encode(pixels, w, h), {}, feather,
                      {at(block.x0, width), at(block.y0, height), at(block.x1, width), at(block.y1, height)});
}

float largestDifference(const std::vector<float>& a, const std::vector<float>& b) {
    REQUIRE(a.size() == b.size() && !a.empty(), "weight counts match");
    float worst = 0.0f;
    for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

// 只存一块与存整张必须画出同一个结果。边长是 2 的幂时每个坐标都能精确表示，要求完全相等。
void testRectMatchesTheWholeMask() {
    float worst = 0.0f;
    const auto compare = [&](uint32_t width, uint32_t height, const Block& block, bool exact) {
        const std::vector<uint8_t> pixels = blockMask(block, width, height);
        for (const float feather : {0.0f, 3.0f, 30.0f, 100.0f}) {
            for (const bool inverted : {false, true}) {
                MaskComponent whole = rasterComponent(makeRaster(width, height, encode(pixels, width, height), {}, feather));
                MaskComponent part = rasterComponent(cropMask(pixels, width, height, block, feather));
                whole.inverted = part.inverted = inverted;
                whole.opacity = part.opacity = 70.0f;
                const auto stackA = stackOf({whole}), stackB = stackOf({part});
                const std::string label = std::string(block.name) + " feather " + std::to_string(feather) + (inverted ? " inverted" : "");
                CHECK(*std::max_element(part.raster.image->pixels.begin(), part.raster.image->pixels.end()) > 0, label + " is not empty");
                for (const SubRectMap& roi : {SubRectMap{}, SubRectMap{311, 207, 40.5, 20.25, 120.0, 90.0}}) {
                    const float difference = largestDifference(weights(stackA, 311, 207, roi), weights(stackB, 311, 207, roi));
                    worst = std::max(worst, difference);
                    CHECK(exact ? difference == 0.0f : difference < 0.5f / 255.0f, label + " differs by " + std::to_string(difference));
                }
                // 蒙版画成纯色照片，走渲染用的那条路径。
                ImageData imageA = grayImage(200, 130), imageB = imageA;
                applyLocalMasks(imageA, stackA, SubRectMap{}, nullptr);
                applyLocalMasks(imageB, stackB, SubRectMap{}, nullptr);
                float drawn = 0.0f;
                for (size_t i = 0; i < imageA.pixels.size(); ++i) drawn = std::max(drawn, std::abs(imageA.pixels[i].g - imageB.pixels[i].g));
                CHECK(exact ? drawn == 0.0f : drawn < 1e-3f, label + " renders differently by " + std::to_string(drawn));
            }
        }
    };
    for (const Block& block : {Block{"middle", 100, 50, 150, 84}, Block{"near the top left", 9, 5, 60, 40}, Block{"left edge", 0, 40, 30, 90},
                               Block{"bottom right corner", 200, 90, 256, 128}, Block{"full width", 0, 60, 256, 100},
                               Block{"full height", 128, 0, 192, 128}, Block{"everything", 0, 0, 256, 128}}) {
        compare(256, 128, block, true);
    }
    CHECK(worst == 0.0f, "blocks on a grid of powers of two are exactly equal");
    for (const Block& block : {Block{"odd middle", 311, 171, 507, 420}, Block{"odd top left", 13, 7, 200, 90}, Block{"odd corner", 700, 500, 1000, 667}}) {
        compare(1000, 667, block, false);
    }
    std::cout << "  rect vs whole mask, 1000x667 grid: largest weight difference " << worst << '\n';
}

void testRectSampling() {
    const std::array<float, 4> rect{0.25f, 0.5f, 0.75f, 1.0f};
    const auto image = makeRaster(2, 2, k2x2, {}, 0.0f, rect).image;
    CHECK(image->pixels.size() == 4u && image->rect == rect, "the stored pixels stay as they are");
    CHECK(image->sample(0.375f, 0.625f) == 0.0f && image->sample(0.625f, 0.625f) == 1.0f && image->sample(0.375f, 0.875f) == 128.0f / 255.0f &&
          image->sample(0.625f, 0.875f) == 64.0f / 255.0f, "pixel centres are spread over the rect");
    CHECK(std::abs(image->sample(0.5f, 0.625f) - 0.5f) < 1e-6f, "pixels are interpolated inside the rect");
    CHECK(image->sample(0.75f, 0.5f) == 1.0f && image->sample(0.625f, 1.0f) == 64.0f / 255.0f, "the edge pixels reach the edge of the rect");
    for (const auto& [u, v] : {std::pair{0.7501f, 0.625f}, {0.2499f, 0.875f}, {0.625f, 0.4999f}, {0.625f, 1.0001f}}) {
        CHECK(image->sample(u, v) == 0.0f, "nothing is selected outside the rect");
    }
    const auto same = makeRaster(2, 2, k2x2).image;
    const auto whole = makeRaster(2, 2, k2x2, {}, 0.0f, {0.0f, 0.0f, 1.0f, 1.0f}).image;
    CHECK(same->contentHash == whole->contentHash && same->rect == whole->rect, "the whole photo is the default");

    const auto stack = [](const std::array<float, 4>& area) { return stackOf({rasterComponent(makeRaster(2, 2, k2x2, {}, 0.0f, area))}); };
    CHECK(hashLocalMaskStack(stack(rect)) != hashLocalMaskStack(stack({0.0f, 0.0f, 1.0f, 1.0f})) &&
          hashLocalMaskStack(stack(rect)) != hashLocalMaskStack(stack({0.25f, 0.5f, 0.75f, 0.9f})) &&
          !(stack(rect) == stack({0.25f, 0.5f, 0.75f, 0.9f})) && stack(rect) == stack(rect),
          "the rect takes part in the render hash and in equality");
    RasterMaskBudget budget;
    CHECK(budget.admit(makeRaster(2, 2, k2x2, {}, 100.0f, rect)) && budget.pixels == 4u, "only the stored pixels count towards the limit");

    const float nan = std::nanf(""), inf = INFINITY;
    for (const std::array<float, 4>& bad : {std::array<float, 4>{0, 0, nan, 1}, {nan, 0, 1, 1}, {0, nan, 1, 1}, {0, 0, 1, nan}, {0, 0, inf, 1},
                                            {-inf, 0, 1, 1}, {0.6f, 0, 0.4f, 1}, {0, 0.6f, 1, 0.4f}, {0.5f, 0, 0.5f, 1}, {0, 0.5f, 1, 0.5f},
                                            {-0.1f, 0, 1, 1}, {0, -0.1f, 1, 1}, {0, 0, 1.1f, 1}, {0, 0, 1, 1.1f}, {0.5f, 0, 0.500001f, 1}}) {
        const char* error = nullptr;
        CHECK(!decodeRasterMask(2, 2, k2x2, &error, 0.0f, bad) && error && std::string(error).find("rect") != std::string::npos,
              "a wrong rect is rejected");
    }
}

// 存得比整张蒙版的上限还细的一块：羽化仍按整张照片算，占用的内存有上限。
void testFeatherOfFineRects() {
    constexpr uint32_t side = 512;
    const auto disc = [&](uint32_t size, float centre, float radius) {
        std::vector<uint8_t> pixels(static_cast<size_t>(size) * size);
        for (uint32_t y = 0; y < size; ++y) {
            for (uint32_t x = 0; x < size; ++x) {
                if (std::hypot(x + 0.5f - centre, y + 0.5f - centre) < radius) pixels[static_cast<size_t>(y) * size + x] = 255;
            }
        }
        return encode(pixels, size, size);
    };
    // 同一个圆，一份整张 1024，一份只存右下的 1/16，相当于整张 16384。
    for (const float feather : {20.0f, 100.0f}) {
        const auto whole = stackOf({rasterComponent(makeRaster(1024, 1024, disc(1024, 1008.0f, 14.0f), {}, feather))});
        const auto fine = stackOf({rasterComponent(makeRaster(side, side, disc(side, 256.0f, 224.0f), {}, feather, {0.96875f, 0.96875f, 1.0f, 1.0f}))});
        const float difference = largestDifference(weights(whole, 700, 700), weights(fine, 700, 700));
        const auto& image = *fine.layers[0].components[0].raster.image;
        std::cout << "  fine rect feather " << feather << ": difference " << difference << ", " << image.gridWidth << "x" << image.gridHeight << '\n';
        CHECK(difference < 0.03f, "feather is measured against the whole photo");
        CHECK(image.pixels.size() == static_cast<size_t>(image.gridWidth) * image.gridHeight && image.pixels.size() < 1000u * 1000u,
              "the padding does not grow with the resolution");
    }
    // 尺寸除不尽时，贴着照片边的主体也不会变淡。
    const auto solid = makeRaster(101, 101, encode(std::vector<uint8_t>(10201, 255), 101, 101), {}, 100.0f, {0.99f, 0.99f, 1.0f, 1.0f}).image;
    const auto reference = makeRaster(1000, 1000, [] {
        std::vector<uint8_t> pixels(1000u * 1000u);
        for (size_t y = 990; y < 1000; ++y) std::fill_n(pixels.begin() + static_cast<std::ptrdiff_t>(y * 1000 + 990), 10, 255);
        return encode(pixels, 1000, 1000);
    }(), {}, 100.0f).image;
    CHECK(std::abs(solid->sample(1.0f, 1.0f) - reference->sample(1.0f, 1.0f)) < 0.02f && reference->sample(1.0f, 1.0f) > 0.05f,
          "a corner object keeps its weight, " + std::to_string(solid->sample(1.0f, 1.0f)));
    // 四边离照片边都是 1.25 个蒙版像素，补 1 个 0 之后剩下的零头也要盖住。
    const auto inset = makeRaster(10, 10, encode(std::vector<uint8_t>(100, 255), 10, 10), {}, 100.0f, {0.1f, 0.1f, 0.9f, 0.9f}).image;
    CHECK(inset->gridWidth == 12u && inset->sample(0.0f, 0.5f) > 0.0f && inset->sample(1.0f, 0.5f) > 0.0f &&
          inset->sample(0.5f, 0.0f) > 0.0f && inset->sample(0.5f, 1.0f) > 0.0f, "a soft edge reaches the edge of the photo");
    const auto narrow = makeRaster(2048, 1, encode(std::vector<uint8_t>(2048, 255), 2048, 1), {}, 100.0f, {0.5f, 0.5f, 0.5f + 1.0f / 65536.0f, 0.51f}).image;
    CHECK(narrow->pixels.size() < 1000u * 1000u, "the narrowest rect stays small in memory");
}

std::string componentJson(uint32_t width, uint32_t height, const std::string& data, const std::string& extra = {}) {
    return R"({"kind":"raster","op":"add","raster":{"width":)" + std::to_string(width) + R"(,"height":)" +
        std::to_string(height) + R"(,"encoding":"zlib-r8","data":")" + data + "\"" + extra + "}}";
}

std::string recipeJson(uint32_t schema, const std::string& components) {
    return R"({"schema_version":)" + std::to_string(schema) +
        R"(,"processing":{"family":"rawlab","version":4,"quality":"standard"},"input":{"path":"a.ARW","type":"raw"},)"
        R"("edits":{"exposure":{"mode":"preview"},"white_balance":{"mode":"camera"},"local_masks":{"layers":[{"id":"subject","components":[)" +
        components + R"(],"adjustments":{"exposure_ev":0.5}}]}},"output":{"path":"a.png","format":"png"}})";
}

bool parses(const std::string& document, CanonicalEditState* out = nullptr) {
    CanonicalEditState state;
    std::string error;
    const bool ok = parseCanonicalEditState(document, state, error, {RecipeParseMode::FileRecipe, false});
    if (out) *out = state;
    if (!ok) std::cout << "  rejected: " << error << '\n';
    return ok;
}

void testJson() {
    const std::string source = R"(,"source":"apple-vision/subject/1")";
    CanonicalEditState state;
    REQUIRE(parses(recipeJson(28, componentJson(2, 2, k2x2, source)), &state), "v28 raster recipe must parse");
    const auto& raster = state.localMasks.layers[0].components[0].raster;
    CHECK(raster.image->width == 2u && raster.image->data == k2x2 && raster.source == "apple-vision/subject/1",
          "raster fields must survive parsing");
    for (uint32_t version : {22u, 25u, 27u}) {
        CHECK(!parses(recipeJson(version, componentJson(2, 2, k2x2))), "raster in a lower schema must be rejected");
    }
    CHECK(!parses(recipeJson(28, componentJson(2, 1, k2x2))), "size mismatch must reject the document");
    CHECK(!parses(recipeJson(28, componentJson(0, 1, k2x2))), "zero width must be rejected");
    CHECK(!parses(recipeJson(28, componentJson(2, 2, k2x2, R"(,"extra":1)"))), "unknown raster keys must be rejected");
    CHECK(!parses(recipeJson(28, componentJson(2, 2, k2x2, ",\"source\":\"" + std::string(65, 'a') + "\""))), "source over 64 bytes");
    CHECK(!parses(recipeJson(28, componentJson(2, 2, k2x2, ",\"source\":\"\xE4\xB8\xBB\""))), "non-ASCII source");
    CHECK(!parses(recipeJson(28, R"({"kind":"raster","op":"add","raster":{"width":2,"height":2,"encoding":"png","data":"eNpj+N/gAAAEQQHA"}})")),
          "only zlib-r8 is accepted");
    CHECK(!parses(recipeJson(28, R"({"kind":"raster","op":"add","brush":{"strokes":[]}})")), "variant key must match the kind");
    CHECK(!parses(R"({"schema_version":19,"processing":{"family":"rawlab_hdr","version":10,"quality":"standard"},"input":{"path":"a.ARW","type":"raw"},"edits":{"exposure":{"ev":0},"white_balance":{"mode":"relative"},"local_masks":{"layers":[]}},"output":{"path":"a.jpg","format":"hdr_jpeg","base_color":"srgb"}})"),
          "HDR recipes do not take local masks");

    EditRecipe recipe;
    std::string error;
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, source)), recipe, error), "public parser: " + error);
    const std::string first = serializeEditRecipe(recipe);
    CHECK(first.find("\"schema_version\":28") != std::string::npos || first.find("\"schema_version\": 28") != std::string::npos,
          "a raster recipe must be written as v28");
    CHECK(first.find(k2x2) != std::string::npos && first.find("apple-vision/subject/1") != std::string::npos, "data must be written verbatim");
    EditRecipe again;
    REQUIRE(parseEditRecipe(first, again, error), "serialized raster recipe must parse: " + error);
    CHECK(serializeEditRecipe(again) == first, "serialization must be stable");

    EditRecipe unlabelled, emptyLabel;
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2)), unlabelled, error), error);
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, R"(,"source":"")")), emptyLabel, error),
            "an empty source must be accepted: " + error);
    const std::string canonical = serializeEditRecipe(emptyLabel);
    CHECK(canonical == serializeEditRecipe(unlabelled) && canonical.find("\"source\"") == std::string::npos,
          "an empty source means no source and is left out of the output");
    CHECK(rasterMaskToJson(unlabelled.localMasks.layers[0].components[0].raster).dump() ==
              R"({"data":"eNpj+N/gAAAEQQHA","encoding":"zlib-r8","height":2,"width":2})", "a plain mask is written with these fields only");

    EditRecipe soft, notSoft;
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, R"(,"feather":12.5)")), soft, error), error);
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, R"(,"feather":0)")), notSoft, error), error);
    CHECK(soft.localMasks.layers[0].components[0].raster.feather == 12.5f &&
          nlohmann::json::parse(serializeEditRecipe(soft))["edits"]["local_masks"]["layers"][0]["components"][0]["raster"]["feather"] == 12.5,
          "feather must survive parsing and writing");
    CHECK(serializeEditRecipe(notSoft) == serializeEditRecipe(unlabelled), "feather 0 is left out of the output");
    for (const char* bad : {R"(,"feather":-1)", R"(,"feather":100.5)", R"(,"feather":"10")", R"(,"feather":null)"}) {
        CHECK(!parses(recipeJson(28, componentJson(2, 2, k2x2, bad))), std::string("bad feather") + bad);
    }

    EditRecipe part, everything;
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, R"(,"rect":[0.25,0.5,0.75,1])")), part, error), error);
    REQUIRE(parseEditRecipe(recipeJson(28, componentJson(2, 2, k2x2, R"(,"rect":[0,0,1,1])")), everything, error), error);
    CHECK((part.localMasks.layers[0].components[0].raster.rect == std::array<float, 4>{0.25f, 0.5f, 0.75f, 1.0f}) &&
          nlohmann::json::parse(serializeEditRecipe(part))["edits"]["local_masks"]["layers"][0]["components"][0]["raster"]["rect"] ==
              nlohmann::json::parse("[0.25,0.5,0.75,1.0]"), "rect must survive parsing and writing");
    CHECK(serializeEditRecipe(everything) == serializeEditRecipe(unlabelled), "a rect that covers the photo is left out of the output");
    for (const char* bad : {"null", "1", "[]", "[0,0,1]", "[0,0,1,1,1]", R"(["0",0,1,1])", "[null,0,1,1]", "[0.5,0,0.5,1]", "[0,0.6,1,0.4]",
                            "[-1e-9,0,1,1]", "[0,0,1.000000001,1]", "[0.5,0,0.500001,1]", R"({"x0":0,"y0":0,"x1":1,"y1":1})"}) {
        CHECK(!parses(recipeJson(28, componentJson(2, 2, k2x2, std::string(R"(,"rect":)") + bad))), std::string("bad rect ") + bad);
    }

    recipe.schemaVersion = 27;
    bool threw = false;
    try { (void)serializeEditRecipe(recipe); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw, "a raster recipe must not be written under a lower schema");

    const std::string radial = R"({"kind":"radial_gradient","op":"add","radial":{"center":{"x":0.5,"y":0.5},"radius_x":0.3,"radius_y":0.2}})";
    EditRecipe v22, v28;
    REQUIRE(parseEditRecipe(recipeJson(22, radial), v22, error) && parseEditRecipe(recipeJson(28, radial), v28, error), error);
    CHECK(serializeEditRecipe(v28) == serializeEditRecipe(v22), "a recipe without raster must keep its old version and bytes");
}

void testTransfer() {
    using namespace sony2fuji::transfer;
    const auto component = nlohmann::json::parse(componentJson(2, 2, k2x2, R"(,"source":"apple-vision/subject/1","rect":[0.25,0.5,0.75,1.0])"));
    const nlohmann::json masks = {{"layers", {{{"id", "subject"}, {"components", {component}}, {"adjustments", {{"exposure_ev", 0.5}}}}}}};
    const nlohmann::json request = {
        {"identifier", "a.arw"}, {"is_raw", true}, {"processing_version", 4}, {"scope", "custom"},
        {"fields", nlohmann::json::array()}, {"values", nlohmann::json::object()},
        {"include_masks", true}, {"local_masks", masks},
    };
    const auto payload = captureTransferJson(request);
    const auto rasterOf = [](const nlohmann::json& document) {
        return document.at("local_masks").at("layers").at(0).at("components").at(0).at("raster");
    };
    CHECK(rasterOf(payload) == component.at("raster"), "copying settings must keep the raster component");
    const auto applied = prepareTransferJson(payload, {{"kind", "sdr_raw"}, {"processing_version", 4}});
    CHECK(applied.at("status") == "applied" && rasterOf(applied) == component.at("raster"), "pasting must keep the raster component");

    nlohmann::json broken = payload;
    broken["local_masks"]["layers"][0]["components"][0]["raster"]["height"] = 3;
    bool threw = false;
    try { (void)TransferPayload::parseAndValidate(broken); } catch (const TransferError&) { threw = true; }
    CHECK(threw, "a damaged raster component must not be transferred");
}

// 每一项都在各自上限内的照片必须读得进来，否则涂得多了照片就打不开。
void testLargestPhotoParses() {
    std::string components = componentJson(430, 430, encode(noisePixels(430u * 430u, 21u), 430, 430)) + "," +
        componentJson(430, 430, encode(noisePixels(430u * 430u, 22u), 430, 430)) + "," +
        componentJson(330, 330, encode(noisePixels(330u * 330u, 23u), 330, 330)) + R"(,{"kind":"brush","op":"add","brush":{"strokes":[)";
    size_t points = 0;
    for (size_t s = 0; s < kLocalMaskMaxTotalBrushPoints / kLocalMaskMaxPointsPerStroke; ++s) {
        components += std::string(s ? "," : "") + R"({"radius":0.03,"feather":50,"flow":100,"density":100,"points":[)";
        for (size_t i = 0; i < kLocalMaskMaxPointsPerStroke; ++i, ++points) {
            // 各端写坐标时都带满有效数字。
            const nlohmann::json point = {{"x", std::sqrt((i + 0.5) / 512.0)}, {"y", std::sqrt((points + 0.5) / 32768.0)}};
            components += (i ? "," : "") + point.dump();
        }
        components += "]}";
    }
    components += "]}}";
    const std::string document = recipeJson(28, components);
    CHECK(document.size() > 2u * 1024u * 1024u, "the fixture is as large as a full photo: " + std::to_string(document.size()));
    CanonicalEditState state;
    REQUIRE(parses(document, &state), "a photo with every mask limit used up must parse");
    CHECK(state.localMasks.totalBrushPoints() == kLocalMaskMaxTotalBrushPoints, "every brush point is kept");

    const auto frame = tlv::encodeFullSnapshot(state);
    CanonicalEditState decoded;
    tlv::FrameOp op{};
    CHECK(tlv::decodeEditStateBinaryFrame(frame.data(), frame.size(), false, {}, decoded, op) && decoded.localMasks == state.localMasks,
          "the binary snapshot carries the same photo");
    EditRecipe recipe, again;
    std::string error;
    REQUIRE(parseEditRecipe(document, recipe, error), "public parser: " + error);
    const std::string written = serializeEditRecipe(recipe);
    CHECK(parseEditRecipe(written, again, error), "the written recipe can be read back, " + std::to_string(written.size()) + " bytes: " + error);
    std::cout << "  largest photo: " << document.size() << " bytes compact, " << written.size() << " written, " << frame.size() << " binary\n";
}

void testStackLimits() {
    // 430x430 噪声约 24.7 万字符：两份在总额内，三份超出 655360。
    std::vector<MaskComponent> parts;
    std::string joined;
    for (uint32_t i = 0; i < 3u; ++i) {
        const std::string data = encode(noisePixels(430u * 430u, 11u + i), 430, 430);
        parts.push_back(rasterComponent(makeRaster(430, 430, data)));
        joined += (i ? "," : "") + componentJson(430, 430, data);
        const bool within = i < 2u;
        CHECK(stackOf(parts).valid() == within, "stack data total at " + std::to_string(i + 1u) + " masks");
        CHECK(parses(recipeJson(28, joined)) == within, "document data total at " + std::to_string(i + 1u) + " masks");
        CanonicalEditState state;
        state.localMasks = stackOf(parts);
        const auto frame = tlv::encodeFullSnapshot(state);
        CanonicalEditState decoded;
        tlv::FrameOp op{};
        CHECK(tlv::decodeEditStateBinaryFrame(frame.data(), frame.size(), false, {}, decoded, op) == within,
              "frame data total at " + std::to_string(i + 1u) + " masks");
    }

    const std::string blank = encode(std::vector<uint8_t>(2048u * 2048u), 2048, 2048);
    const std::string dot = encode({255}, 1, 1);
    const std::string twoBlank = componentJson(2048, 2048, blank) + "," + componentJson(2048, 2048, blank);
    CHECK(parses(recipeJson(28, twoBlank)), "8388608 pixels are allowed");
    CHECK(!parses(recipeJson(28, twoBlank + "," + componentJson(1, 1, dot))), "one pixel more must be rejected");
}

void testBinaryFrame() {
    CanonicalEditState state;
    state.schemaVersion = 28u;
    state.localMasks = stackOf({rasterComponent(makeRaster(4, 3, k4x3, "apple-vision/subject/1", 12.5f, {0.25f, 0.5f, 0.75f, 1.0f}))});
    const auto decode = [](const std::vector<uint8_t>& frame, CanonicalEditState& out) {
        tlv::FrameOp op{};
        return tlv::decodeEditStateBinaryFrame(frame.data(), frame.size(), false, {}, out, op);
    };
    CanonicalEditState decoded;
    REQUIRE(decode(tlv::encodeFullSnapshot(state), decoded), "raster snapshot must decode");
    CHECK(decoded.localMasks == state.localMasks && decoded.schemaVersion == 28u, "RFB1 must round-trip the raster component");

    CanonicalEditState older = state;
    older.schemaVersion = 22u;
    REQUIRE(decode(tlv::encodeFullSnapshot(older), decoded), "the encoder must raise the version for raster content");
    CHECK(decoded.schemaVersion == 28u, "raster snapshots carry schema 28");

    const auto declared = [&](uint32_t version) {
        tlv::FrameBuilder builder(tlv::FrameOp::FullSnapshot, tlv::FrameMode::Sdr);
        builder.addU32(tlv::Tag::SchemaVersion, version);
        builder.addLocalMasks(state.localMasks);
        return builder.build();
    };
    CHECK(decode(declared(28u), decoded) && !decode(declared(27u), decoded), "a frame declaring schema 27 must not carry raster");

    CanonicalEditState unlabelled = state;
    unlabelled.localMasks.layers[0].components[0].raster.source.clear();
    REQUIRE(decode(tlv::encodeFullSnapshot(unlabelled), decoded), "a zero-length source label must decode");
    CHECK(decoded.localMasks == unlabelled.localMasks &&
          !rasterMaskToJson(rasterMaskToEdit(decoded.localMasks.layers[0].components[0].raster)).contains("source"),
          "a zero-length source label means no source");

    // 手工拼 kind=6 之后的字节，锁定字段顺序与小端布局。
    std::vector<uint8_t> tail;
    appendRasterMaskBlob(tail, state.localMasks.layers[0].components[0].raster);
    std::vector<uint8_t> expected = {4, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0x48, 0x41,
                                     0, 0, 0x80, 0x3E, 0, 0, 0, 0x3F, 0, 0, 0x40, 0x3F, 0, 0, 0x80, 0x3F, 22, 0, 0, 0};
    const std::string source = "apple-vision/subject/1", data = k4x3;
    expected.insert(expected.end(), source.begin(), source.end());
    expected.insert(expected.end(), {static_cast<uint8_t>(data.size()), 0, 0, 0});
    expected.insert(expected.end(), data.begin(), data.end());
    CHECK(tail == expected, "raster payload layout: width, height, feather, rect, source label, data length, data");
    for (size_t size = 0; size < tail.size(); ++size) {
        size_t pos = 0;
        RasterMaskBudget budget;
        RasterMask out;
        if (decodeRasterMaskBlob(tail.data(), size, pos, budget, out)) {
            CHECK(false, "payload truncated to " + std::to_string(size) + " bytes must be rejected");
        }
    }
    const auto decodes = [&](const std::vector<uint8_t>& payload) {
        size_t pos = 0;
        RasterMaskBudget budget;
        RasterMask out;
        return decodeRasterMaskBlob(payload.data(), payload.size(), pos, budget, out) && pos == payload.size();
    };
    CHECK(decodes(tail), "the payload itself decodes");
    for (const auto& bytes : {std::array<uint8_t, 4>{0, 0, 0xC0, 0x7F}, {0, 0, 0x80, 0x3E}, {0, 0, 0, 0x40}, {0, 0, 0x80, 0xBF}}) {
        std::vector<uint8_t> bad = tail;
        std::copy(bytes.begin(), bytes.end(), bad.begin() + 20);
        CHECK(!decodes(bad), "a payload whose right edge is NaN, empty, above 1 or negative must be rejected");
    }
}

}

int main() {
    try {
        testCodec();
        testCAbi();
        testSampling();
        testSparseMaskAndRegions();
        testIdentity();
        testFeather();
        testRectSampling();
        testRectMatchesTheWholeMask();
        testFeatherOfFineRects();
        testJson();
        testTransfer();
        testLargestPhotoParses(); testStackLimits();
        testBinaryFrame();
    } catch (const std::exception& error) {
        std::cerr << "raster_mask_tests aborted: " << error.what() << '\n';
        return 1;
    }
    std::cout << "raster_mask_tests: " << rawlab::test::checkCount() << " checks, "
              << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
