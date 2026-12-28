#include "dng_gain_scene.h"
#include "codecs/raw/raw_processor_roi.h"
#include "codecs/raw/rendered_dng.h"
#include "domain/hdr/hdr_pipeline_types.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <iostream>
#include <memory>

using namespace sony2fuji;
using namespace rawlab::test::dng;
using rawlab::test::require;
using rawlab::test::requirePass;

namespace {

const std::vector<double> kColorStrength{2.4, 1.6, 1.1};
const std::vector<double> kSlotStrength{2.4, 1.7, 1.5, 1.1};

Frame plainFrame() { return {}; }

Frame croppedFrame(uint16_t orientation, int left = 8, int top = 6) {
    Frame frame;
    frame.left = left; frame.top = top; frame.activeWidth = 140; frame.activeHeight = 110;
    frame.cropLeft = 4; frame.cropTop = 10; frame.width = 124; frame.height = 90;
    frame.orientation = orientation;
    return frame;
}

GainMap colorRamp(const Frame& frame) { return ramp(frame.activeWidth, frame.activeHeight, 3, kColorStrength); }

Expected colorExpected(const Frame& frame) {
    const auto map = colorRamp(frame);
    return [=](int c, double row, double col) {
        return referenceGain(map, c, row, col, frame.activeWidth, frame.activeHeight);
    };
}

std::vector<Opcode> bayerRamps(const Frame& frame, const std::vector<double>& strength = kSlotStrength) {
    std::vector<Opcode> list;
    for (int slot = 0; slot < 4; ++slot) {
        auto map = ramp(frame.activeWidth, frame.activeHeight, 1, {strength[size_t(slot)]});
        map.top = slot / 2;
        map.left = slot % 2;
        map.rowPitch = map.colPitch = 2;
        list.emplace_back(map);
    }
    return list;
}

double slotGain(const Frame& frame, int slot, double row, double col) {
    return referenceGain(ramp(frame.activeWidth, frame.activeHeight, 1, {kSlotStrength[size_t(slot)]}), 0, row, col,
                         frame.activeWidth, frame.activeHeight);
}

Expected bayerExpected(const Frame& frame) {
    return [=](int channel, double row, double col) {
        double sum = 0;
        int count = 0;
        for (int slot = 0; slot < 4; ++slot)
            if (frame.cfa[size_t(slot)] == channel) { sum += slotGain(frame, slot, row, col); ++count; }
        return sum / count;
    };
}

void wholePicture(const TempDir& dir) {
    int index = 0;
    std::vector<std::pair<std::string, Frame>> frames{
        {"full sensor", plainFrame()}, {"crop", croppedFrame(1)}, {"crop turned 180", croppedFrame(3)},
        {"crop turned right", croppedFrame(6)}, {"crop turned left", croppedFrame(8)}};
    auto other = croppedFrame(6);
    other.cfa = {1, 2, 0, 1};
    frames.emplace_back("another Bayer order", other);
    for (const auto& [name, frame] : frames) {
        const auto plain = dir.file("plain" + std::to_string(index) + ".dng");
        const auto two = dir.file("two" + std::to_string(index) + ".dng"), three = dir.file("three" + std::to_string(index) + ".dng");
        ++index;
        writeBayer(plain, frame, smooth());
        writeBayer(two, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame)))});
        writeBayer(three, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
        const auto matrix = toCamera(plain);
        for (const bool half : {false, true}) {
            auto v4 = versionOptions(4), v5 = versionOptions(5);
            v4.halfSize = v5.halfSize = half;
            const auto before = decode(plain, v4);
            const int step = half ? 2 : 1;
            const int width = (frame.width + step - 1) / step, height = (frame.height + step - 1) / step;
            const bool turned = frame.orientation == 6 || frame.orientation == 8;
            require(before.width == (turned ? height : width) && before.height == (turned ? width : height),
                    "the DNG crop decides the picture size");
            const std::string label = name + (half ? ", half size" : "");
            requirePass(worstGainError(before, decode(two, v5), matrix, frame, bayerExpected(frame), step) < 2e-3,
                        label + ": version 5 applies the list 2 gains at every pixel");
            requirePass(worstGainError(before, decode(three, v5), matrix, frame, colorExpected(frame), step) < 2e-3,
                        label + ": version 5 applies the list 3 gains at every pixel");
            requirePass(identical(before, decode(plain, v5)), label + ": without a map version 5 decodes like version 4");
            bool unchanged = true;
            for (int version = 0; version <= 4; ++version) {
                auto options = v4;
                options.processingVersion = version;
                const auto reference = decode(plain, options);
                unchanged = unchanged && identical(reference, decode(two, options)) && identical(reference, decode(three, options));
            }
            requirePass(unchanged, label + ": versions 1 to 4 ignore the lists byte for byte");
        }
    }
}

