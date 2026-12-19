#include "test_harness.h"
#include "raw_quality_scenes.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "sony2fuji/raw_processor.h"
#include <libraw/libraw.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <climits>
#include <cstring>
#include <string>
#include <vector>

using namespace sony2fuji;

namespace {
using rawlab::test::requirePass;
ImageData reference(const std::string& path, int quality, bool halfSize = false,
                    int fbdd = 0, const std::array<float,4>* customWB = nullptr) {
    auto raw = std::make_unique<LibRaw>();
    auto& params = raw->imgdata.params;
    params.use_camera_matrix = 3;
    params.use_camera_wb = customWB ? 0 : 1;
    params.use_auto_wb = 0;
    if (customWB) std::copy(customWB->begin(), customWB->end(), params.user_mul);
    requirePass(raw->open_file(path.c_str()) == LIBRAW_SUCCESS && raw->unpack() == LIBRAW_SUCCESS,
          "reference unpacks generated RAW");
    raw->adjust_to_raw_inset_crop(3);
    params.user_qual = quality;
    params.half_size = halfSize;
    params.fbdd_noiserd = fbdd;
    params.output_color = 0;
    params.output_bps = 16;
    params.no_auto_bright = 1;
    params.no_auto_scale = 0;
    params.adjust_maximum_thr = 0;
    params.highlight = 2;
    params.gamm[0] = params.gamm[1] = 1;
    params.bright = 1;
    params.exp_correc = 0;
    requirePass(raw->dcraw_process() == LIBRAW_SUCCESS, "reference processes explicit demosaic choice");
    const auto& data = raw->imgdata;
    const int width = data.sizes.iwidth, height = data.sizes.iheight;
    ImageData image(data.sizes.flip & 4 ? height : width, data.sizes.flip & 4 ? width : height);
    const float scale = 1.f / (65535.f * data.color.pre_mul[1]);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        int row = y, col = x;
        if (data.sizes.flip & 4) std::swap(row, col);
        if (data.sizes.flip & 2) row = height - 1 - row;
        if (data.sizes.flip & 1) col = width - 1 - col;
        const auto& value = data.image[size_t(row)*width+col];
        float rgb[3]{};
        for (int dst = 0; dst < 3; ++dst) for (int c = 0; c < data.idata.colors; ++c)
            rgb[dst] += data.color.rgb_cam[dst][c] * value[c] * scale;
        image.at(x,y) = {rgb[0], rgb[1], rgb[2]};
    }
    return image;
}

double maxDifference(const ImageData& a, const ImageData& b) {
    requirePass(a.pixels.size() == b.pixels.size(), "compared images have the same size");
    double maximum = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i)
        maximum = std::max({maximum, std::abs(double(a.pixels[i].r) - b.pixels[i].r),
                            std::abs(double(a.pixels[i].g) - b.pixels[i].g),
                            std::abs(double(a.pixels[i].b) - b.pixels[i].b)});
    return maximum;
}

void samePixels(const ImageData& actual, const ImageData& expected, const char* message) {
    requirePass(actual.width == expected.width && actual.height == expected.height &&
          actual.pixels.size() == expected.pixels.size(), "demosaic dimensions match");
    double maximum = 0;
    bool finite = true;
    for (size_t i = 0; i < expected.pixels.size(); ++i) {
        const float a[] = {actual.pixels[i].r, actual.pixels[i].g, actual.pixels[i].b};
        const float b[] = {expected.pixels[i].r, expected.pixels[i].g, expected.pixels[i].b};
        for (int c = 0; c < 3; ++c) {
            finite = finite && std::isfinite(a[c]) && std::isfinite(b[c]);
            maximum = std::max(maximum, std::abs(double(a[c])-b[c]));
        }
    }
    std::cout << "Maximum pixel error: " << maximum << '\n';
    requirePass(finite && maximum <= 2e-6, message);
}

ImageData process(RAWProcessor& processor, const RAWProcessOptions& options) {
    ImageData image;
    requirePass(processor.process(options, image) == ErrorCode::Success, "production processes RAW");
    return image;
}

// ---- v4 capture sharpening (WP2 D-W2-5/6/7) ----

bool identical(const ImageData& a, const ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) return false;
    return std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(RGB)) == 0;
}

RAWProcessOptions v4Options(bool sharpen) {
    RAWProcessOptions options;
    options.applyBaselineExposure = false;
    options.bayerDemosaic = BayerDemosaicMethod::AAHD;
    options.captureSharpening = sharpen;
    return options;
}

struct TempFile {
    std::filesystem::path path;
    explicit TempFile(const std::string& name)
        : path(std::filesystem::temp_directory_path() / ("rawlab-capture-" + std::to_string(uintptr_t(this)) + "-" + name)) {}
    ~TempFile() { std::error_code ignored; std::filesystem::remove(path, ignored); }
};

