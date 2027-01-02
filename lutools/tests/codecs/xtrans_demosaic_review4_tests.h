#pragma once

// 第四轮独立复核（202c-review-4）回归测试：非均匀 6x6 黑位半尺寸后全尺寸一致性、盲估异常回退与恢复、
// 7x7 来源位置同色采样范围限幅（含反方向守卫与首末行带/矮图边界）、镜头库查询零额外重采样及 64 位黑位安全边界。

#include "xtrans_demosaic_scene.h"
#include "codecs/raw/dng_gain_map.h"
#include "codecs/raw/xtrans/xtrans_lslc_hwy.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace rawlab::test::xtrans_review4 {

// 9a (必须改 #1): 6x6 非全同黑位 X-Trans 在半尺寸预览后切回全尺寸及改白平衡，与直接全尺寸逐字节一致（含公开 FFI 会话）。
inline void testNonUniformBlackHalfThenFull(const rawlab::test::dng::TempDir& dir) {
    using namespace sony2fuji;
    using namespace rawlab::test::dng;
    using namespace rawlab::test::xtrans_scene;
    using rawlab::test::require;
    using rawlab::test::checkPass;

    const auto dngPath = dir.file("fuji_6x6_nonuniform_cblack.dng");
    writeNonUniformCblackXTransDng(dngPath, 600, 540);

    RAWProcessor procDirect;
    ImageData imgDirect;
    require(procDirect.loadFile(dngPath) == ErrorCode::Success, "load non-uniform cblack X-Trans");
    RAWBayerSource cfaMeta;
    require(!procDirect.getCfaMetadata(cfaMeta), "non-uniform 6x6 cblack leaves cfaMetadataReady_ false");
    auto fullOpts = xtransVersionOptions(5);
    fullOpts.keepDemosaicCache = true;
    require(procDirect.process(fullOpts, imgDirect) == ErrorCode::Success, "direct full-size v5");
    const auto repDirect = procDirect.getXTransDemosaicReport();

    RAWProcessor procAfterHalf;
    ImageData imgHalf, imgAfterHalf, imgCustAfterHalf;
    require(procAfterHalf.loadFile(dngPath) == ErrorCode::Success, "load for half->full");
    auto halfOpts = xtransVersionOptions(5);
    halfOpts.halfSize = true;
    require(procAfterHalf.process(halfOpts, imgHalf) == ErrorCode::Success, "half-size preview decode");
    require(procAfterHalf.process(fullOpts, imgAfterHalf) == ErrorCode::Success, "full-size decode after half-size");
    const auto repAfterHalf = procAfterHalf.getXTransDemosaicReport();

    checkPass(repDirect.applied && repDirect.redCaApplied && repDirect.blueCaApplied &&
                    repAfterHalf.applied && repAfterHalf.redCaApplied && repAfterHalf.blueCaApplied &&
                    std::memcmp(&repDirect.redA1, &repAfterHalf.redA1, sizeof(float)) == 0 &&
                    std::memcmp(&repDirect.blueA1, &repAfterHalf.blueA1, sizeof(float)) == 0 &&
                    identical(imgDirect, imgAfterHalf),
                "non-uniform 6x6 black X-Trans: halfSize -> fullSize matches direct fullSize byte-for-byte");

    auto custOpts = fullOpts;
    custOpts.useCameraWhiteBalance = false;
    custOpts.useCustomWhiteBalance = true;
    custOpts.customWhiteBalance[0] = 2.45f;
    custOpts.customWhiteBalance[1] = 1.00f;
    custOpts.customWhiteBalance[2] = 1.28f;
    custOpts.customWhiteBalance[3] = 1.00f;
    require(procAfterHalf.process(custOpts, imgCustAfterHalf) == ErrorCode::Success, "custom WB after half->full");
    const auto imgCustDirect = develop(dngPath, custOpts);
    checkPass(identical(imgCustAfterHalf, imgCustDirect),
                "non-uniform 6x6 black X-Trans: halfSize -> fullSize -> customWB matches direct customWB byte-for-byte");

    const std::string recipe =
        R"({"schema_version":29,"processing":{"family":"rawlab","version":5,"quality":"standard"},"raw_detail":"on","edits":{"exposure":{"mode":"sensor"}}})";
    auto ffiRender = [&](sony2fuji_session* s, sony2fuji_intent intent, int32_t interactive) {
        sony2fuji_render_options_v1 req{};
        req.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = dngPath.c_str();
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGB8;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.intent = intent;
        req.interactive_preview = interactive;
        sony2fuji_buffer buf{};
        require(sony2fuji_session_render(s, &req, recipe.c_str(), &buf, nullptr) == SONY2FUJI_STATUS_OK && buf.data,
                "FFI session render non-uniform 6x6 cblack");
        std::vector<uint8_t> bytes(static_cast<const uint8_t*>(buf.data),
                                   static_cast<const uint8_t*>(buf.data) + buf.size_bytes);
        sony2fuji_release_buffer(&buf);
        return bytes;
    };
    struct LocalSession {
        sony2fuji_session* s = nullptr;
        LocalSession() { rawlab::test::require(sony2fuji_session_create(&s) == SONY2FUJI_STATUS_OK && s, "session"); }
        ~LocalSession() { sony2fuji_session_destroy(s); }
    } sDirect, sPreviewFirst;
    const auto outDirect = ffiRender(sDirect.s, SONY2FUJI_INTENT_FINAL, 0);
    (void)ffiRender(sPreviewFirst.s, SONY2FUJI_INTENT_PREVIEW, 1);
    const auto outAfterPreview = ffiRender(sPreviewFirst.s, SONY2FUJI_INTENT_FINAL, 0);
    checkPass(!outDirect.empty() && outDirect == outAfterPreview,
                "public FFI session PREVIEW (interactive=1) -> FINAL matches direct FINAL byte-for-byte");
}