// LibRaw 会把奇数边距进成偶数，画面比文件写的少一行一列；增益的位置和颜色仍要对上。
void oddActiveArea(const TempDir& dir) {
    Frame frame;
    frame.left = 7; frame.top = 5; frame.activeWidth = frame.width = 141; frame.activeHeight = frame.height = 111;
    const auto plain = dir.file("odd.dng"), two = dir.file("odd-two.dng"), three = dir.file("odd-three.dng");
    writeBayer(plain, frame, smooth());
    writeBayer(two, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame)))});
    writeBayer(three, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto before = decode(plain, versionOptions(4));
    auto visible = frame;
    visible.cropLeft = frame.activeWidth - before.width;
    visible.cropTop = frame.activeHeight - before.height;
    visible.width = before.width;
    visible.height = before.height;
    require(visible.cropLeft >= 0 && visible.cropLeft <= 1 && visible.cropTop >= 0 && visible.cropTop <= 1,
            "at most one row and column are lost");
    const auto matrix = toCamera(plain);
    requirePass(worstGainError(before, decode(two, versionOptions(5)), matrix, visible, bayerExpected(frame)) < 2e-3 &&
                    worstGainError(before, decode(three, versionOptions(5)), matrix, visible, colorExpected(frame)) < 2e-3,
                "odd active area margins keep the gains on their pixels and colours");
}

// 规范把列表 2 作用在马赛克上，RawLab 在去马赛克之后乘。先乘好再写成文件，两边应当一样。
void matchesCorrectedMosaic(const TempDir& dir) {
    const auto frame = croppedFrame(1);
    const auto path = dir.file("mosaic.dng"), corrected = dir.file("mosaic-corrected.dng");
    writeBayer(path, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame)))});
    const auto signal = smooth();
    writeBayer(corrected, frame, [&](int channel, int slot, int row, int col) {
        // 绿色两个位置用平均值，与只有一个绿色通道的画面一致。
        const double gain = channel == 1 ? (slotGain(frame, 1, row, col) + slotGain(frame, 2, row, col)) / 2
                                         : slotGain(frame, slot, row, col);
        return signal(channel, slot, row, col) * gain;
    });
    const auto expected = decode(corrected, versionOptions(4)), actual = decode(path, versionOptions(5));
    const auto uncorrected = decode(path, versionOptions(4));
    double worst = 0, before = 0;
    for (int y = 4; y < expected.height - 4; ++y)
        for (int x = 4; x < expected.width - 4; ++x) {
            worst = std::max(worst, double(std::abs(actual.at(x, y).g / expected.at(x, y).g - 1)));
            before = std::max(before, double(std::abs(uncorrected.at(x, y).g / expected.at(x, y).g - 1)));
        }
    std::cout << "corrected mosaic: worst green difference " << worst << ", uncorrected " << before << '\n';
    requirePass(worst < .02 && before > .4, "gain after demosaic equals a mosaic corrected before it");
}

