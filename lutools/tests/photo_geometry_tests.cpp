#include "test_harness.h"
#include "domain/geometry/photo_geometry.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace sony2fuji;

namespace {

using rawlab::test::require;
bool same(const RGB& first, const RGB& second) {
    return first.r == second.r && first.g == second.g && first.b == second.b;
}

bool same(const ImageData& first, const ImageData& second) {
    return first.width == second.width && first.height == second.height &&
        first.pixels.size() == second.pixels.size() &&
        std::equal(first.pixels.begin(), first.pixels.end(), second.pixels.begin(),
            [](const RGB& a, const RGB& b) { return same(a, b); });
}

bool near(const ImageData& first, const ImageData& second) {
    if (first.width != second.width || first.height != second.height ||
        first.pixels.size() != second.pixels.size()) return false;
    for (size_t i = 0; i < first.pixels.size(); ++i) {
        const auto a = first.pixels[i], b = second.pixels[i];
        if (std::abs(a.r - b.r) > 4e-5f || std::abs(a.g - b.g) > 4e-5f ||
            std::abs(a.b - b.b) > 4e-5f) return false;
    }
    return true;
}

ImageData grid(int width = 7, int height = 5) {
    ImageData image(width, height);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        image.at(x, y) = RGB(float(y * width + x + 1), float(x + 1), float(y + 1));
    return image;
}

ImageData clockwise(const ImageData& source) {
    ImageData output(source.height, source.width);
    for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x)
        output.at(source.height - 1 - y, x) = source.at(x, y);
    return output;
}

ImageData flip(const ImageData& source, bool horizontal, bool vertical) {
    ImageData output(source.width, source.height);
    for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x)
        output.at(horizontal ? source.width - 1 - x : x,
            vertical ? source.height - 1 - y : y) = source.at(x, y);
    return output;
}

void integerTests() {
    GeometryOptions options;
    require(options.valid() && !options.active(), "Default geometry must be valid identity");
    const auto source = grid();
    auto image = source;
    const auto* storage = image.pixels.data();
    require(applyGeometry(image, options) == ErrorCode::Success && same(image, source) &&
        image.pixels.data() == storage, "Identity must preserve pixels and storage");
    auto rotated = source;
    for (int turns = 0; turns < 4; ++turns) {
        for (bool horizontal : {false, true}) for (bool vertical : {false, true}) {
            options.quarter_turns = turns;
            options.flip_horizontal = horizontal; options.flip_vertical = vertical;
            image = source;
            require(applyGeometry(image, options) == ErrorCode::Success &&
                same(image, flip(rotated, horizontal, vertical)), "Quarter-turn/flip order or pixels differ");
        }
        rotated = clockwise(rotated);
    }
    image = grid(1, 1); options.quarter_turns = 1;
    require(applyGeometry(image, options) == ErrorCode::Success && same(image, grid(1, 1)),
        "One-pixel integer geometry must preserve the pixel");
}