// LibRaw 自己判定的高光混合像素（highlight=2：任一通道大于 65535·min pre_mul），在混合前记录。
// 旧版过曝保护用的就是这组像素；测试用它证明暖色区落在旧门槛之上。
std::vector<uint8_t>* gBlendSet = nullptr;
void recordBlendSet(void* context) {
    const auto& data = static_cast<LibRaw*>(context)->imgdata;
    const int width = data.sizes.iwidth, height = data.sizes.iheight, colors = data.idata.colors;
    int clip = INT_MAX;
    for (int c = 0; c < colors; ++c) clip = std::min(clip, int(65535.f * data.color.pre_mul[c]));
    gBlendSet->assign(size_t(width) * height, 0);
    for (size_t i = 0; i < gBlendSet->size(); ++i)
        for (int c = 0; c < colors; ++c) if (data.image[i][c] > clip) { (*gBlendSet)[i] = 1; break; }
}

struct BlendProbe : LibRaw {
    void record() { callbacks.post_interpolate_cb = &recordBlendSet; }
};

std::vector<uint8_t> blendSet(const std::string& path, int& width, int& height) {
    std::vector<uint8_t> set;
    auto raw = std::make_unique<BlendProbe>();
    auto& params = raw->imgdata.params;
    params.use_camera_matrix = 3;
    params.use_camera_wb = 1;
    requirePass(raw->open_file(path.c_str()) == LIBRAW_SUCCESS && raw->unpack() == LIBRAW_SUCCESS, "blend reference unpacks");
    raw->adjust_to_raw_inset_crop(3);
    params.user_qual = 12;
    params.output_color = 0;
    params.output_bps = 16;
    params.no_auto_bright = 1;
    params.adjust_maximum_thr = 0;
    params.highlight = 2;
    params.gamm[0] = params.gamm[1] = 1;
    gBlendSet = &set;
    raw->record();
    requirePass(raw->dcraw_process() == LIBRAW_SUCCESS, "blend reference processes");
    gBlendSet = nullptr;
    width = raw->imgdata.sizes.iwidth;
    height = raw->imgdata.sizes.iheight;
    return set;
}

// 合成 DNG 的白电平 65535、黑电平 0：按 maximum − 0.5% ×（maximum − black）算出的最低饱和码。
constexpr uint16_t kSaturationCode = 65208;
static_assert(200 * int64_t(kSaturationCode) + 65535 >= 200 * int64_t(65535) &&
              200 * int64_t(kSaturationCode - 1) + 65535 < 200 * int64_t(65535), "margin code");

bool inClipDisk(int x, int y) {
    const double dx = x - 190, dy = y - 128;
    return dx * dx + dy * dy < 40 * 40;
}

struct ClipGuardResult {
    size_t saturated = 0, guarded = 0, region = 0, regionBlended = 0, regionChanged = 0;
};

// 写出 CFA、v4 开/关各解码一次：报告的过曝像素必须正好是 3×3 邻域内有饱和样本的像素，外扩 3 像素内逐位不变，
// 远处纹理照常锐化；另统计左侧区域内部（离边界 8 像素以上）被锐化的像素。
// 处理器在临时文件之后构造、先析构：Windows 上文件仍被打开时删不掉。
ClipGuardResult checkClipGuard(const std::string& name, const std::vector<uint16_t>& cfa, int width, int height,
                               int regionEnd, bool withBlend) {
    TempFile file(name);
    rawlab::quality::writeCfaDng(file.path, cfa, width, height);
    RAWProcessor processor;
    requirePass(processor.loadFile(file.path.u8string()) == ErrorCode::Success, "load clipped Bayer scene");
    const auto off = process(processor, v4Options(false));
    const auto on = process(processor, v4Options(true));
    const auto report = processor.getCaptureSharpeningReport();
    requirePass(width == on.width && height == on.height, "synthetic scene is not rotated");
    ClipGuardResult result;
    std::vector<uint8_t> saturated(cfa.size(), 0);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        bool any = false;
        for (int yy = std::max(0, y - 1); yy <= std::min(height - 1, y + 1); ++yy)
            for (int xx = std::max(0, x - 1); xx <= std::min(width - 1, x + 1); ++xx)
                any = any || cfa[size_t(yy) * width + xx] >= kSaturationCode;
        saturated[size_t(y) * width + x] = any;
        result.saturated += any;
    }
    requirePass(report.applied && report.clippedPixels == result.saturated,
                "the stage guards exactly the pixels with a saturated raw sample in their 3x3 neighbourhood");
    std::vector<uint8_t> blended;
    if (withBlend) {
        int blendWidth = 0, blendHeight = 0;
        blended = blendSet(file.path.u8string(), blendWidth, blendHeight);
        requirePass(blendWidth == width && blendHeight == height, "blend reference has the same geometry");
    }
    size_t guardedChanged = 0, changedFar = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        bool nearClip = false;
        for (int dy = -3; dy <= 3 && !nearClip; ++dy) for (int dx = -3; dx <= 3 && !nearClip; ++dx) {
            const int xx = x + dx, yy = y + dy;
            nearClip = dx * dx + dy * dy <= 9 && xx >= 0 && yy >= 0 && xx < width && yy < height && saturated[size_t(yy) * width + xx];
        }
        const size_t i = size_t(y) * width + x;
        const bool same = std::memcmp(&on.pixels[i], &off.pixels[i], sizeof(RGB)) == 0;
        if (nearClip) { ++result.guarded; guardedChanged += !same; }
        else if (!same) ++changedFar;
        if (x >= 8 && x < regionEnd - 8 && y >= 8 && y < height - 8) {
            ++result.region;
            result.regionBlended += withBlend && blended[i];
            result.regionChanged += !same;
        }
    }
    std::cout << "clip guard: saturated " << result.saturated << ", guarded " << result.guarded << ", changed far "
              << changedFar << "; region " << result.region << ", blended " << result.regionBlended << ", sharpened "
              << result.regionChanged << '\n';
    requirePass(guardedChanged == 0, "no pixel within 3 px of a saturated raw sample changes");
    requirePass(result.guarded > result.saturated && changedFar > 1000, "guard is local; texture elsewhere is sharpened");
    return result;
}