void brightCorners(const TempDir& dir) {
    const auto frame = plainFrame();
    const auto path = dir.file("bright.dng");
    // 左半中性亮部越往下越亮直到过曝，右半是没过曝的彩色亮部。
    writeBayer(path, frame, [&](int channel, int, int row, int col) {
        const double level = .3 + 1.9 * row / frame.activeHeight;
        return col < frame.activeWidth / 2 ? std::min(level, 2.) : channel == 0 ? 1.6 : channel == 1 ? .8 : .2;
    }, {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto matrix = toCamera(path);
    const auto before = decode(path, versionOptions(4)), after = decode(path, versionOptions(5));
    double tint = 0, peak = 0, darker = 0;
    for (int y = frame.height * 3 / 4; y < frame.height - 4; ++y)
        for (int x = 4; x < frame.width / 2 - 8; ++x) {
            const auto value = camera(matrix, after.at(x, y));
            const auto [low, high] = std::minmax_element(value.begin(), value.end());
            tint = std::max(tint, *high / *low - 1);
            peak = std::max(peak, *high);
        }
    for (size_t i = 0; i < before.pixels.size(); ++i) {
        const auto from = camera(matrix, before.pixels[i]), to = camera(matrix, after.pixels[i]);
        for (size_t c = 0; c < 3; ++c) darker = std::max(darker, from[c] - to[c]);
    }
    std::cout << "clipped corner: tint " << tint << ", peak " << peak << '\n';
    requirePass(tint < .01, "clipped white in a corner stays neutral");
    requirePass(peak > 1.5 && darker < 1e-3, "highlights above white are kept and nothing gets darker");
    const auto expected = colorExpected(frame);
    double worst = 0;
    for (int y = 8; y < frame.height - 8; ++y)
        for (int x = frame.width / 2 + 8; x < frame.width - 8; ++x) {
            const auto from = camera(matrix, before.at(x, y)), to = camera(matrix, after.at(x, y));
            for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(to[size_t(c)] / from[size_t(c)] / expected(c, y, x) - 1));
        }
    requirePass(worst < 2e-3, "a bright coloured area that is not clipped keeps the full correction");
}

hdr::CameraRawDevelopmentSpec hdrSpec(ProcessingVersion version) {
    hdr::CameraRawDevelopmentSpec spec;
    spec.processingVersion = version;
    spec.legacySonyCrop = false;
    spec.rawDetail = false;
    return spec;
}

bool sameUpToScale(const ImageData& hdrImage, const ImageData& sdrImage, float scale) {
    if (hdrImage.width != sdrImage.width || hdrImage.height != sdrImage.height) return false;
    for (size_t i = 0; i < hdrImage.pixels.size(); ++i) {
        const auto& a = hdrImage.pixels[i];
        const auto& b = sdrImage.pixels[i];
        for (const auto& [left, right] : {std::pair{a.r, b.r}, std::pair{a.g, b.g}, std::pair{a.b, b.b}})
            if (std::abs(left - right * scale) > 1e-4f * scale) return false;
    }
    return true;
}

void hdrMatchesSdr(const TempDir& dir) {
    const auto frame = croppedFrame(6);
    const auto plain = dir.file("hdr-plain.dng"), mapped = dir.file("hdr-mapped.dng");
    writeBayer(plain, frame, smooth());
    writeBayer(mapped, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame)))});
    for (int version = 1; version <= 4; ++version) {
        const auto spec = hdrSpec(ProcessingVersion(version));
        require(identical(hdr::decodeCameraRaw(plain.c_str(), spec).pixels.hdr, hdr::decodeCameraRaw(mapped.c_str(), spec).pixels.hdr),
                "HDR versions 1 to 4 ignore the lists");
    }
    requirePass(true, "HDR versions 1 to 4 ignore the lists byte for byte");
    // 相机 HDR 固定多两档，其余与 SDR 相同。
    for (const bool preview : {false, true}) {
        auto spec = hdrSpec(ProcessingVersion::BasicV5);
        spec.preview = preview;
        auto options = versionOptions(5);
        options.halfSize = preview;
        requirePass(sameUpToScale(hdr::decodeCameraRaw(mapped.c_str(), spec).pixels.hdr, decode(mapped, options), 4),
                    preview ? "HDR preview and SDR half size carry the same correction" : "HDR and SDR carry the same correction");
    }
    auto wanted = hdrSpec(ProcessingVersion::BasicV5);
    wanted.hasDevelopment = true;
    wanted.lensFlags = kHdrCameraLensVignetting;
    wanted.getLensDatabase = [] { return LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml"); };
    const auto corrected = hdr::decodeCameraRaw(mapped.c_str(), wanted).pixels.hdr;
    requirePass(identical(corrected, hdr::decodeCameraRaw(mapped.c_str(), hdrSpec(ProcessingVersion::BasicV5)).pixels.hdr),
                "vignetting requested for an unknown lens is served by the file, HDR does not fail");
    wanted.processingVersion = ProcessingVersion::FrontEndV4;
    bool failed = false;
    try { hdr::decodeCameraRaw(mapped.c_str(), wanted); } catch (const std::exception&) { failed = true; }
    requirePass(failed, "version 4 still reports the missing lens calibration");
}