void cropTests() {
    const auto source = grid(8, 6);
    GeometryOptions options;
    options.crop_x = .25f; options.crop_y = .5f;
    options.crop_width = .5f; options.crop_height = .25f;
    auto image = source;
    require(applyGeometry(image, options) == ErrorCode::Success && image.width == 4 && image.height == 2,
        "Asymmetric crop dimensions must use floor start/ceil end");
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x)
        require(same(image.at(x, y), source.at(x + 2, y + 3)), "Integer crop must copy exact pixels");
    options = GeometryOptions{};
    options.crop_x = .9f; options.crop_y = .9f;
    options.crop_width = .1f; options.crop_height = .1f;
    image = source;
    require(applyGeometry(image, options) == ErrorCode::Success && image.width == 1 && image.height == 1 &&
        same(image.at(0, 0), source.at(7, 5)), "Last-pixel crop must include the requested edge");
    options = GeometryOptions{};
    options.crop_x = .125f; options.crop_width = .000001f;
    options.crop_y = .5f; options.crop_height = .000001f;
    image = source;
    require(applyGeometry(image, options) == ErrorCode::Success && image.width == 1 && image.height == 1 &&
        same(image.at(0, 0), source.at(1, 3)), "Subpixel crop must retain the covering pixel");
    options.crop_x = .5f; options.crop_y = .5f;
    options.crop_width = options.crop_height = std::numeric_limits<float>::denorm_min();
    image = source;
    require(applyGeometry(image, options) == ErrorCode::Success && image.width == 1 && image.height == 1 &&
        same(image.at(0, 0), source.at(4, 3)), "Positive crop too small for double addition must retain one pixel");
    options = GeometryOptions{};
    options.crop_x = .2f; options.crop_width = .8f;
    options.crop_y = .2f; options.crop_height = .8f;
    image = source;
    require(options.valid() && applyGeometry(image, options) == ErrorCode::Success &&
        image.width == 7 && image.height == 5 && same(image.at(6, 4), source.at(7, 5)),
        "Float UI boundary sums must retain the right and bottom edges");
    options.crop_width = .8000005f; options.crop_height = .8000005f;
    image = source;
    require(options.valid() && applyGeometry(image, options) == ErrorCode::Success &&
        image.width == 7 && image.height == 5 && same(image.at(6, 4), source.at(7, 5)),
        "Accepted edge tolerance must clamp into the image canvas");
    options = GeometryOptions{};
    options.quarter_turns = 1; options.flip_horizontal = true;
    options.crop_x = .5f; options.crop_width = .5f;
    options.crop_y = .25f; options.crop_height = .25f;
    const auto oriented = flip(clockwise(source), true, false);
    image = source;
    require(applyGeometry(image, options) == ErrorCode::Success && image.width == 3 && image.height == 2,
        "Crop must refer to the rotated/flipped canvas");
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x)
        require(same(image.at(x, y), oriented.at(x + 3, y + 2)), "Post-orientation crop coordinates differ");
}

void angleTests() {
    const auto source = grid(17, 11);
    for (float angle : {-45.f, -30.f, -1.f, 1.f, 30.f, 45.f}) {
        GeometryOptions options; options.straighten_degrees = angle;
        auto image = source;
        require(applyGeometry(image, options) == ErrorCode::Success && image.width <= source.width &&
            image.height <= source.height && image.width > 0 && image.height > 0,
            "Straighten must produce a smaller valid canvas");
        const double radians = double(angle) * 3.14159265358979323846 / 180;
        const double cosine = std::cos(radians), sine = std::sin(radians);
        // G/B store affine x/y coordinates; bilinear interpolation must retain
        // the inverse-rotated coordinate exactly within float rounding.
        for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
            const double dx = x - (image.width - 1) * .5;
            const double dy = y - (image.height - 1) * .5;
            const double sx = 8 + cosine * dx + sine * dy;
            const double sy = 5 - sine * dx + cosine * dy;
            const RGB pixel = image.at(x, y);
            require(sx >= -.5 && sx <= 16.5 && sy >= -.5 && sy <= 10.5,
                "Straightened pixel support must remain within the source edges");
            require(std::abs(pixel.g - (std::clamp(sx, 0.0, 16.0) + 1)) < 2e-5 &&
                std::abs(pixel.b - (std::clamp(sy, 0.0, 10.0) + 1)) < 2e-5,
                "Straighten must sample clockwise inverse coordinates bilinearly");
            require(pixel.r >= 1 && pixel.r <= 187 && std::isfinite(pixel.r),
                "Straighten must not introduce black or out-of-range samples");
        }
        options.crop_x = .25f; options.crop_width = .5f;
        options.crop_y = .25f; options.crop_height = .5f;
        auto cropped = source;
        require(applyGeometry(cropped, options) == ErrorCode::Success, "Straighten plus crop must succeed");
        const int left = int(std::floor(.25 * image.width)), top = int(std::floor(.25 * image.height));
        for (int y = 0; y < cropped.height; ++y) for (int x = 0; x < cropped.width; ++x)
            require(same(cropped.at(x, y), image.at(left + x, top + y)),
                "Crop after straighten must select the same samples without a second interpolation");
    }
    for (int turns = 0; turns < 4; ++turns) for (bool horizontal : {false, true}) for (bool vertical : {false, true}) {
        GeometryOptions options;
        options.quarter_turns = turns; options.flip_horizontal = horizontal; options.flip_vertical = vertical;
        options.straighten_degrees = 19;
        auto combined = source, oriented = source;
        for (int i = 0; i < turns; ++i) oriented = clockwise(oriented);
        oriented = flip(oriented, horizontal, vertical);
        require(applyGeometry(combined, options) == ErrorCode::Success, "Combined geometry must succeed");
        options.quarter_turns = 0; options.flip_horizontal = options.flip_vertical = false;
        // Reversing the interpolation direction changes float rounding, but
        // must not change the mapped coordinates or resample the image twice.
        require(applyGeometry(oriented, options) == ErrorCode::Success && near(combined, oriented),
            "Composed inverse must match lossless orientation followed by a single straighten");
    }
    ImageData flat(31, 21);
    std::fill(flat.pixels.begin(), flat.pixels.end(), RGB(2, -.25f, .1845f));
    GeometryOptions options; options.straighten_degrees = -37;
    require(applyGeometry(flat, options) == ErrorCode::Success, "Flat straighten must succeed");
    for (const auto& pixel : flat.pixels)
        require(same(pixel, RGB(2, -.25f, .1845f)), "Geometry must not clip negative or super-white values");
    auto tiny = grid(1, 1);
    require(applyGeometry(tiny, options) == ErrorCode::Success && same(tiny, grid(1, 1)),
        "One-pixel straighten must preserve its edge support");
}