void captureSharpeningScope() {
    using detail::captureSharpeningSource;
    requirePass(captureSharpeningSource(true, false, false) && captureSharpeningSource(false, true, false),
                "plain Bayer and X-Trans are in the capture-sharpening scope");
    requirePass(!captureSharpeningSource(true, false, true) && !captureSharpeningSource(false, false, true),
                "Fuji SuperCCD stays out of scope (no sample to validate the diagonal layout)");
    requirePass(!captureSharpeningSource(false, false, false),
                "four-colour CFA, LinearRaw and Foveon (neither Bayer nor X-Trans) stay out of scope");
}

// 真实相机的几何与黑电平。DNG 的 ActiveArea 从第 1 行、第 1 列开始（奇数偏移）；LibRaw 把 Bayer 的边距调成偶数
// （此处为 2、2）并相应平移 CFA 排列，黑电平图案仍按它的可见网格取。过曝保护必须用 LibRaw 减黑时的同一套
// 边距、颜色与黑电平。left 区每个样本正好等于该位置的饱和码，right 区差 1 个码；边距里的样本全部是 65535，
// 漏掉 top/left_margin 时就会读到它们。黑电平分两种：2×2 BlackLevelRepeatDim（每个位置不同，LibRaw 放在
// cblack 图案里）与单值 BlackLevel（LibRaw 放在 black 里）。
void geometryGuardCase(const std::string& name, const std::vector<rawlab::quality::detail::TiffTag>& blackTags,
                       const std::function<uint32_t(int row, int col)>& libRawBlack, bool expectPattern) {
    namespace q = rawlab::quality;
    using q::detail::TiffTag;
    constexpr int kTop = 1, kLeft = 1, kActive = 257, kRawW = kActive + 1, kRawH = kActive + 1;
    constexpr int kMargin = 2, kVisible = kActive - 1;  // LibRaw 调整后的边距与可见尺寸
    auto saturationCode = [](uint32_t black) { return uint32_t((199 * 65535u + black + 199) / 200); };
    std::vector<uint16_t> raw(size_t(kRawW) * kRawH, 65535);
    std::vector<uint8_t> saturatedSample(size_t(kVisible) * kVisible, 0);
    for (int y = 0; y < kVisible; ++y) for (int x = 0; x < kVisible; ++x) {
        const uint32_t black = libRawBlack(y, x);
        const uint32_t code = saturationCode(black);
        uint32_t value = black + 9000 + 3000 * ((x / 7 + y / 5) % 3);
        if (x >= 16 && x < 112 && y >= 16 && y < 240) value = code;            // 正好饱和
        else if (x >= 144 && x < 240 && y >= 16 && y < 240) value = code - 1;  // 差 1 个码
        saturatedSample[size_t(y) * kVisible + x] = value >= code;
        raw[size_t(y + kMargin) * kRawW + x + kMargin] = uint16_t(value);
    }
    std::vector<uint8_t> mask(saturatedSample.size(), 0);
    size_t expected = 0;
    for (int y = 0; y < kVisible; ++y) for (int x = 0; x < kVisible; ++x) {
        bool any = false;
        for (int yy = std::max(0, y - 1); yy <= std::min(kVisible - 1, y + 1); ++yy)
            for (int xx = std::max(0, x - 1); xx <= std::min(kVisible - 1, x + 1); ++xx)
                any = any || saturatedSample[size_t(yy) * kVisible + xx];
        mask[size_t(y) * kVisible + x] = any;
        expected += any;
    }
    TiffTag activeArea{50829, 4, 4, {}};
    for (uint32_t v : {uint32_t(kTop), uint32_t(kLeft), uint32_t(kTop + kActive), uint32_t(kLeft + kActive)})
        q::detail::put32(activeArea.data, v);
    auto tags = blackTags;
    tags.push_back(activeArea);
    TempFile file(name + ".dng");
    q::detail::writeDng(file.path, kRawW, kRawH, 1, 32803, raw, tags);
    {
        LibRaw probe;
        requirePass(probe.open_file(file.path.u8string().c_str()) == LIBRAW_SUCCESS && probe.unpack() == LIBRAW_SUCCESS,
                    name + ": DNG unpacks");
        const auto& c = probe.imgdata.rawdata.color;
        std::cout << name << ": margins " << probe.imgdata.sizes.top_margin << "," << probe.imgdata.sizes.left_margin
                  << " size " << probe.imgdata.sizes.width << "x" << probe.imgdata.sizes.height << " black " << c.black
                  << " cblack " << c.cblack[0] << "," << c.cblack[1] << "," << c.cblack[2] << "," << c.cblack[3]
                  << " pattern " << c.cblack[4] << "x" << c.cblack[5] << '\n';
        requirePass(probe.imgdata.sizes.top_margin == kMargin && probe.imgdata.sizes.left_margin == kMargin &&
                    probe.imgdata.sizes.width == kVisible && probe.imgdata.sizes.height == kVisible,
                    name + ": LibRaw evens the odd ActiveArea offset");
        bool sameBlack = true;
        for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
            uint32_t black = c.black + c.cblack[probe.COLOR(y, x)];
            if (c.cblack[4] && c.cblack[5]) black += c.cblack[6 + (y % c.cblack[4]) * c.cblack[5] + x % c.cblack[5]];
            sameBlack = sameBlack && black == libRawBlack(y, x);
        }
        requirePass(sameBlack && (c.cblack[4] == 2) == expectPattern && (c.black != 0) != expectPattern,
                    name + ": LibRaw holds the black level where the test expects it");
    }
    RAWProcessor processor;
    requirePass(processor.loadFile(file.path.u8string()) == ErrorCode::Success, name + ": load");
    const auto off = process(processor, v4Options(false));
    const auto on = process(processor, v4Options(true));
    const auto report = processor.getCaptureSharpeningReport();
    std::cout << name << ": expected " << expected << ", reported " << report.clippedPixels << '\n';
    requirePass(on.width == kVisible && on.height == kVisible, name + ": decode covers the visible area");
    requirePass(report.applied && report.clippedPixels == expected,
                name + ": the guard reads samples at LibRaw's margins with each sample's own black level");
    size_t guardedChanged = 0;
    for (int y = 0; y < kVisible; ++y) for (int x = 0; x < kVisible; ++x) {
        bool nearClip = false;
        for (int dy = -3; dy <= 3 && !nearClip; ++dy) for (int dx = -3; dx <= 3 && !nearClip; ++dx) {
            const int xx = x + dx, yy = y + dy;
            nearClip = dx * dx + dy * dy <= 9 && xx >= 0 && yy >= 0 && xx < kVisible && yy < kVisible && mask[size_t(yy) * kVisible + xx];
        }
        if (nearClip)
            guardedChanged += std::memcmp(&on.pixels[size_t(y) * kVisible + x], &off.pixels[size_t(y) * kVisible + x], sizeof(RGB)) != 0;
    }
    requirePass(guardedChanged == 0, name + ": no pixel next to the saturated block changes");
}