// AI 降噪之后，过亮的方块从原始样本局部重解。结果必须与整图一致，安全边界也要认得大增益。
void localDecodeMatchesWhole(const TempDir& dir) {
    Frame frame;
    frame.rawWidth = frame.activeWidth = frame.width = 640;
    frame.rawHeight = frame.activeHeight = frame.height = 512;
    auto map = bowl(frame.activeWidth, frame.activeHeight, 3, {0, 0, 0});
    // 只有右下角有增益和亮部。乘增益之前那里不过亮，安全边界不算增益就会漏掉它。
    for (size_t plane = 0; plane < 3; ++plane) map.gains[map.gains.size() - 3 + plane] = float(9 - plane);
    const auto path = dir.file("local.dng");
    writeBayer(path, frame, [](int, int, int row, int col) { return row > 400 && col > 530 ? .15 : .008; },
               {tag(kOpcodeList3, opcodeList({map}))});
    const auto options = versionOptions(5);
    const auto whole = decode(path, options);
    RAWProcessor processor;
    ImageData local;
    require(processor.loadFile(path) == ErrorCode::Success && processor.process(options, local) == ErrorCode::Success, "decode");
    for (auto& pixel : local.pixels) pixel = {0, 0, 0};
    detail::BayerHighlightProtectionStats stats;
    require(detail::applyCameraAIHighlightProtectionROI(processor, options, local, {}, &stats) == ErrorCode::Success, "local decode");
    size_t bright = 0, different = 0;
    for (size_t i = 0; i < whole.pixels.size(); ++i) {
        const auto& pixel = whole.pixels[i];
        if (std::max({pixel.r, pixel.g, pixel.b}) < 1) continue;
        ++bright;
        different += std::memcmp(&pixel, &local.pixels[i], sizeof(RGB)) != 0;
    }
    std::cout << "local decode: " << bright << " bright pixels, " << stats.activeBlocks << " of " << stats.totalBlocks << " blocks\n";
    requirePass(bright > 100 && different == 0 && stats.roiPixels < whole.pixels.size(),
                "bright pixels decoded locally equal the whole picture byte for byte");
    auto again = whole;
    require(detail::applyCameraAIHighlightProtectionROI(processor, options, again, {}, &stats) == ErrorCode::Success, "local decode");
    requirePass(stats.ranReference && identical(again, whole), "a local pass over the finished picture changes nothing");
}