// 9b (必须改 #2): 盲估阶段抛 bad_alloc 或内部异常时整张干净回退 Markesteijn，且不污染缓存、下次正常解码照常生效。
inline void testCaEstimateExceptionFallbackAndRecovery(const rawlab::test::dng::TempDir& dir) {
    using namespace sony2fuji;
    using namespace rawlab::test::dng;
    using namespace rawlab::test::xtrans_scene;
    using rawlab::test::require;
    using rawlab::test::checkPass;

    const auto dngPath = dir.file("estimate_oom_recovery.dng");
    writeMisalignedSlantedXTransDng(dngPath, 600, 540, false);

    auto mkOpts = xtransVersionOptions(5);
    mkOpts.xTransDemosaic = XTransDemosaicMethod::Markesteijn;
    const auto directMk = develop(dngPath, mkOpts);

    auto v5Opts = xtransVersionOptions(5);
    v5Opts.keepDemosaicCache = true;
    const auto directV5 = develop(dngPath, v5Opts);
    require(!identical(directMk, directV5), "v5 AlignedFreqLslc differs from Markesteijn");

    struct FailEstimateGuard {
        explicit FailEstimateGuard(int mode) { xtrans::setXTransFailEstimateForTesting(mode); }
        ~FailEstimateGuard() { xtrans::setXTransFailEstimateForTesting(0); }
    };

    RAWProcessor proc;
    require(proc.loadFile(dngPath) == ErrorCode::Success, "load for estimate OOM test");
    ImageData oomOut, errOut, recoveredOut;
    bool oomHandled = false;
    {
        FailEstimateGuard failAlloc(1);
        try {
            oomHandled = (proc.process(v5Opts, oomOut) == ErrorCode::Success);
        } catch (...) {
            oomHandled = false;
        }
    }
    const auto oomRep = proc.getXTransDemosaicReport();
    checkPass(oomHandled && oomRep.requested && !oomRep.applied &&
                    oomRep.fallbackReason == XTransFallbackReason::OutOfMemory &&
                    !proc.hasWarmCaptureSharpeningCache() && identical(oomOut, directMk),
                "CA estimate bad_alloc falls back byte-identically to Markesteijn without caching partial state");

    bool errHandled = false;
    {
        FailEstimateGuard failErr(2);
        try {
            errHandled = (proc.process(v5Opts, errOut) == ErrorCode::Success);
        } catch (...) {
            errHandled = false;
        }
    }
    const auto errRep = proc.getXTransDemosaicReport();
    checkPass(errHandled && errRep.requested && !errRep.applied &&
                    errRep.fallbackReason == XTransFallbackReason::InternalError &&
                    !proc.hasWarmCaptureSharpeningCache() && identical(errOut, directMk),
                "CA estimate internal error falls back byte-identically to Markesteijn");

    require(proc.process(v5Opts, recoveredOut) == ErrorCode::Success, "subsequent normal v5 decode recovers");
    const auto recRep = proc.getXTransDemosaicReport();
    checkPass(recRep.requested && recRep.applied && recRep.redCaApplied && recRep.blueCaApplied &&
                    identical(recoveredOut, directV5),
                "subsequent normal decode on same processor runs full CA-aligned demosaic cleanly");
}