void sensorGeometryGuardChecks() {
    namespace q = rawlab::quality;
    using q::detail::TiffTag;
    constexpr uint32_t kPattern[4] = {16000, 20000, 24000, 28000};
    TiffTag pattern{50714, 4, 4, {}};
    for (uint32_t v : kPattern) q::detail::put32(pattern.data, v);
    geometryGuardCase("black-pattern", {q::detail::shorts(50713, {2, 2}), pattern},
                      [&](int row, int col) { return kPattern[(row % 2) * 2 + col % 2]; }, true);
    TiffTag single{50714, 4, 1, {}};
    q::detail::put32(single.data, 20000);
    geometryGuardCase("black-level", {q::detail::shorts(50713, {1, 1}), single}, [](int, int) { return 20000u; }, false);
}

void captureSharpeningChecks(const std::string& linearPath) {
    namespace q = rawlab::quality;
    captureSharpeningScope();
    // ISO 6400 量级的自然纹理，足够噪声模型取到平坦样块。
    TempFile texture("texture.dng");
    const auto scene = q::noisyCfaScene(q::detail::naturalTexture(), 7711);
    q::writeCfaDng(texture.path, q::mosaicRggb(scene, q::kAsShotNeutral), scene.width, scene.height);
    RAWProcessor processor;
    requirePass(processor.loadFile(texture.path.u8string()) == ErrorCode::Success, "load generated Bayer texture");
    const auto off = process(processor, v4Options(false));
    const auto offReport = processor.getCaptureSharpeningReport();
    requirePass(!offReport.requested && !offReport.applied, "toggle off never runs the stage");
    samePixels(off, reference(texture.path.u8string(), 12), "v4 with capture sharpening off is plain LibRaw AAHD");
    const float offBaseline = processor.getBaselineExposureEV(), offPreview = processor.getPreviewExposureEV();
    const auto on = process(processor, v4Options(true));
    const auto onReport = processor.getCaptureSharpeningReport();
    requirePass(onReport.requested && onReport.eligible && onReport.applied && onReport.noiseTiles > 0,
                "toggle on sharpens a full-size Bayer decode");
    requirePass(!identical(on, off), "capture sharpening changes Bayer pixels");
    requirePass(processor.getBaselineExposureEV() == offBaseline && processor.getPreviewExposureEV() == offPreview,
                "exposure anchor is measured before sharpening");
    float evOff = 0, evOn = 0;
    requirePass(processor.estimatePreviewExposure(v4Options(false), evOff) == ErrorCode::Success &&
                processor.estimatePreviewExposure(v4Options(true), evOn) == ErrorCode::Success && evOff == evOn,
                "preview exposure estimate does not depend on the toggle");
    requirePass(identical(process(processor, v4Options(true)), on), "capture sharpening is deterministic");

    auto halfOff = v4Options(false), halfOn = v4Options(true);
    halfOff.halfSize = halfOn.halfSize = true;
    const auto proxy = process(processor, halfOff);
    requirePass(identical(process(processor, halfOn), proxy) && !processor.getCaptureSharpeningReport().eligible,
                "half-size WB-drag proxy skips the stage");
    requirePass(identical(process(processor, v4Options(true)), on) && processor.getCaptureSharpeningReport().applied,
                "the exact decode after the proxy is sharpened again");
    // halfSize 与 FBDD 同时请求时 LibRaw 实际走整幅解码（FBDD 优先），照常锐化，结果与不带 halfSize 的整幅解码相同。
    auto fbddFull = v4Options(true);
    fbddFull.rawNoiseReduction = 1;
    auto fbddHalf = fbddFull;
    fbddHalf.halfSize = true;
    const auto fbddSharpened = process(processor, fbddFull);
    requirePass(processor.getCaptureSharpeningReport().applied, "an FBDD full decode is sharpened");
    requirePass(identical(process(processor, fbddHalf), fbddSharpened) && processor.getCaptureSharpeningReport().applied,
                "halfSize with FBDD is a full decode and is sharpened like one");

    RAWBayerSource source;
    requirePass(processor.readBayerSource(v4Options(false), source) == ErrorCode::Success, "read Bayer source for AI override");
    RAWBayerOverride replacement;
    replacement.width = source.width;
    replacement.height = source.height;
    replacement.normalizedMosaic.resize(source.pixels.size());
    for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x) {
        const float black = source.black[size_t(source.pattern[size_t((y % 2) * 2 + x % 2)])];
        replacement.normalizedMosaic[size_t(y) * source.width + x] =
            std::clamp((source.pixels[size_t(y) * source.width + x] - black) / (source.white - black), 0.f, 1.f);
    }
    auto aiOff = v4Options(false), aiOn = v4Options(true);
    aiOff.bayerOverride = aiOn.bayerOverride = &replacement;
    const auto aiPlain = process(processor, aiOff);
    requirePass(identical(process(processor, aiOn), aiPlain) && !processor.getCaptureSharpeningReport().eligible,
                "an active AI Bayer replacement skips the stage");
    // AI 强度为 0 时替换不改像素，但 AI 仍是细节阶段：同样不锐化，输出就是普通 v4 解码。
    replacement.blend = 0;
    requirePass(identical(process(processor, aiOn), off) && !processor.getCaptureSharpeningReport().eligible,
                "an AI Bayer replacement at strength 0 also skips the stage");

    // 过曝保护只看传感器真实饱和。场景一：左侧暖色纹理平衡后 R > 1，落在 LibRaw 高光混合门槛之上，但原始样本都
    // 低于白电平，必须照常锐化；右侧圆盘的原始样本全部达到白电平。
    const auto base = q::detail::naturalTexture();
    const int width = base.width, height = base.height;
    constexpr int kWarmEnd = 112;
    constexpr std::array<double, 3> kWarmLow{1.3, .45, .25}, kWarmSpan{.45, .35, .25};
    constexpr double kNoiseA = (.02 * .02 - .004 * .004) / .18, kNoiseB = .004 * .004;
    std::vector<uint16_t> cfa(size_t(width) * height);
    q::DetRng noise(7712);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const size_t i = size_t(y) * width + x;
        const int c = q::cfaChannel(x, y);
        if (inClipDisk(x, y)) { cfa[i] = 65535; continue; }
        const double t = base.balanced[i][size_t(c)] / q::kMaxSceneBalanced;
        const double balanced = x < kWarmEnd ? kWarmLow[size_t(c)] + kWarmSpan[size_t(c)] * t : base.balanced[i][size_t(c)];
        const double raw = balanced * q::kAsShotNeutral[size_t(c)];
        // 未饱和区域的样本上限 0.95，饱和样本只来自圆盘。
        cfa[i] = q::detail::encodeSample(std::clamp(raw + std::sqrt(kNoiseA * raw + kNoiseB) * noise.normal(), 0., .95));
    }
    const auto warm = checkClipGuard("clipped.dng", cfa, width, height, kWarmEnd, true);
    requirePass(warm.saturated > 4000, "the white disk is marked");
    requirePass(warm.regionBlended * 10 >= warm.region * 9, "the warm region is above LibRaw's highlight blend threshold");
    requirePass(warm.regionChanged > 1000, "bright unclipped colours above the blend threshold are sharpened");

    // 场景二：右侧圆盘停在 maximum 之下的平台码（像索尼有损压缩把饱和解成 16372），落在 0.5% 余量内，必须保护；
    // 左侧明亮纹理的样本最高只到余量下沿之下一个码，必须照常锐化。
    constexpr uint16_t kPlateau = 65490, kBelowMargin = kSaturationCode - 1;
    constexpr double kLowNoiseA = (.006 * .006 - .001 * .001) / .18, kLowNoiseB = .001 * .001;
    double brightest = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < kWarmEnd; ++x)
        brightest = std::max(brightest, base.balanced[size_t(y) * width + x][size_t(q::cfaChannel(x, y))]);
    size_t nearMargin = 0;
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const size_t i = size_t(y) * width + x;
        const int c = q::cfaChannel(x, y);
        if (inClipDisk(x, y)) { cfa[i] = kPlateau; continue; }
        const double t = base.balanced[i][size_t(c)] / brightest;
        const double raw = x < kWarmEnd ? .74 + .28 * t : base.balanced[i][size_t(c)] * q::kAsShotNeutral[size_t(c)];
        const double sample = raw + std::sqrt(kLowNoiseA * raw + kLowNoiseB) * noise.normal();
        cfa[i] = std::min(kBelowMargin, q::detail::encodeSample(std::clamp(sample, 0., 1.)));
        nearMargin += x < kWarmEnd && cfa[i] + 328 >= kSaturationCode;
    }
    requirePass(nearMargin > 100, "the bright texture reaches the 0.5 % band just below the margin");
    const auto margin = checkClipGuard("plateau.dng", cfa, width, height, kWarmEnd, false);
    requirePass(margin.saturated > 4000, "a plateau inside the margin below maximum is marked");
    requirePass(margin.regionChanged > 1000, "bright texture just outside the margin is sharpened");

    requirePass(processor.loadFile(linearPath) == ErrorCode::Success, "load LinearRaw");
    requirePass(identical(process(processor, v4Options(true)), process(processor, v4Options(false))) &&
                !processor.getCaptureSharpeningReport().eligible, "LinearRaw is out of scope and byte-identical");
}