// AI 降噪给出的修正量是乘增益之前的相机值，要和原画面乘同一份增益。
void aiResidualIsCorrectedToo(const TempDir& dir) {
    const auto frame = plainFrame();
    const auto path = dir.file("residual.dng");
    writeBayer(path, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    RAWBayerOverride residual;
    residual.width = frame.width;
    residual.height = frame.height;
    for (int row = 0; row < frame.height; ++row)
        for (int col = 0; col < frame.width; ++col) {
            const int channel = frame.cfa[size_t((row & 1) * 2 + (col & 1))];
            residual.normalizedMosaic.push_back(float(smoothSignal(channel, col, row) * q::kAsShotNeutral[size_t(channel)]));
        }
    residual.cameraCorrection.assign(size_t(frame.width) * size_t(frame.height), RGB(.02f, -.01f, .015f));
    auto four = versionOptions(4), five = versionOptions(5);
    const auto plain = decode(path, four);
    four.bayerOverride = five.bayerOverride = &residual;
    const auto before = decode(path, four), after = decode(path, five);
    requirePass(!identical(plain, before) && worstGainError(before, after, toCamera(path), frame, colorExpected(frame)) < 2e-3,
                "the AI denoise residual gets the same gain as the picture");
}

void lensDatabaseKeepsGeometry(const TempDir& dir) {
    const auto lens = std::string(TEST_FIXTURE_DIR) + "/linear-lens.dng";
    const auto mapped = dir.file("lens-mapped.dng");
    copyWithTags(lens, mapped, {tag(kOpcodeList3, opcodeList({bowl(32, 24, 3, kColorStrength)}))});
    auto options = versionOptions(5);
    options.lensDatabase = LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml");
    const auto render = [&](const std::string& path, bool geometry, bool vignetting, LensCorrectionReport& report) {
        options.lensCorrection.distortion = options.lensCorrection.tca = geometry;
        options.lensCorrection.vignetting = vignetting;
        RAWProcessor processor;
        ImageData image;
        require(processor.loadFile(path) == ErrorCode::Success && processor.process(options, image) == ErrorCode::Success, "decode");
        report = processor.getLensCorrectionReport();
        return image;
    };
    LensCorrectionReport plain, only, both, file;
    const auto none = render(mapped, false, false, plain), vignetting = render(mapped, false, true, only);
    requirePass(identical(none, vignetting) && only.appliedVignetting && only.state == LensCorrectionState::Matched,
                "the correction from the file replaces the lens database vignetting instead of adding to it");
    const auto geometry = render(mapped, true, false, file), all = render(mapped, true, true, both);
    requirePass(identical(geometry, all) && !identical(geometry, none) && both.appliedDistortion && both.appliedTCA &&
                    both.appliedVignetting && !file.appliedVignetting,
                "distortion and colour fringes are still corrected by the lens database");
    LensCorrectionReport database;
    requirePass(!identical(render(lens, false, false, plain), render(lens, false, true, database)) && database.appliedVignetting,
                "a DNG without a map keeps the lens database vignetting in version 5");
    LensCorrectionReport old;
    // 增益要取自变形之前的位置：先乘好增益再变形的文件是独立参考。
    const int width = 160, height = 128;
    const auto map = ramp(width, height, 3, kColorStrength);
    const auto large = dir.file("lens-large.dng"), corrected = dir.file("lens-corrected.dng");
    writeLinear(large, width, height, [](int c, double x, double y) { return smoothSignal(c, x, y) * .5; },
                {tag(kOpcodeList3, opcodeList({map}))});
    writeLinear(corrected, width, height, [&](int c, double x, double y) {
        return smoothSignal(c, x, y) * .5 * referenceGain(map, c, y, x, width, height);
    });
    const auto actual = render(large, true, false, both), expected = render(corrected, true, false, old);
    require(both.appliedDistortion && both.appliedTCA && old.appliedDistortion, "the synthetic lens is in the database");
    double worst = 0;
    for (size_t i = 0; i < actual.pixels.size(); ++i)
        worst = std::max(worst, double(std::abs(actual.pixels[i].g / expected.pixels[i].g - 1)));
    std::cout << "gain below a distortion correction: worst difference " << worst << '\n';
    requirePass(actual.pixels.size() == expected.pixels.size() && worst < 5e-3,
                "with distortion correction the gain is read where the light hit the sensor");
    options.processingVersion = 4;
    requirePass(identical(render(mapped, true, true, old), render(lens, true, true, old)),
                "version 4 keeps the lens database result with and without a map");
}

// 相机内嵌的预览图已经校正过四角。按它对齐曝光时，要拿校正后的画面去比。
void exposureFollowsPreview(const TempDir& dir) {
    const auto frame = plainFrame();
    const auto source = dir.file("exposure-source.dng"), flat = dir.file("exposure-flat.dng");
    const auto mapped = dir.file("exposure.dng"), corrected = dir.file("exposure-corrected.dng");
    const auto signal = smooth();
    writeBayer(source, frame, signal, {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto gain = colorExpected(frame);
    writeBayer(flat, frame, [&](int c, int slot, int row, int col) {
        return std::min(signal(c, slot, row, col) * gain(c, row, col), 1.9);
    });
    auto preview = decode(flat, versionOptions(4));
    for (auto& pixel : preview.pixels)
        for (float* value : {&pixel.r, &pixel.g, &pixel.b}) *value = std::pow(std::clamp(*value * .8f, 0.f, 1.f), 1 / 2.2f);
    addPreview(source, mapped, preview, dir);
    addPreview(flat, corrected, preview, dir);
    const auto baseline = [&](const std::string& path, int version, bool display) {
        auto options = versionOptions(version);
        options.matchEmbeddedPreviewExposure = true;
        options.matchPreviewAfterDisplay = display;
        RAWProcessor processor;
        ImageData image;
        float estimate = 0;
        require(processor.loadFile(path) == ErrorCode::Success && processor.process(options, image) == ErrorCode::Success, "decode");
        const float processed = processor.getBaselineExposureEV();
        require(processed != 0 && processor.estimatePreviewExposure(options, estimate) == ErrorCode::Success, "a preview was matched");
        requirePass(std::abs(estimate - processed) < .05f, "the quick exposure estimate agrees with the full decode");
        return processed;
    };
    for (const bool display : {false, true}) {
        const float four = baseline(mapped, 4, display), five = baseline(mapped, 5, display), reference = baseline(corrected, 4, display);
        std::cout << "preview exposure: version 4 " << four << " EV, version 5 " << five << " EV, corrected file " << reference << " EV\n";
        requirePass(std::abs(five - reference) < .03f && four - five > .3f,
                    "version 5 matches the preview with corrected corners instead of brightening the whole photo");
    }
}

#ifdef SONY2FUJI_ENABLE_DNGSDK
bool close(const ImageData& a, const ImageData& b, float tolerance) {
    if (a.width != b.width || a.height != b.height || a.pixels.empty()) return false;
    for (size_t i = 0; i < a.pixels.size(); ++i)
        for (const auto& [x, y] : {std::pair{a.pixels[i].r, b.pixels[i].r}, std::pair{a.pixels[i].g, b.pixels[i].g},
                                   std::pair{a.pixels[i].b, b.pixels[i].b}})
            if (std::abs(x - y) > tolerance) return false;
    return true;
}

// 有些文件由 DNG SDK 解码，SDK 会自己执行列表。那种情况下不能再乘一次。
void sdkCorrectsOnce(const TempDir& dir) {
    const std::string fixtures = TEST_FIXTURE_DIR;
    const auto doubled = decode(fixtures + "/linear-doubled.dng", versionOptions(5));
    requirePass(close(decode(fixtures + "/linear-jxl-gain.dng", versionOptions(5)), doubled, 1e-5f) &&
                    close(decode(fixtures + "/linear-jxl-gain.dng", versionOptions(4)), doubled, 1e-5f),
                "a JPEG XL DNG is corrected once: by the SDK, not again by RawLab");
    auto gain = GainMap{};
    gain.bottom = 24; gain.right = 32; gain.planes = 3; gain.gains = {2};
    const auto third = dir.file("jxl-list3.dng");
    copyWithTags(fixtures + "/linear-jxl-gain.dng", third, {tag(kOpcodeList3, opcodeList({gain}))}, {kOpcodeList2});
    requirePass(close(decode(third, versionOptions(5)), doubled, 1e-5f), "list 3 of a JPEG XL DNG is applied exactly once");

    const auto frame = plainFrame();
    const auto two = dir.file("two.dng"), three = dir.file("three.dng");
    const auto packedTwo = dir.file("two-deflate.dng"), packedThree = dir.file("three-deflate.dng");
    // 两个绿色位置用同样的强度，像真实文件；强度不同时 SDK 的结果带绿色不平衡的纹路，没有可比性。
    writeBayer(two, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame, {2.4, 1.6, 1.6, 1.1})))});
    writeBayer(three, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    deflate(two, packedTwo);
    deflate(three, packedThree);
    const auto bySdk = decode(packedTwo, versionOptions(5)), byUs = decode(two, versionOptions(5));
    double worst = 0;
    for (int y = 4; y < bySdk.height - 4; ++y)
        for (int x = 4; x < bySdk.width - 4; ++x) worst = std::max(worst, double(std::abs(bySdk.at(x, y).g / byUs.at(x, y).g - 1)));
    std::cout << "list 2 by the DNG SDK and by RawLab: worst green difference " << worst << '\n';
    requirePass(worst < 5e-3 && identical(bySdk, decode(packedTwo, versionOptions(4))),
                "a list the SDK has already applied is not applied again, and both ways give the same picture");
    requirePass(close(decode(packedThree, versionOptions(5)), decode(three, versionOptions(5)), 1e-4f),
                "list 3 of a DNG unpacked by the SDK is still applied by RawLab");
}
#endif