// 9c (必须改 #3): 7x7 来源位置同色原始采样范围限幅消除单通道平场假色边，保留真实错位边缘对齐收益（防方向写反），并覆盖首末带与矮图。
inline void testSourceNeighborhoodChromaClampAndBands() {
    using namespace sony2fuji;
    using namespace rawlab::test::xtrans_scene;
    using rawlab::test::checkPass;

    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    const float sat[3]{1.0f, 1.0f, 1.0f};
    auto packMosaic = [&](const std::vector<float>& mos, int w, int h) {
        std::vector<std::array<uint16_t, 4>> img(size_t(w) * size_t(h), {0, 0, 0, 0});
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * size_t(w) + size_t(x);
                img[i][pat[y % 6][x % 6]] = uint16_t(std::clamp<long>(std::lround(mos[i] * 65535.0f), 0L, 65535L));
            }
        }
        return img;
    };

    // 1) 平坦红 (R=0.45) + 绿蓝阶跃 (0.12->0.76) 以及对称的平坦蓝 (B=0.45) + 红绿阶跃，真实色差约 1.4 px：误差回到 ~0.04。
    for (const int flatCh : {0, 2}) {
        constexpr int tw = 120, th = 120;
        xtrans::XTransRadialCaModel ca{};
        ca.applied = true;
        ca.redApplied = (flatCh == 0);
        ca.blueApplied = (flatCh == 2);
        ca.redA1 = 2.20f;
        ca.redMaxRho = 1.0f;
        ca.blueA1 = -2.20f;
        ca.blueMaxRho = 1.0f;

        std::vector<float> mos(size_t(tw) * size_t(th));
        for (int y = 0; y < th; ++y) {
            for (int x = 0; x < tw; ++x) {
                const uint8_t ch = pat[y % 6][x % 6];
                const float step = 0.12f + 0.64f / (1.0f + std::exp(-(float(x) - 96.0f) / 0.55f));
                mos[size_t(y) * size_t(tw) + size_t(x)] = (int(ch) == flatCh) ? 0.45f : step;
            }
        }
        auto imgAligned = packMosaic(mos, tw, th);
        xtrans::demosaicXTransAlignedIntoImage(
            reinterpret_cast<uint16_t(*)[4]>(imgAligned.data()), tw, th, pat, ca, sat, {});
        double maxErr = 0.0;
        for (int y = 48; y < 72; ++y) {
            for (int x = 88; x < 106; ++x) {
                const double v = double(imgAligned[size_t(y) * size_t(tw) + size_t(x)][size_t(flatCh)]) / 65535.0;
                maxErr = std::max(maxErr, std::abs(v - 0.45));
            }
        }
        checkPass(maxErr <= 0.045,
                    std::string("7x7 source-neighborhood clamp eliminates false halo on flat ") +
                        (flatCh == 0 ? "Red" : "Blue") + " channel (maxErr <= 0.045)");
    }

    // 2) 反方向守卫（若把来源方向 p + dRad 误写成 p - dRad，真实灰阶台阶边缘会被压回未对齐状态）：同时覆盖首带顶部、带间缝与末带底部。
    {
        constexpr int w = 180, h = 264; // 3 个行带：0..127, 128..255, 256..263
        const float cx = 0.5f * float(w - 1), cy = 0.5f * float(h - 1), rMax = std::hypot(cx, cy);
        xtrans::XTransRadialCaModel ca{};
        ca.applied = ca.redApplied = ca.blueApplied = true;
        ca.redA1 = 2.60f;
        ca.redMaxRho = 1.0f;
        ca.blueA1 = -2.20f;
        ca.blueMaxRho = 1.0f;

        auto trueGrayRings = [&](float x, float y) noexcept -> float {
            const float r = std::hypot(x - cx, y - cy);
            const float s = std::sin(r * (3.14159265f / 14.0f));
            return 0.16f + 0.62f / (1.0f + std::exp(-4.5f * s));
        };
        std::vector<float> mos(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t ch = pat[y % 6][x % 6];
                float sx = float(x), sy = float(y);
                const float dx = sx - cx, dy = sy - cy, r = std::hypot(dx, dy);
                if (ch != 1 && r > 1e-4f) {
                    const float rho = r / rMax;
                    const float dRad = (ch == 0) ? ca.evalRed(rho) : ca.evalBlue(rho);
                    sx -= dRad * (dx / r);
                    sy -= dRad * (dy / r);
                }
                mos[size_t(y) * size_t(w) + size_t(x)] = trueGrayRings(sx, sy);
            }
        }
        auto imgUnaligned = packMosaic(mos, w, h);
        auto imgAligned = packMosaic(mos, w, h);
        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(imgUnaligned.data()), w, h, pat, {}, sat, {});
        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(imgAligned.data()), w, h, pat, ca, sat, {});

        auto fringeInRows = [&](const std::vector<std::array<uint16_t, 4>>& im, int yLo, int yHi) {
            double sum = 0.0;
            size_t cnt = 0;
            for (int y = yLo; y < yHi; ++y) {
                for (int x = 10; x < w - 10; ++x) {
                    const auto& p = im[size_t(y) * size_t(w) + size_t(x)];
                    sum += (std::abs(int(p[0]) - int(p[1])) + std::abs(int(p[2]) - int(p[1]))) / 65535.0;
                    ++cnt;
                }
            }
            return sum / double(std::max<size_t>(1, cnt));
        };
        const double uTop = fringeInRows(imgUnaligned, 4, 14), aTop = fringeInRows(imgAligned, 4, 14);
        const double uSeam = fringeInRows(imgUnaligned, 123, 133), aSeam = fringeInRows(imgAligned, 123, 133);
        const double uBot = fringeInRows(imgUnaligned, h - 14, h - 4), aBot = fringeInRows(imgAligned, h - 14, h - 4);
        checkPass(aTop < uTop * 0.52 && aSeam < uSeam * 0.55 && aBot < uBot * 0.52,
                    "true misaligned gray edges keep full CA alignment across first band, band seam, and last band");
    }

    // 3) 极限 ±4.5 px 位移下的很矮图像 (7x24, 18x48, 36x42) 与 1 行尾带 (129x36) 边界稳定性核验。
    xtrans::XTransRadialCaModel maxCa{};
    maxCa.applied = maxCa.redApplied = maxCa.blueApplied = true;
    maxCa.redA1 = 4.5f;
    maxCa.redMaxRho = 1.0f;
    maxCa.blueA1 = -4.5f;
    maxCa.blueMaxRho = 1.0f;
    bool allShortOk = true;
    for (const auto [sw, sh] : {std::pair{24, 7}, std::pair{48, 18}, std::pair{42, 36}, std::pair{36, 129}}) {
        std::vector<float> mos(size_t(sw) * size_t(sh), 0.42f);
        auto img = packMosaic(mos, sw, sh);
        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(img.data()), sw, sh, pat, maxCa, sat, {});
        for (const auto& px : img) {
            if (px[3] != 0 || std::abs(double(px[0]) / 65535.0 - 0.42) > 2e-3 ||
                std::abs(double(px[2]) / 65535.0 - 0.42) > 2e-3) {
                allShortOk = false;
            }
        }
    }
    checkPass(allShortOk, "short images and 1-row tail band succeed cleanly under +-4.5 px max CA shift");
}