// No SuperCCD sample is available, so the quality choice is checked below the decoder.
void qualitySelectionChecks() {
    using detail::libRawBayerQuality;
    requirePass(libRawBayerQuality(true, false, BayerDemosaicMethod::AAHD) == 12, "ordinary Bayer AAHD sends user_qual 12");
    requirePass(libRawBayerQuality(true, false, BayerDemosaicMethod::DualAAHDVNG) == 12,
                "the v4 dual demosaic hooks LibRaw's AAHD selection (user_qual 12)");
    requirePass(libRawBayerQuality(true, true, BayerDemosaicMethod::AAHD) == 1 &&
                    libRawBayerQuality(true, true, BayerDemosaicMethod::DualAAHDVNG) == 1,
                "Fuji SuperCCD keeps VNG instead of AAHD or the dual demosaic");
    requirePass(libRawBayerQuality(true, true, BayerDemosaicMethod::VNG) == 1 &&
                    libRawBayerQuality(true, true, BayerDemosaicMethod::DHT) == 11 &&
                    libRawBayerQuality(true, true, BayerDemosaicMethod::Legacy) == -1,
                "SuperCCD keeps the other explicit choices and LibRaw's own default");
    requirePass(libRawBayerQuality(true, false, BayerDemosaicMethod::VNG) == 1 &&
                    libRawBayerQuality(true, false, BayerDemosaicMethod::DHT) == 11 &&
                    libRawBayerQuality(true, false, BayerDemosaicMethod::Legacy) == -1,
                "ordinary Bayer maps VNG, DHT and the released default");
    for (const auto method : {BayerDemosaicMethod::Legacy, BayerDemosaicMethod::VNG, BayerDemosaicMethod::DHT,
                              BayerDemosaicMethod::AAHD, BayerDemosaicMethod::DualAAHDVNG})
        for (const bool superCcd : {false, true})
            requirePass(libRawBayerQuality(false, superCcd, method) == -1, "non-Bayer input keeps LibRaw's choice");
}
}