struct Session {
    sony2fuji_session* value = nullptr;
    Session() {
        require(sony2fuji_session_create(&value) == SONY2FUJI_STATUS_OK, "create a session");
        const sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), SONY2FUJI_GPU_OFF};
        require(sony2fuji_session_set_gpu_config(value, &gpu) == SONY2FUJI_STATUS_OK, "use the CPU");
    }
    ~Session() { sony2fuji_session_destroy(value); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    sony2fuji_request request(const std::string& path, sony2fuji_intent intent) const {
        sony2fuji_request r{};
        r.version = SONY2FUJI_REQUEST_VERSION; r.struct_size = sizeof(r);
        r.input_type = SONY2FUJI_INPUT_RAW; r.input_path = path.c_str(); r.wb_mode = SONY2FUJI_WB_CAMERA;
        r.brightness = r.contrast = r.saturation = 1; r.temperature = 6500;
        r.output_target = SONY2FUJI_TARGET_BUFFER; r.output_format = SONY2FUJI_OUTPUT_RGB8;
        r.size_mode = SONY2FUJI_SIZE_NATIVE; r.intent = intent; r.jpeg_quality = 95;
        return r;
    }
    void version(int number) {
        require(sony2fuji_session_set_processing_version(value, sony2fuji_processing_version(number)) == SONY2FUJI_STATUS_OK,
                "set the processing version");
    }
    ImageData render(const std::string& path, sony2fuji_intent intent = SONY2FUJI_INTENT_FINAL) {
        const auto r = request(path, intent);
        sony2fuji_buffer buffer{};
        require(sony2fuji_process(value, &r, &buffer) == SONY2FUJI_STATUS_OK && buffer.data, "render through the C API");
        ImageData image(int(buffer.width), int(buffer.height));
        for (uint32_t y = 0; y < buffer.height; ++y)
            for (uint32_t x = 0; x < buffer.width; ++x) {
                const auto* p = static_cast<const uint8_t*>(buffer.data) + size_t(y) * buffer.stride_bytes + size_t(x) * 3;
                image.at(int(x), int(y)) = {float(p[0]), float(p[1]), float(p[2])};
            }
        sony2fuji_release_buffer(&buffer);
        return image;
    }
};