// 9d (也请改 #4 & #5): 镜头库 TCA-only 照常查库填镜头名、识别无效手动镜头编号且零额外重采样；抽头表/入口参数/64 位黑位安全边界。
inline void testLensLookupZeroResampleAndHardening(const rawlab::test::dng::TempDir& dir) {
    using namespace sony2fuji;
    using namespace rawlab::test::dng;
    using namespace rawlab::test::xtrans_scene;
    using rawlab::test::require;
    using rawlab::test::checkPass;

#ifdef SONY2FUJI_ENABLE_LENSFUN
    const auto db = LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml");
    require(db != nullptr, "load test lens db for review-4 item 4");
    LensMetadata meta;
    meta.cameraMake = "RawLab";
    meta.cameraModel = "Test Camera";
    meta.lensMake = "RawLab";
    meta.lensModel = "Test 24mm f/2.8";
    meta.focalLength = 24.0f;
    meta.aperture = 2.8f;
    meta.cropFactor = 1.0f;

    LensCorrectionOptions tcaOnly;
    tcaOnly.distortion = false;
    tcaOnly.tca = true;
    tcaOnly.vignetting = false;
    tcaOnly.autoCrop = true;
    const std::array<float, 3> wb{1.0f, 1.0f, 1.0f};

    CameraCorrection cBoth(db, meta, tcaOnly, 600, 540, 3, nullptr, wb, true, true);
    checkPass(cBoth.report().state == LensCorrectionState::Matched &&
                    cBoth.report().appliedTCA &&
                    !cBoth.report().profile.id.empty() &&
                    cBoth.report().profile.model == "Test 24mm f/2.8" &&
                    cBoth.report().cropScale == 1.0f &&
                    !cBoth.hasGeometry(),
                "TCA-only with both channels mosaic-aligned populates lens profile without enabling resampling geometry");

    LensCorrectionOptions badManual = tcaOnly;
    badManual.profileID = "nonexistent-manual-lens-id";
    CameraCorrection mNone(db, meta, badManual, 600, 540, 3, nullptr, wb, false, false);
    CameraCorrection mRed(db, meta, badManual, 600, 540, 3, nullptr, wb, true, false);
    CameraCorrection mBoth(db, meta, badManual, 600, 540, 3, nullptr, wb, true, true);
    checkPass(mNone.report().state == LensCorrectionState::NoLens &&
                    mRed.report().state == LensCorrectionState::NoLens &&
                    mBoth.report().state == LensCorrectionState::NoLens && !mBoth.report().appliedTCA,
                "invalid manual profileID reports NoLens even when both channels were mosaic-aligned");

    // 端到端像素验证：两路都已马赛克对齐时，单开镜头色差校正与完全关闭镜头校正逐像素一致（零二次位移、零额外重采样），但镜头报告包含完整镜头信息。
    const auto bothAlignedPath = dir.file("both_aligned_tca_only.dng");
    writeMisalignedSlantedXTransDng(bothAlignedPath, 600, 540, true);
    auto optsNoLens = xtransVersionOptions(5);
    optsNoLens.lensDatabase = db;
    auto optsTcaOnly = optsNoLens;
    optsTcaOnly.lensCorrection = tcaOnly;
    RAWProcessor procNoLens, procTcaOnly;
    ImageData imgNoLens, imgTcaOnly;
    require(procNoLens.loadFile(bothAlignedPath) == ErrorCode::Success &&
            procNoLens.process(optsNoLens, imgNoLens) == ErrorCode::Success, "decode without lens TCA");
    require(procTcaOnly.loadFile(bothAlignedPath) == ErrorCode::Success &&
            procTcaOnly.process(optsTcaOnly, imgTcaOnly) == ErrorCode::Success, "decode with TCA-only");
    const auto lr = procTcaOnly.getLensCorrectionReport();
    checkPass(identical(imgNoLens, imgTcaOnly) && lr.state == LensCorrectionState::Matched &&
                    lr.appliedTCA && lr.profile.model == "Test 24mm f/2.8",
                "end-to-end TCA-only with both R/B mosaic-aligned populates lens model with zero pixel resampling");
#else
    (void)dir;
#endif

    // Item 5: 12 槽抽头上限、入口参数校验、64 位黑位相加无溢出（堆分配避免两份 ~493 KB 表在 Windows 1 MB 默认线程栈溢出）。
    uint8_t allRed[6][6]{}, allBlue[6][6]{};
    std::memset(allRed, 0, sizeof(allRed));
    std::memset(allBlue, 2, sizeof(allBlue));
    auto tabR = std::make_unique<xtrans::XTransRefinedLslcTables>();
    auto tabB = std::make_unique<xtrans::XTransRefinedLslcTables>();
    xtrans::buildXTransRefinedLslcTables(allRed, *tabR);
    xtrans::buildXTransRefinedLslcTables(allBlue, *tabB);
    bool tapsBounded = true;
    for (int i = 0; i < 36; ++i) {
        if (tabR->pass1Taps[size_t(i)].redCount != 12 || tabR->pass2Taps[size_t(i)].redCount != 12 ||
            tabB->pass1Taps[size_t(i)].blueCount != 12 || tabB->pass2Taps[size_t(i)].blueCount != 12) {
            tapsBounded = false;
        }
    }
    checkPass(tapsBounded, "buildChromaTapTable caps redCount/blueCount at 12 on dense single-color 6x6 inputs");

    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    std::array<uint16_t, 4> dummyPx{0, 0, 0, 0};
    auto expectInvalidArg = [](const auto& fn) {
        try {
            fn();
            return false;
        } catch (const std::invalid_argument&) {
            return true;
        }
    };
    uint8_t badColorPat[6][6]{};
    fillCanonicalPattern(badColorPat);
    badColorPat[3][4] = 6;
    checkPass(expectInvalidArg([&] { xtrans::demosaicXTransAlignedIntoImage(nullptr, 12, 12, pat, {}, nullptr, {}); }) &&
                    expectInvalidArg([&] {
                        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(&dummyPx), 0, 12, pat, {}, nullptr, {});
                    }) &&
                    expectInvalidArg([&] {
                        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(&dummyPx), 1, 1, badColorPat, {}, nullptr, {});
                    }),
                "demosaicXTransAlignedIntoImage rejects null buffer, non-positive size, and CFA color >= 3");

    const uint16_t samplePix = 65000;
    const unsigned gridVal = 2000000000u;
    xtrans::XTransRawMosaicView hugeBlackView;
    hugeBlackView.rawImage = &samplePix;
    hugeBlackView.rawPitch = 1;
    hugeBlackView.width = 1;
    hugeBlackView.height = 1;
    std::memcpy(hugeBlackView.xtrans, pat, sizeof(pat));
    hugeBlackView.blackBase = 1500000000;
    hugeBlackView.cblack[1] = 1500000000;
    hugeBlackView.cblackRows = 1;
    hugeBlackView.cblackCols = 1;
    hugeBlackView.cblackGrid = &gridVal;
    hugeBlackView.whiteMax = 65535;
    const float hugeSample = hugeBlackView.sample(0, 0);
    checkPass(std::isfinite(hugeSample) && hugeSample == 0.0f,
                "XTransRawMosaicView::sample accumulates 64-bit black level without signed 32-bit overflow");
}

inline void runReview4RegressionSuite(const rawlab::test::dng::TempDir& dir) {
    testNonUniformBlackHalfThenFull(dir);
    testCaEstimateExceptionFallbackAndRecovery(dir);
    testSourceNeighborhoodChromaClampAndBands();
    testLensLookupZeroResampleAndHardening(dir);
}

} // namespace rawlab::test::xtrans_review4