void invalidTests() {
    const auto source = grid();
    auto rejected = [&](const GeometryOptions& options) {
        auto image = source;
        require(!options.valid() && applyGeometry(image, options) == ErrorCode::InvalidFormat && same(image, source),
            "Invalid geometry must reject atomically");
    };
    for (auto field : {&GeometryOptions::crop_x, &GeometryOptions::crop_y,
        &GeometryOptions::crop_width, &GeometryOptions::crop_height, &GeometryOptions::straighten_degrees}) {
        for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity()}) {
            GeometryOptions options; options.*field = bad; rejected(options);
        }
    }
    for (float bad : {-.01f, 1.f, 2.f}) {
        GeometryOptions options; options.crop_x = bad; rejected(options);
        options = GeometryOptions{}; options.crop_y = bad; rejected(options);
    }
    for (float bad : {-.01f, 0.f, 1.01f}) {
        GeometryOptions options; options.crop_width = bad; rejected(options);
        options = GeometryOptions{}; options.crop_height = bad; rejected(options);
    }
    for (int turns : {-1, 4}) { GeometryOptions options; options.quarter_turns = turns; rejected(options); }
    for (float angle : {-45.01f, 45.01f}) { GeometryOptions options; options.straighten_degrees = angle; rejected(options); }
    GeometryOptions options; options.crop_x = .75f; options.crop_width = .5f; rejected(options);
    options = GeometryOptions{}; options.crop_y = .75f; options.crop_height = .5f; rejected(options);
    options = GeometryOptions{}; options.crop_x = .2f; options.crop_width = .8000011f; rejected(options);
    options = GeometryOptions{}; options.crop_y = .2f; options.crop_height = .8000011f; rejected(options);
    ImageData empty;
    require(applyGeometry(empty, GeometryOptions{}) == ErrorCode::InvalidFormat && empty.pixels.empty(),
        "Empty image must reject without mutation");
    auto damaged = source; damaged.pixels.pop_back();
    const auto previous = damaged;
    require(applyGeometry(damaged, GeometryOptions{}) == ErrorCode::InvalidFormat && same(damaged, previous),
        "Mismatched pixel count must reject without mutation");
    damaged = source; damaged.width = -1;
    require(applyGeometry(damaged, GeometryOptions{}) == ErrorCode::InvalidFormat && damaged.width == -1,
        "Negative image dimensions must reject without mutation");
}