void sessionVersionsAndTiles(const TempDir& dir) {
    const auto frame = croppedFrame(1);
    const auto path = dir.file("session.dng"), plain = dir.file("session-plain.dng");
    writeBayer(path, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame)))});
    writeBayer(plain, frame, smooth());
    const auto fresh = [](const std::string& file, int version) {
        Session session;
        session.version(version);
        return session.render(file);
    };
    const auto four = fresh(path, 4), five = fresh(path, 5);
    requirePass(!identical(four, five) && identical(four, fresh(plain, 4)) && identical(fresh(path, 3), fresh(plain, 3)),
                "exports of versions 3 and 4 are unchanged, version 5 is corrected");
    Session session;
    bool separate = true;
    for (int version : {4, 5, 4, 5}) {
        session.version(version);
        separate = separate && identical(session.render(path), version == 4 ? four : five);
    }
    requirePass(separate, "switching the version in one session never reuses the other version's pixels");
    RAWProcessor processor;
    ImageData first, second, third;
    require(processor.loadFile(path) == ErrorCode::Success && processor.process(versionOptions(4), first) == ErrorCode::Success &&
            processor.process(versionOptions(5), second) == ErrorCode::Success && processor.hasWarmCaptureSharpeningCache() &&
            processor.process(versionOptions(4), third) == ErrorCode::Success, "decode three times");
    requirePass(identical(first, third) && identical(second, decode(path, versionOptions(5))),
                "one decoder with a warm demosaic cache keeps the versions apart");

    sony2fuji_viewport_roi roi{};
    roi.struct_size = sizeof(roi);
    roi.enabled = 1;
    roi.norm_x0 = .5; roi.norm_y0 = .5; roi.norm_x1 = roi.norm_y1 = 1;
    require(sony2fuji_session_set_viewport_roi(session.value, &roi) == SONY2FUJI_STATUS_OK, "choose a region");
    session.version(5);
    const auto part = session.render(path, SONY2FUJI_INTENT_PREVIEW);
    sony2fuji_viewport_roi_result where{};
    where.struct_size = sizeof(where);
    require(sony2fuji_session_get_viewport_roi_result(session.value, &where) == SONY2FUJI_STATUS_OK && where.active == 1 &&
            part.width == int(where.native_x1 - where.native_x0) && part.width < five.width, "a region was rendered");
    float worst = 0;
    for (int y = 0; y < part.height; ++y)
        for (int x = 0; x < part.width; ++x) {
            const auto& a = part.at(x, y);
            const auto& b = five.at(x + int(where.native_x0), y + int(where.native_y0));
            worst = std::max({worst, std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
        }
    requirePass(worst <= 1, "a preview region equals the same region of the whole picture");
}

void exportedDngHasNoLists(const TempDir& dir) {
    const auto frame = croppedFrame(1);
    const auto path = dir.file("source.dng"), output = dir.file("export.dng");
    writeBayer(path, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame))), tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto image = decode(path, versionOptions(5));
    require(saveRenderedDNG(image, output) == ErrorCode::Success, "write the DNG");
    const auto file = readFile(output), source = readFile(path);
    // 标签 51008 到 51022 的目录项；像素数据里碰巧出现同样字节时类型不会同为 7（UNDEFINED）。
    const auto contains = [](const Bytes& bytes, uint16_t id) {
        const bool little = bytes[0] == 'I';
        const Bytes pattern = little ? Bytes{uint8_t(id), uint8_t(id >> 8), 7, 0} : Bytes{uint8_t(id >> 8), uint8_t(id), 0, 7};
        return std::search(bytes.begin(), bytes.end(), pattern.begin(), pattern.end()) != bytes.end();
    };
    requirePass(contains(source, kOpcodeList2) && contains(source, kOpcodeList3) && !contains(file, kOpcodeList1) &&
                    !contains(file, kOpcodeList2) && !contains(file, kOpcodeList3),
                "an exported DNG carries no opcode lists, so nobody corrects it twice");
    const auto reopened = decode(output, versionOptions(5));
    requirePass(identical(reopened, decode(output, versionOptions(4))), "opening the export again adds no correction");
}

}

int main() {
    try {
        const TempDir dir("rawlab-dng-gain-é中");
        wholePicture(dir);
        oddActiveArea(dir);
        matchesCorrectedMosaic(dir);
        brightCorners(dir);
        hdrMatchesSdr(dir);
        localDecodeMatchesWhole(dir);
        aiResidualIsCorrectedToo(dir);
        lensDatabaseKeepsGeometry(dir);
        exposureFollowsPreview(dir);
#ifdef SONY2FUJI_ENABLE_DNGSDK
        sdkCorrectsOnce(dir);
#endif
        sessionVersionsAndTiles(dir);
        exportedDngHasNoLists(dir);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return rawlab::test::exitCode();
}