int main(int argc, char** argv) {
    try {
        qualitySelectionChecks();
        const std::string path = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        RAWProcessor processor;
        requirePass(processor.loadFile(path) == ErrorCode::Success, "load synthetic Bayer fixture");
        RAWProcessOptions options;
        options.applyBaselineExposure = false;
        samePixels(process(processor, options), reference(path, -1), "default Bayer output preserves released LibRaw selection");
        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        const auto expected = reference(path, 1);
        samePixels(process(processor, options), expected, "v2 Bayer output matches explicit LibRaw VNG");
        options.bayerDemosaic = BayerDemosaicMethod::DHT;
        samePixels(process(processor, options), reference(path, 11), "DHT option selects LibRaw DHT rather than VNG");
        options.bayerDemosaic = BayerDemosaicMethod::AAHD;
        const auto aahd = reference(path, 12);
        requirePass(maxDifference(aahd, expected) > 1e-4 && maxDifference(aahd, reference(path, -1)) > 1e-4,
                    "LibRaw AAHD differs from VNG and from the released AHD selection on the fixture");
        samePixels(process(processor, options), aahd, "AAHD option selects LibRaw AAHD (user_qual 12)");

        auto invalid = options;
        invalid.bayerDemosaic = static_cast<BayerDemosaicMethod>(99);
        auto stale = expected;
        requirePass(processor.process(invalid, stale) == ErrorCode::InvalidFormat && stale.pixels.empty(),
              "invalid demosaic choice fails without stale output");

        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        samePixels(process(processor, options), expected, "switching DHT back to VNG restores original pixels");
        const std::array<float,4> wb{1.7f, 1.f, 1.25f, 1.f};
        options.useCustomWhiteBalance = true;
        std::copy(wb.begin(), wb.end(), options.customWhiteBalance);
        options.bayerDemosaic = BayerDemosaicMethod::DHT;
        samePixels(process(processor, options), reference(path, 11, false, 0, &wb),
                   "white-balance reload preserves DHT and applies gains before demosaic");
        options.bayerDemosaic = BayerDemosaicMethod::AAHD;
        samePixels(process(processor, options), reference(path, 12, false, 0, &wb),
                   "white-balance reload preserves AAHD and applies gains before demosaic");
        options.useCustomWhiteBalance = false;
        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        samePixels(process(processor, options), expected, "camera white balance reset restores VNG pixels");

        options.halfSize = true;
        const auto half = process(processor, options);
        requirePass(half.width < expected.width && half.height < expected.height, "FBDD-off half-size remains a proxy");
        samePixels(half, reference(path, 1, true), "VNG preserves half-size behavior");
        options.bayerDemosaic = BayerDemosaicMethod::DHT;
        samePixels(process(processor, options), half, "DHT does not introduce interpolation into half-size proxy");
        options.bayerDemosaic = BayerDemosaicMethod::AAHD;
        samePixels(process(processor, options), half, "AAHD does not introduce interpolation into half-size proxy");
        options.bayerDemosaic = BayerDemosaicMethod::DHT;
        options.rawNoiseReduction = 1;
        samePixels(process(processor, options), reference(path, 11, false, 1),
                   "enabled FBDD forces full-size DHT processing despite half-size request");
        options.bayerDemosaic = BayerDemosaicMethod::AAHD;
        samePixels(process(processor, options), reference(path, 12, false, 1),
                   "enabled FBDD forces full-size AAHD processing despite half-size request");
        float previewEv = 0.0f;
        requirePass(processor.estimatePreviewExposure(options, previewEv) == ErrorCode::Success,
              "preview exposure estimate accepts AAHD with FBDD like process()");
        options.rawNoiseReduction = 3;
        requirePass(processor.estimatePreviewExposure(options, previewEv) == ErrorCode::InvalidFormat,
              "preview exposure estimate rejects an out-of-range FBDD level like process()");
        options.rawNoiseReduction = 0;
        options.halfSize = false;
        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        samePixels(process(processor, options), expected, "switching AAHD back to VNG restores original pixels");

        options = RAWProcessOptions{};
        options.applyBaselineExposure = false;
        options.bayerDemosaic = BayerDemosaicMethod::DHT;
        const std::string linear = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
        requirePass(processor.loadFile(linear) == ErrorCode::Success && !processor.supportsNoiseReduction(),
              "reused processor loads non-Bayer LinearRaw");
        const auto linearExpected = reference(linear, -1);
        samePixels(process(processor, options), linearExpected, "DHT selection leaves LinearRaw unchanged");
        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        samePixels(process(processor, options), linearExpected, "VNG selection leaves LinearRaw unchanged");
        options.bayerDemosaic = BayerDemosaicMethod::AAHD;
        samePixels(process(processor, options), linearExpected, "AAHD selection leaves LinearRaw unchanged");
        captureSharpeningChecks(linear);
        sensorGeometryGuardChecks();
        requirePass(processor.loadFile(linear) == ErrorCode::Success, "reload LinearRaw after capture-sharpening checks");
        options.bayerDemosaic = BayerDemosaicMethod::VNG;
        options.rawNoiseReduction = 1;
        float linearEv = 0.0f;
        requirePass(processor.estimatePreviewExposure(options, linearEv) == ErrorCode::InvalidFormat,
              "preview exposure estimate rejects FBDD on non-Bayer input like process()");
        options.rawNoiseReduction = 0;

        if (argc == 2) {
            const char* argXtrans = *argv[1] ? argv[1] : nullptr;
            const char* envXtrans = std::getenv("RAWLAB_TEST_NON_BAYER_RAW");
            if (envXtrans && !*envXtrans) envXtrans = nullptr;
            const char* xtransPath = argXtrans ? argXtrans : envXtrans;
            if (!xtransPath) {
                std::cout << "SKIP raw_demosaic_xtrans: supply SONY2FUJI_TEST_NON_BAYER_RAW or RAWLAB_TEST_NON_BAYER_RAW\n";
                return 77;
            }
            if (!std::filesystem::is_regular_file(std::filesystem::u8path(xtransPath))) {
                std::cerr << "FAIL raw_demosaic_xtrans: X-Trans RAW sample does not exist: " << xtransPath << '\n';
                return 1;
            }
            auto metadata = std::make_unique<LibRaw>();
            requirePass(metadata->open_file(xtransPath) == LIBRAW_SUCCESS && metadata->imgdata.idata.filters == 9,
                  "optional fixture is actually X-Trans");
            requirePass(processor.loadFile(path) == ErrorCode::Success, "reload Bayer before X-Trans reuse");
            process(processor, options);
            requirePass(processor.loadFile(xtransPath) == ErrorCode::Success && !processor.supportsNoiseReduction(),
                  "reused processor switches from Bayer to X-Trans");
            const auto xtrans = reference(xtransPath, -1);
            samePixels(process(processor, options), xtrans, "VNG selection cannot bypass X-Trans interpolation");
            options.bayerDemosaic = BayerDemosaicMethod::DHT;
            samePixels(process(processor, options), xtrans, "DHT selection preserves the X-Trans path");
            options.bayerDemosaic = BayerDemosaicMethod::AAHD;
            samePixels(process(processor, options), xtrans, "AAHD selection preserves the X-Trans path");
            options.bayerDemosaic = BayerDemosaicMethod::DualAAHDVNG;
            samePixels(process(processor, options), xtrans, "the v4 dual demosaic preserves the X-Trans path");
            requirePass(!processor.getDualDemosaicReport().applied, "X-Trans never runs the dual demosaic");
            options.bayerDemosaic = BayerDemosaicMethod::AAHD;
            requirePass(!processor.getCaptureSharpeningReport().requested, "X-Trans off stays unsharpened");
            options.captureSharpening = true;
            const auto sharpened = process(processor, options);
            const auto report = processor.getCaptureSharpeningReport();
            requirePass(report.eligible && report.applied && !identical(sharpened, xtrans),
                        "v4 capture sharpening applies to X-Trans (D-W2-5)");
            options.captureSharpening = false;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