void largeParallelAndRoiTests() {
    // >= 65536 pixels exercises parallelRowRanges in copyInteger, resample, applyGeometryTo, and applyGeometryROI.
    constexpr int W = 320, H = 256;
    const auto source = grid(W, H);

    // 1. Identity copy via applyGeometryTo
    {
        ImageData dst;
        require(applyGeometryTo(source, dst, GeometryOptions{}) == ErrorCode::Success && same(dst, source),
            "applyGeometryTo identity must copy exact pixels");
    }

    // 2. All 4 quarter turns x flips x crop on >65536 image via applyGeometryTo vs applyGeometry
    for (int turns : {0, 1, 2, 3}) {
        for (bool fh : {false, true}) {
            GeometryOptions opts;
            opts.quarter_turns = turns;
            opts.flip_horizontal = fh;
            opts.flip_vertical = (turns % 2 == 1);
            opts.crop_x = 0.1f;
            opts.crop_y = 0.15f;
            opts.crop_width = 0.75f;
            opts.crop_height = 0.7f;
            ImageData viaTo;
            ImageData viaInPlace = source;
            require(applyGeometryTo(source, viaTo, opts) == ErrorCode::Success,
                "Large parallel applyGeometryTo integer geometry must succeed");
            require(applyGeometry(viaInPlace, opts) == ErrorCode::Success,
                "Large parallel applyGeometry integer geometry must succeed");
            require(same(viaTo, viaInPlace),
                "applyGeometryTo must match applyGeometry bit-for-bit on large integer geometry");
        }
    }

    // 3. Large straighten + perspective (resample parallelRowRanges)
    {
        GeometryOptions opts;
        opts.quarter_turns = 1;
        opts.straighten_degrees = 12.5f;
        opts.perspective_horizontal = 0.15f;
        opts.perspective_vertical = -0.1f;
        ImageData viaTo;
        ImageData viaInPlace = source;
        require(applyGeometryTo(source, viaTo, opts) == ErrorCode::Success &&
            applyGeometry(viaInPlace, opts) == ErrorCode::Success &&
            same(viaTo, viaInPlace),
            "Large parallel resample must succeed and match between applyGeometryTo and applyGeometry");
    }

    // 4. applyGeometryROI at >65536 pixels (inactive 1:1, inactive scaled, active 1:1, active scaled)
    {
        const RoiSubRect fullRect{0, 0, W, H};
        OutputRoiPlan plan1to1{W, H, 0, 0, W, H, W, H};
        const auto roiIdentity = applyGeometryROI(source, fullRect, W, H, GeometryOptions{}, plan1to1);
        require(same(roiIdentity, source), "Large parallel applyGeometryROI 1:1 identity must match source");

        OutputRoiPlan planScaled{W, H, 0, 0, W, H, 280, 240};
        const auto roiScaled = applyGeometryROI(source, fullRect, W, H, GeometryOptions{}, planScaled);
        require(roiScaled.width == 280 && roiScaled.height == 240 && std::isfinite(roiScaled.at(140, 120).r),
            "Large parallel applyGeometryROI scaled inactive must produce finite output");

        GeometryOptions activeOpts;
        activeOpts.straighten_degrees = 7.0f;
        const auto fullCanvas = geometryOutputSize(W, H, activeOpts);
        ImageData fullExpected = source;
        require(applyGeometry(fullExpected, activeOpts) == ErrorCode::Success, "Full expected geometry must succeed");
        OutputRoiPlan activePlan1to1{fullCanvas.first, fullCanvas.second, 0, 0, fullCanvas.first, fullCanvas.second,
            fullCanvas.first, fullCanvas.second};
        const auto roiActive = applyGeometryROI(source, fullRect, W, H, activeOpts, activePlan1to1);
        require(near(roiActive, fullExpected),
            "Large parallel applyGeometryROI active 1:1 must match full applyGeometry");

        OutputRoiPlan activePlanScaled{fullCanvas.first, fullCanvas.second, 0, 0, fullCanvas.first, fullCanvas.second,
            260, 260};
        const auto roiActiveScaled = applyGeometryROI(source, fullRect, W, H, activeOpts, activePlanScaled);
        require(roiActiveScaled.width == 260 && roiActiveScaled.height == 260 &&
            std::isfinite(roiActiveScaled.at(130, 130).r),
            "Large parallel applyGeometryROI active scaled must produce finite output");
    }
}

} // namespace

int main() {
    try {
        integerTests(); cropTests(); angleTests(); invalidTests(); largeParallelAndRoiTests();
        std::cout << "PASS: " << rawlab::test::checkCount() << " geometry rawlab::test::checkCount() (identity, orientation, crop, straighten, validation)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL after " << rawlab::test::checkCount() << " geometry rawlab::test::checkCount(): " << error.what() << '\n';
        return 1;
    }
}
