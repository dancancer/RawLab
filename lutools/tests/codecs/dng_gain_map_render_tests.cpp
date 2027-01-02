#include "dng_gain_scene.h"
#include "codecs/raw/raw_processor_roi.h"
#include "codecs/raw/rendered_dng.h"
#include "domain/hdr/hdr_pipeline_types.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <libraw/libraw.h>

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
            const auto before = develop(plain, v4);
            const int step = half ? 2 : 1;
            const int width = (frame.width + step - 1) / step, height = (frame.height + step - 1) / step;
            const bool turned = frame.orientation == 6 || frame.orientation == 8;
            require(before.width == (turned ? height : width) && before.height == (turned ? width : height),
                    "the DNG crop decides the picture size");
            const std::string label = name + (half ? ", half size" : "");
            requirePass(worstGainError(before, develop(two, v5), matrix, frame, bayerExpected(frame), step) < 2e-3,
                        label + ": version 5 applies the list 2 gains at every pixel");
            requirePass(worstGainError(before, develop(three, v5), matrix, frame, colorExpected(frame), step) < 2e-3,
                        label + ": version 5 applies the list 3 gains at every pixel");
            requirePass(identical(before, develop(plain, v5)), label + ": without a map version 5 decodes like version 4");
            bool unchanged = true;
            for (int version = 0; version <= 4; ++version) {
                auto options = v4;
                options.processingVersion = version;
                const auto reference = develop(plain, options);
                unchanged = unchanged && identical(reference, develop(two, options)) && identical(reference, develop(three, options));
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
    const auto before = develop(plain, versionOptions(4));
    auto visible = frame;
    visible.cropLeft = frame.activeWidth - before.width;
    visible.cropTop = frame.activeHeight - before.height;
    visible.width = before.width;
    visible.height = before.height;
    require(visible.cropLeft >= 0 && visible.cropLeft <= 1 && visible.cropTop >= 0 && visible.cropTop <= 1,
            "at most one row and column are lost");
    const auto matrix = toCamera(plain);
    requirePass(worstGainError(before, develop(two, versionOptions(5)), matrix, visible, bayerExpected(frame)) < 2e-3 &&
                    worstGainError(before, develop(three, versionOptions(5)), matrix, visible, colorExpected(frame)) < 2e-3,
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
    const auto expected = develop(corrected, versionOptions(4)), actual = develop(path, versionOptions(5));
    const auto uncorrected = develop(path, versionOptions(4));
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
    const auto before = develop(path, versionOptions(4)), after = develop(path, versionOptions(5));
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
        requirePass(sameUpToScale(hdr::decodeCameraRaw(mapped.c_str(), spec).pixels.hdr, develop(mapped, options), 4),
                    preview ? "HDR preview and SDR half size carry the same correction" : "HDR and SDR carry the same correction");
    }
#ifdef SONY2FUJI_ENABLE_LENSFUN
    auto wanted = hdrSpec(ProcessingVersion::BasicV5);
    wanted.hasDevelopment = true;
    wanted.lensFlags = kHdrCameraLensVignetting;
    wanted.getLensDatabase = [] { return LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml"); };
    const auto corrected = hdr::decodeCameraRaw(mapped.c_str(), wanted).pixels.hdr;
    requirePass(identical(corrected, hdr::decodeCameraRaw(mapped.c_str(), hdrSpec(ProcessingVersion::BasicV5)).pixels.hdr),
                "vignetting requested for an unknown lens is served by the file, HDR does not fail");
    auto sdrStale = versionOptions(5);
    sdrStale.lensDatabase = LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml");
    sdrStale.lensCorrection.vignetting = true;
    sdrStale.lensCorrection.profileID = "nonexistent-manual-lens-id";
    RAWProcessor staleProc;
    ImageData staleSdr;
    require(staleProc.loadFile(mapped) == ErrorCode::Success && staleProc.process(sdrStale, staleSdr) == ErrorCode::Success,
            "decode mapped DNG with stale manual profileID");
    const auto staleRep = staleProc.getLensCorrectionReport();
    auto staleHdrSpec = wanted;
    staleHdrSpec.lensProfileId = "nonexistent-manual-lens-id";
    const auto staleHdr = hdr::decodeCameraRaw(mapped.c_str(), staleHdrSpec).pixels.hdr;
    requirePass(staleRep.appliedVignetting && staleRep.state == LensCorrectionState::Matched && identical(staleHdr, corrected),
                "fileGain vignetting keeps appliedVignetting=true and HDR decode succeeds even with a nonexistent manual lens ID");
    wanted.processingVersion = ProcessingVersion::FrontEndV4;
    bool failed = false;
    try { hdr::decodeCameraRaw(mapped.c_str(), wanted); } catch (const std::exception&) { failed = true; }
    requirePass(failed, "version 4 still reports the missing lens calibration");
#endif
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
    const auto whole = develop(path, options);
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
    const auto firstBlocks = stats.activeBlocks;
    auto again = whole;
    require(detail::applyCameraAIHighlightProtectionROI(processor, options, again, {}, &stats) == ErrorCode::Success, "local decode");
    requirePass(stats.ranReference && identical(again, whole), "a local pass over the finished picture changes nothing");
    // 局部解码会让 LibRaw 把边距挪到裁剪区；不还原的话，下一次会从错误的位置（甚至越界）读原始样本。
    requirePass(stats.activeBlocks == firstBlocks, "a second local pass finds the same bright blocks");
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
    const auto plain = develop(path, four);
    four.bayerOverride = five.bayerOverride = &residual;
    const auto before = develop(path, four), after = develop(path, five);
    requirePass(!identical(plain, before) && worstGainError(before, after, toCamera(path), frame, colorExpected(frame)) < 2e-3,
                "the AI denoise residual gets the same gain as the picture");
}

#ifdef SONY2FUJI_ENABLE_LENSFUN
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
#endif

// 校正只提亮四角。相机的预览有的校正过四角，有的没有；对齐预览时不算这份增益，两种都不会改变中间的亮度。
void exposureIgnoresCornerGain(const TempDir& dir) {
    const auto frame = plainFrame();
    const auto source = dir.file("exposure-source.dng"), flat = dir.file("exposure-flat.dng");
    writeBayer(source, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto gain = colorExpected(frame);
    const auto signal = smooth();
    writeBayer(flat, frame, [&](int c, int slot, int row, int col) {
        return std::min(signal(c, slot, row, col) * gain(c, row, col), 1.9);
    });
    const auto matrix = toCamera(source);
    int index = 0;
    for (const auto& [name, look] : {std::pair{"a preview with dark corners", source}, std::pair{"a preview with corrected corners", flat}}) {
        auto preview = develop(look, versionOptions(4));
        for (auto& pixel : preview.pixels)
            for (float* value : {&pixel.r, &pixel.g, &pixel.b}) *value = std::pow(std::clamp(*value * .8f, 0.f, 1.f), 1 / 2.2f);
        const auto photo = dir.file("exposure" + std::to_string(index++) + ".dng");
        addPreview(source, photo, preview, dir);
        for (const bool display : {false, true}) {
            const auto render = [&](int version, float& baseline) {
                auto options = versionOptions(version);
                options.matchEmbeddedPreviewExposure = true;
                options.matchPreviewAfterDisplay = display;
                RAWProcessor processor;
                ImageData image;
                float estimate = 0;
                require(processor.loadFile(photo) == ErrorCode::Success && processor.process(options, image) == ErrorCode::Success, "decode");
                baseline = processor.getBaselineExposureEV();
                require(baseline != 0 && processor.estimatePreviewExposure(options, estimate) == ErrorCode::Success, "a preview was matched");
                requirePass(std::abs(estimate - baseline) < .05f, "the quick exposure estimate agrees with the full decode");
                return image;
            };
            float four = 0, five = 0;
            const auto before = render(4, four), after = render(5, five);
            std::cout << name << ": version 4 " << four << " EV, version 5 " << five << " EV\n";
            requirePass(four == five && worstGainError(before, after, matrix, frame, colorExpected(frame)) < 2e-3,
                        std::string(name) + ": version 5 changes the picture by the gain of the file and nothing else");
        }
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
    const auto doubled = develop(fixtures + "/linear-doubled.dng", versionOptions(5));
    requirePass(close(develop(fixtures + "/linear-jxl-gain.dng", versionOptions(5)), doubled, 1e-5f) &&
                    close(develop(fixtures + "/linear-jxl-gain.dng", versionOptions(4)), doubled, 1e-5f),
                "a JPEG XL DNG is corrected once: by the SDK, not again by RawLab");
    auto gain = GainMap{};
    gain.bottom = 24; gain.right = 32; gain.planes = 3; gain.gains = {2};
    const auto third = dir.file("jxl-list3.dng");
    copyWithTags(fixtures + "/linear-jxl-gain.dng", third, {tag(kOpcodeList3, opcodeList({gain}))}, {kOpcodeList2});
    requirePass(close(develop(third, versionOptions(5)), doubled, 1e-5f), "list 3 of a JPEG XL DNG is applied exactly once");

    const auto frame = plainFrame();
    const auto two = dir.file("two.dng"), three = dir.file("three.dng");
    const auto packedTwo = dir.file("two-deflate.dng"), packedThree = dir.file("three-deflate.dng");
    // 两个绿色位置用同样的强度，像真实文件；强度不同时 SDK 的结果带绿色不平衡的纹路，没有可比性。
    writeBayer(two, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame, {2.4, 1.6, 1.6, 1.1})))});
    writeBayer(three, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    deflate(two, packedTwo);
    deflate(three, packedThree);
    const auto bySdk = develop(packedTwo, versionOptions(5)), byUs = develop(two, versionOptions(5));
    double worst = 0;
    for (int y = 4; y < bySdk.height - 4; ++y)
        for (int x = 4; x < bySdk.width - 4; ++x) worst = std::max(worst, double(std::abs(bySdk.at(x, y).g / byUs.at(x, y).g - 1)));
    std::cout << "list 2 by the DNG SDK and by RawLab: worst green difference " << worst << '\n';
    requirePass(worst < 5e-3 && identical(bySdk, develop(packedTwo, versionOptions(4))),
                "a list the SDK has already applied is not applied again, and both ways give the same picture");
    requirePass(close(develop(packedThree, versionOptions(5)), develop(three, versionOptions(5)), 1e-4f),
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
    requirePass(identical(first, third) && identical(second, develop(path, versionOptions(5))),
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

// 版本 5 的高光、阴影按整张画面的明暗统计，亮度蒙版也看画面。文件自带的校正改变了画面，
// 放大后的局部、没渲染过就先画的蒙版区域、来回切换版本，都要和完整渲染用同一份校正后的画面。
void toneAndMasksSeeCorrection(const TempDir& dir) {
    const auto path = dir.file("tone.dng");
    const auto frame = croppedFrame(1);
    writeBayer(path, frame, smooth(), {tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    // 曝光用 scene：未渲染过照片时，蒙版区域自己解码只按场景曝光，另外两种模式下它与照片本来就有曝光差，和文件自带的校正无关。
    const auto edits = [](int version) {
        return R"({"schema_version": 24, "processing": {"family": "rawlab", "version": )" + std::to_string(version) +
            R"(, "quality": "standard"}, "edits": {"exposure": {"mode": "scene", "ev": -1}, "tone": {"highlights": -0.5, "shadows": 0.6}, "effects": {"clarity": 0.6},)"
            R"("local_masks": {"layers": [{"id": "a", "enabled": true, "amount": 100, "components": [{"id": "l", "kind": "luminance_range",)"
            R"("luminance_range": {"low": 0.45, "high": 0.95, "low_feather": 0.1, "high_feather": 0.05}}], "adjustments": {"exposure_ev": 0.4}}]}}})";
    };
    struct Picture {
        std::vector<uint8_t> bytes;
        uint32_t width = 0, height = 0, stride = 0;
        bool operator==(const Picture& other) const { return !bytes.empty() && bytes == other.bytes && width == other.width; }
    };
    const auto take = [](sony2fuji_buffer& buffer) {
        const auto* data = static_cast<const uint8_t*>(buffer.data);
        Picture picture{{data, data + buffer.size_bytes}, buffer.width, buffer.height, buffer.stride_bytes};
        sony2fuji_release_buffer(&buffer);
        return picture;
    };
    sony2fuji_render_options_v1 options{};
    options.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION; options.struct_size = sizeof(options);
    options.input_type = SONY2FUJI_INPUT_RAW; options.input_path = path.c_str();
    options.output_target = SONY2FUJI_TARGET_BUFFER; options.output_format = SONY2FUJI_OUTPUT_RGB8;
    options.size_mode = SONY2FUJI_SIZE_NATIVE; options.intent = SONY2FUJI_INTENT_PREVIEW;
    sony2fuji_viewport_roi roi{};
    roi.struct_size = sizeof(roi); roi.enabled = 1;
    roi.norm_x0 = .5; roi.norm_y0 = .5; roi.norm_x1 = roi.norm_y1 = 1;
    sony2fuji_viewport_roi_result where{};
    const auto render = [&](Session& session, int version, bool region) {
        auto request = options;
        request.viewport_roi = region ? &roi : nullptr;
        where = {};
        where.struct_size = sizeof(where);
        sony2fuji_buffer buffer{};
        require(sony2fuji_session_render(session.value, &request, edits(version).c_str(), &buffer, &where) == SONY2FUJI_STATUS_OK &&
                buffer.data, "render with tone edits and a mask");
        return take(buffer);
    };
    const auto overlay = [&](Session& session, int version) {
        require(sony2fuji_apply_params(session.value, edits(version).c_str()) == SONY2FUJI_STATUS_OK, "commit the edits");
        sony2fuji_mask_overlay_options_v1 mask{};
        mask.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION; mask.struct_size = sizeof(mask);
        mask.opacity = 1; mask.apply_geometry = 1;
        sony2fuji_buffer buffer{};
        require(sony2fuji_session_render_mask_overlay(session.value, &options, &mask, nullptr, &buffer) == SONY2FUJI_STATUS_OK &&
                buffer.data, "draw the mask area");
        return take(buffer);
    };
    std::array<Picture, 2> whole, part, cold;
    for (const int version : {4, 5}) {
        const auto index = size_t(version - 4);
        Session first, second, third;
        whole[index] = render(first, version, false);
        cold[index] = overlay(second, version);
        const auto warm = overlay(first, version);
        require(warm.bytes.size() == cold[index].bytes.size(), "both mask areas have the same size");
        int apart = 0;
        for (size_t i = 0; i < warm.bytes.size(); ++i)
            apart = std::max(apart, std::abs(int(warm.bytes[i]) - int(cold[index].bytes[i])));
        std::cout << "mask area, version " << version << ": before against after rendering the photo, worst difference " << apart << " of 255\n";
        requirePass(apart <= 1, "version " + std::to_string(version) + ": the mask area is the same before and after the photo was rendered");
        part[index] = render(third, version, true);
        require(where.active == 1 && part[index].width < whole[index].width, "a region was rendered");
        int worst = 0;
        for (uint32_t y = 0; y < part[index].height; ++y)
            for (uint32_t x = 0; x < part[index].width * 3; ++x) {
                const size_t row = size_t(y) + size_t(where.native_y0), column = size_t(x) + size_t(where.native_x0) * 3;
                worst = std::max(worst, std::abs(int(part[index].bytes[size_t(y) * part[index].stride + x]) -
                                                 int(whole[index].bytes[row * whole[index].stride + column])));
            }
        std::cout << "tone edits, version " << version << ": region against whole picture, worst difference " << worst << " of 255\n";
        requirePass(worst <= 1, "version " + std::to_string(version) + ": a region with tone edits equals the whole picture");
    }
    requirePass(!(whole[0] == whole[1]) && !(cold[0] == cold[1]), "the correction reaches the tone edits and the mask area");
    Session session;
    bool separate = true;
    for (const int version : {4, 5, 4, 5}) {
        const auto index = size_t(version - 4);
        separate = render(session, version, false) == whole[index] && separate;
        separate = render(session, version, true) == part[index] && separate;
        separate = overlay(session, version) == cold[index] && separate;
    }
    requirePass(separate, "switching the version in one session never reuses the other version's tone field or mask");
}

void exportedDngHasNoLists(const TempDir& dir) {
    const auto frame = croppedFrame(1);
    const auto path = dir.file("source.dng"), output = dir.file("export.dng");
    writeBayer(path, frame, smooth(), {tag(kOpcodeList2, opcodeList(bayerRamps(frame))), tag(kOpcodeList3, opcodeList({colorRamp(frame)}))});
    const auto image = develop(path, versionOptions(5));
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
    const auto reopened = develop(output, versionOptions(5));
    requirePass(identical(reopened, develop(output, versionOptions(4))), "opening the export again adds no correction");
}

// 从样片里取出列表 3 的 GainMap，读法与产品代码无关。
GainMap sampleMap(const LibRaw& raw) {
    const auto& list = raw.imgdata.color.dng_levels.rawopcodes[2];
    const auto* bytes = static_cast<const uint8_t*>(list.data);
    const auto word = [&](size_t at) {
        require(at + 4 <= list.len, "the sample list is complete");
        return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | bytes[at + 3];
    };
    const auto real = [&](size_t at) {
        const uint64_t bits = uint64_t(word(at)) << 32 | word(at + 4);
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    };
    size_t at = 4;
    for (uint32_t i = 0; i < word(0) && word(at) != 9; ++i) at += 16 + word(at + 12);
    require(word(at) == 9, "the sample has a list 3 GainMap");
    at += 16;
    GainMap map;
    map.rows = word(at + 32); map.cols = word(at + 36);
    map.rowSpacing = real(at + 40); map.colSpacing = real(at + 48);
    map.rowOrigin = real(at + 56); map.colOrigin = real(at + 64);
    map.mapPlanes = word(at + 72);
    require(map.mapPlanes == 3, "the sample map has one plane per colour");
    map.gains.clear();
    for (size_t i = 0; i < size_t(map.rows) * map.cols * 3; ++i) {
        const uint32_t bits = word(at + 76 + i * 4);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        map.gains.push_back(value);
    }
    return map;
}

void realPhoto(const std::string& path) {
    LibRaw raw;
#ifdef _WIN32
    require(raw.open_file(std::filesystem::u8path(path).wstring().c_str()) == LIBRAW_SUCCESS, "open the sample");
#else
    require(raw.open_file(path.c_str()) == LIBRAW_SUCCESS, "open the sample");
#endif
    const auto& sizes = raw.imgdata.sizes;
    require(sizes.flip == 0 && sizes.left_margin == 0 && sizes.top_margin == 0, "the sample is not cropped or turned");
    const auto map = sampleMap(raw);
    const auto matrix = toCamera(path);
    const auto before = develop(path, versionOptions(4)), after = develop(path, versionOptions(5));
    require(before.width == sizes.width && before.height == sizes.height, "the sample keeps its size");
    std::array<std::vector<double>, 10> rings, wanted;
    double worst = 0;
    size_t compared = 0;
    for (int y = 1; y < before.height; y += 3)
        for (int x = 1; x < before.width; x += 3) {
            const auto from = camera(matrix, before.at(x, y)), to = camera(matrix, after.at(x, y));
            std::array<double, 3> gain{};
            for (int c = 0; c < 3; ++c) gain[size_t(c)] = referenceGain(map, c, y, x, before.width, before.height);
            const auto [low, high] = std::minmax_element(gain.begin(), gain.end());
            const auto [dark, light] = std::minmax_element(from.begin(), from.end());
            // 太暗的像素除不准；接近过曝的像素按亮部规则另行处理。
            if (*dark < .01 || *light > .9 * *low / *high) continue;
            ++compared;
            for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(to[c] / from[c] / gain[c] - 1));
            const double radius = std::hypot(x - before.width / 2., y - before.height / 2.) /
                std::hypot(before.width / 2., before.height / 2.);
            const size_t ring = std::min(size_t(radius * 10), size_t(9));
            const auto luma = [](const RGB& p) { return .2126 * p.r + .7152 * p.g + .0722 * p.b; };
            rings[ring].push_back(std::log2(luma(after.at(x, y)) / luma(before.at(x, y))));
            wanted[ring].push_back(std::log2(.2126 * gain[0] + .7152 * gain[1] + .0722 * gain[2]));
        }
    const auto median = [](std::vector<double>& values) {
        if (values.empty()) return 0.;
        std::nth_element(values.begin(), values.begin() + std::ptrdiff_t(values.size() / 2), values.end());
        return values[values.size() / 2];
    };
    std::cout << "sample: " << compared << " pixels, worst difference from the map " << worst << "\nEV by radius, picture / map:";
    std::array<double, 10> ev{};
    for (size_t i = 0; i < rings.size(); ++i) {
        ev[i] = median(rings[i]);
        std::cout << ' ' << ev[i] << '/' << median(wanted[i]);
    }
    std::cout << '\n';
    requirePass(compared > 100000 && worst < .01, "every compared pixel of the sample follows the map in the file");
    requirePass(std::abs(ev[0]) < .1 && ev[9] > 1, "the map leaves the centre alone and adds more than one stop to the corners");
}

}

int main(int argc, char** argv) {
    std::cout << std::unitbuf; // 崩溃时也能看到最后跑到哪一项。
    try {
        if (argc == 3 && std::string(argv[1]) == "--sample") {
            if (!std::filesystem::is_regular_file(std::filesystem::u8path(argv[2]))) {
                std::cout << "SKIP dng_gain_map_sample: RAW sample not present (" << argv[2] << ")\n";
                return 77;
            }
            realPhoto(argv[2]);
            return rawlab::test::exitCode();
        }
        const TempDir dir("rawlab-dng-gain-é中");
        wholePicture(dir);
        oddActiveArea(dir);
        matchesCorrectedMosaic(dir);
        brightCorners(dir);
        hdrMatchesSdr(dir);
        localDecodeMatchesWhole(dir);
        aiResidualIsCorrectedToo(dir);
#ifdef SONY2FUJI_ENABLE_LENSFUN
        lensDatabaseKeepsGeometry(dir);
#endif
        exposureIgnoresCornerGain(dir);
#ifdef SONY2FUJI_ENABLE_DNGSDK
        sdkCorrectsOnce(dir);
#endif
        sessionVersionsAndTiles(dir);
        toneAndMasksSeeCorrection(dir);
        exportedDngHasNoLists(dir);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return rawlab::test::exitCode();
}
