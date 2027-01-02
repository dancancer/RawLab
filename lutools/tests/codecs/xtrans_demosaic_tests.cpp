#include "xtrans_demosaic_scene.h"
#include "xtrans_demosaic_photo_inspect.h"
#include "xtrans_demosaic_review4_tests.h"
#include "codecs/raw/dng_gain_map.h"
#include "base/cpu_executor.h"
#include "base/processing_cancellation.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace sony2fuji;
using namespace rawlab::test::dng;
using namespace rawlab::test::xtrans_scene;
using rawlab::test::require;
using rawlab::test::requirePass;

namespace {

struct SessionGuard {
    sony2fuji_session* value = nullptr;
    SessionGuard() { require(sony2fuji_session_create(&value) == SONY2FUJI_STATUS_OK && value, "create session"); }
    ~SessionGuard() { sony2fuji_session_destroy(value); }
};

void packRawImageFromNorm(const std::vector<float>& mosaic, int w, int h, const uint8_t pat[6][6],
                          std::vector<std::array<uint16_t, 4>>& image) {
    image.assign(size_t(w) * size_t(h), {0, 0, 0, 0});
    for (int y = 0; y < h; ++y) {
        const int py = y % 6;
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            const uint8_t ch = pat[py][x % 6];
            const long code = std::lround(std::clamp(double(mosaic[idx]), 0.0, 1.0) * 65535.0);
            image[idx][ch] = uint16_t(std::clamp<long>(code, 0L, 65535L));
        }
    }
}

// 1. 移植自试验分支：3 通道直流守恒测试（中性灰与任意纯色块零色偏）。
void testUniformColorDcConservation() {
    constexpr int w = 48, h = 48;
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    const float colors[3][3] = {
        {0.50f, 0.50f, 0.50f},
        {0.72f, 0.41f, 0.25f},
        {0.18f, 0.63f, 0.79f},
    };
    const xtrans::XTransRadialCaModel zeroCa{};
    const float sat[3]{1.0f, 1.0f, 1.0f};
    for (const auto& col : colors) {
        std::vector<float> mosaic(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) mosaic[size_t(y) * size_t(w) + size_t(x)] = col[pat[y % 6][x % 6]];
        }
        std::vector<std::array<uint16_t, 4>> img;
        packRawImageFromNorm(mosaic, w, h, pat, img);
        xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(img.data()), w, h, pat, zeroCa, sat, {});
        double worst = 0.0;
        uint16_t maxScratch = 0;
        for (int y = 4; y < h - 4; ++y) {
            for (int x = 4; x < w - 4; ++x) {
                const auto& px = img[size_t(y) * size_t(w) + size_t(x)];
                maxScratch = std::max(maxScratch, px[3]);
                for (int c = 0; c < 3; ++c) {
                    worst = std::max(worst, std::abs(double(px[size_t(c)]) / 65535.0 - double(col[c])));
                }
            }
        }
        requirePass(worst < 5e-4 && maxScratch == 0, "uniform patch preserves 3-channel DC and clears scratch slot [3]");
    }
}

// 2. 移植自试验分支：6x6 相位平移识别、未位移采样严格保真与斜边高频波纹 CPSNR 增益。
void testPatternShiftAndSampleFidelity() {
    constexpr int w = 72, h = 72;
    uint8_t basePat[6][6]{}, shiftPat[6][6]{};
    fillCanonicalPattern(basePat, 0, 0);
    fillCanonicalPattern(shiftPat, 2, 3);
    requirePass(xtrans::isRecognizedCanonicalXTrans(basePat) && xtrans::isRecognizedCanonicalXTrans(shiftPat),
                "dihedral shifted 6x6 X-Trans pattern is recognized");

    std::vector<float> gt(size_t(w) * size_t(h) * 3);
    std::vector<float> mosBase(size_t(w) * size_t(h)), mosShift(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float fx = float(x) / float(w), fy = float(y) / float(h);
            const float wave = 0.5f + 0.32f * std::sin(2.0f * 3.1415926f * (5.0f * fx + 3.0f * fy));
            const float edge = (x * 3 + y * 2 > w * 2) ? 0.76f : 0.22f;
            const float base = 0.5f * wave + 0.5f * edge;
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            gt[idx * 3 + 0] = std::clamp(base * 1.04f + 0.02f, 0.0f, 0.95f);
            gt[idx * 3 + 1] = std::clamp(base, 0.0f, 0.95f);
            gt[idx * 3 + 2] = std::clamp(base * 0.93f + 0.02f, 0.0f, 0.95f);
            mosBase[idx] = gt[idx * 3 + basePat[y % 6][x % 6]];
            mosShift[idx] = gt[idx * 3 + shiftPat[y % 6][x % 6]];
        }
    }

    const xtrans::XTransRadialCaModel zeroCa{};
    const float sat[3]{1.0f, 1.0f, 1.0f};
    std::vector<std::array<uint16_t, 4>> imgBase, imgShift;
    packRawImageFromNorm(mosBase, w, h, basePat, imgBase);
    packRawImageFromNorm(mosShift, w, h, shiftPat, imgShift);
    const auto origBase = imgBase;
    xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(imgBase.data()), w, h, basePat, zeroCa, sat, {});
    xtrans::demosaicXTransAlignedIntoImage(reinterpret_cast<uint16_t(*)[4]>(imgShift.data()), w, h, shiftPat, zeroCa, sat, {});

    bool exactMeasured = true;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            const uint8_t ch = basePat[y % 6][x % 6];
            if (imgBase[idx][ch] != origBase[idx][ch]) exactMeasured = false;
        }
    }
    requirePass(exactMeasured, "zero-CA demosaic preserves measured sensor samples bit-exactly");

    auto cpsnr = [&](const std::vector<std::array<uint16_t, 4>>& pred) {
        double mse = 0.0;
        size_t n = 0;
        for (int y = 6; y < h - 6; ++y) {
            for (int x = 6; x < w - 6; ++x) {
                const size_t idx = size_t(y) * size_t(w) + size_t(x);
                for (int c = 0; c < 3; ++c) {
                    const double d = double(pred[idx][size_t(c)]) / 65535.0 - double(gt[idx * 3 + size_t(c)]);
                    mse += d * d;
                    ++n;
                }
            }
        }
        return 10.0 * std::log10(1.0 / std::max(1e-12, mse / double(n)));
    };
    // 3x3 简单邻域均值基线
    double mseBil = 0.0;
    size_t nBil = 0;
    for (int y = 6; y < h - 6; ++y) {
        for (int x = 6; x < w - 6; ++x) {
            double sum[3]{}, cnt[3]{};
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const uint8_t ch = basePat[(y + dy) % 6][(x + dx) % 6];
                    sum[ch] += mosBase[size_t(y + dy) * size_t(w) + size_t(x + dx)];
                    cnt[ch] += 1.0;
                }
            }
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            for (int c = 0; c < 3; ++c) {
                const double d = (sum[c] / cnt[c]) - double(gt[idx * 3 + size_t(c)]);
                mseBil += d * d;
                ++nBil;
            }
        }
    }
    const double psnrBil = 10.0 * std::log10(1.0 / (mseBil / double(nBil)));
    const double psnrBase = cpsnr(imgBase);
    const double psnrShift = cpsnr(imgShift);
    requirePass(psnrBase > psnrBil + 6.0 && psnrShift > psnrBil + 6.0,
                "FD-LSLC beats 3x3 bilinear by >6 dB across shifted 6x6 phases");
}

// 3. 证据不足归零与不相交分半交叉验证（相差 > 0.35 px 时拒绝错估）。
void testInsufficientEvidenceAndSplitHalfGuard(const TempDir& dir) {
    const auto bokehPath = dir.file("bokeh.dng");
    writeSmoothBokehXTransDng(bokehPath);
    RAWProcessor proc;
    ImageData out;
    require(proc.loadFile(bokehPath) == ErrorCode::Success &&
            proc.process(xtransVersionOptions(5), out) == ErrorCode::Success, "decode smooth bokeh");
    const auto bokehRep = proc.getXTransDemosaicReport();
    requirePass(bokehRep.applied && !bokehRep.redCaApplied && !bokehRep.blueCaApplied &&
                    bokehRep.redA1 == 0.0f && bokehRep.blueA1 == 0.0f,
                "smooth bokeh triggers insufficient-evidence zero CA shift");

    // 构造棋盘格两半方向相反的矛盾错位（1200x840 下每格约 42x41 像素，内部采样窗完全位于单格内），验证 0.35 px 分半一致性守卫直接拦截。
    constexpr int w = 1200, h = 840;
    constexpr int margin = 11;
    const int gridX = std::clamp((w - 2 * margin) / 30, 8, 28);
    const int gridY = std::clamp((h - 2 * margin) / 30, 6, 20);
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    std::vector<uint16_t> rawBuf(size_t(w) * size_t(h));
    const float cx = 0.5f * float(w - 1), cy = 0.5f * float(h - 1), rMax = std::hypot(cx, cy);
    auto ringScene = [&](float x, float y) noexcept -> float {
        const float r = std::hypot(x - cx, y - cy);
        float base = 0.16f;
        for (float r0 = 70.0f; r0 <= 460.0f; r0 += 36.0f) {
            const float d = std::abs(r - r0);
            if (d < 6.0f) base += 0.42f * std::exp(-(d * d) / (2.0f * 1.35f * 1.35f));
        }
        return std::clamp(base, 0.0f, 0.85f);
    };
    for (int y = 0; y < h; ++y) {
        const int gy = std::clamp((y - margin) * gridY / (h - 2 * margin), 0, gridY - 1);
        for (int x = 0; x < w; ++x) {
            const int gx = std::clamp((x - margin) * gridX / (w - 2 * margin), 0, gridX - 1);
            const uint8_t ch = pat[y % 6][x % 6];
            float v = ringScene(float(x), float(y));
            if (ch != 1) {
                const float dx = float(x) - cx, dy = float(y) - cy, r = std::hypot(dx, dy);
                const float rho = r / rMax;
                const float sign = (((gy + gx) & 1) == 0) ? 1.05f : -0.85f;
                const float dRad = sign * rho;
                const float sx = (r > 1e-4f) ? (float(x) - dRad * (dx / r)) : float(x);
                const float sy = (r > 1e-4f) ? (float(y) - dRad * (dy / r)) : float(y);
                v = ringScene(sx, sy);
            }
            rawBuf[size_t(y) * size_t(w) + size_t(x)] = uint16_t(std::clamp<long>(std::lround(v * 65535.0f), 0L, 65535L));
        }
    }
    xtrans::XTransRawMosaicView view;
    view.rawImage = rawBuf.data();
    view.rawPitch = size_t(w);
    view.width = w;
    view.height = h;
    std::memcpy(view.xtrans, pat, sizeof(pat));
    const auto splitRep = xtrans::estimateXTransRadialCaFromRaw(view);
    requirePass(!splitRep.applied && !splitRep.redApplied && !splitRep.blueApplied &&
                    splitRep.redRejectedBySplit && splitRep.blueRejectedBySplit &&
                    splitRep.redSplitDiff100 > 0.35f && splitRep.blueSplitDiff100 > 0.35f,
                "split-half cross-validation rejects inconsistent (>0.35 px) radial CA fits");
}

// 4. 完整产品链路：版本 1-4 与 Markesteijn 逐像素一致，版本 5 启用新方法并显著压低错位细斜线锯齿，会话与蒙版缓存按版本隔离。
void testFullPipelineVersionsAndSlantedLineRipple(const TempDir& dir) {
    const auto dngPath = dir.file("slanted_xtrans.dng");
    writeMisalignedSlantedXTransDng(dngPath, 600, 540, true);

    auto mkRefOpts = xtransVersionOptions(4);
    mkRefOpts.xTransDemosaic = XTransDemosaicMethod::Markesteijn;
    const auto mkRef = develop(dngPath, mkRefOpts);
    for (int v = 1; v <= 4; ++v) {
        RAWProcessor proc;
        ImageData img;
        auto opts = xtransVersionOptions(v);
        require(proc.loadFile(dngPath) == ErrorCode::Success && proc.process(opts, img) == ErrorCode::Success, "decode v1-v4");
        const auto rep = proc.getXTransDemosaicReport();
        requirePass(!rep.requested && !rep.applied && identical(img, mkRef),
                    "version " + std::to_string(v) + " X-Trans output is byte-identical to Markesteijn");
    }

    RAWProcessor procV5;
    ImageData v5Img;
    require(procV5.loadFile(dngPath) == ErrorCode::Success &&
            procV5.process(xtransVersionOptions(5), v5Img) == ErrorCode::Success, "decode v5");
    const auto rep5 = procV5.getXTransDemosaicReport();
    auto evalQuinticRep = [](float a1, float a3, float a5, float maxR, float rho) {
        const float r = std::min(rho, maxR), r2 = r * r;
        return a1 * r + a3 * r * r2 + a5 * r * r2 * r2;
    };
    const float predR = evalQuinticRep(rep5.redA1, rep5.redA3, rep5.redA5, rep5.redMaxRho, 0.75f);
    const float trueR = kTrueRedA1 * 0.75f + kTrueRedA3 * 0.75f * 0.75f * 0.75f;
    const float predB = evalQuinticRep(rep5.blueA1, rep5.blueA3, rep5.blueA5, rep5.blueMaxRho, 0.75f);
    const float trueB = kTrueBlueA1 * 0.75f + kTrueBlueA3 * 0.75f * 0.75f * 0.75f;
    requirePass(rep5.requested && rep5.applied && rep5.redCaApplied && rep5.blueCaApplied &&
                    std::abs(predR - trueR) < 0.10f && std::abs(predB - trueB) < 0.10f && !identical(v5Img, mkRef),
                "version 5 estimates radial CA from raw mosaic within 0.10 px and runs AlignedFreqLslc");

    // 构造无色差对齐的候选一对照（把已加载处理器的曲线置零走纯候选一），验证细斜线锯齿显著下降。
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    RAWBayerSource cfa;
    require(procV5.readCfaSource(xtransVersionOptions(5), cfa) == ErrorCode::Success && cfa.isXTrans(), "read X-Trans CFA");
    std::vector<std::array<uint16_t, 4>> unalignedRaw(size_t(cfa.width) * size_t(cfa.height), {0, 0, 0, 0});
    const float maxWb = std::max({cfa.whiteBalance[0], cfa.whiteBalance[1], cfa.whiteBalance[2]});
    const float sat[3]{cfa.whiteBalance[0] / maxWb, cfa.whiteBalance[1] / maxWb, cfa.whiteBalance[2] / maxWb};
    for (int y = 0; y < cfa.height; ++y) {
        for (int x = 0; x < cfa.width; ++x) {
            const size_t i = size_t(y) * size_t(cfa.width) + size_t(x);
            const uint8_t ch = pat[y % 6][x % 6];
            const float norm = std::clamp((float(cfa.pixels[i]) - cfa.black[ch]) / (cfa.white - cfa.black[ch]), 0.0f, 1.0f);
            unalignedRaw[i][ch] = uint16_t(std::lround(norm * sat[ch] * 65535.0f));
        }
    }
    xtrans::demosaicXTransAlignedIntoImage(
        reinterpret_cast<uint16_t(*)[4]>(unalignedRaw.data()), cfa.width, cfa.height, pat, {}, sat, {});
    ImageData unalignedImg(cfa.width, cfa.height);
    float camToSrgb[3][3]{};
    require(procV5.getLastRgbCam(camToSrgb), "get rgb_cam");
    const float invGreen = 1.0f / (65535.0f * sat[1]);
    for (size_t i = 0; i < unalignedRaw.size(); ++i) {
        const float c0 = float(unalignedRaw[i][0]) * invGreen;
        const float c1 = float(unalignedRaw[i][1]) * invGreen;
        const float c2 = float(unalignedRaw[i][2]) * invGreen;
        unalignedImg.pixels[i] = {
            camToSrgb[0][0] * c0 + camToSrgb[0][1] * c1 + camToSrgb[0][2] * c2,
            camToSrgb[1][0] * c0 + camToSrgb[1][1] * c1 + camToSrgb[1][2] * c2,
            camToSrgb[2][0] * c0 + camToSrgb[2][1] * c1 + camToSrgb[2][2] * c2,
        };
    }
    const double rippleUnaligned = measureSlantedLineRipplePct(unalignedImg);
    const double rippleV5 = measureSlantedLineRipplePct(v5Img);
    std::cout << "X-Trans slanted-line ripple: unaligned=" << rippleUnaligned << "%, v5=" << rippleV5 << "%\n";
    requirePass(rippleV5 < rippleUnaligned * 0.68, "v5 CA-aligned demosaic reduces slanted-line beading ripple by >32%");

    // 端到端 FFI 会话渲染与版本来回切换隔离验证
    SessionGuard session;
    auto renderSession = [&](int version) {
        const std::string recipe =
            R"({"schema_version":29,"processing":{"family":"rawlab","version":)" + std::to_string(version) +
            R"(,"quality":"standard"},"raw_detail":"on","edits":{"exposure":{"mode":"scene"}}})";
        sony2fuji_render_options_v1 req{};
        req.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = dngPath.c_str();
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = SONY2FUJI_OUTPUT_RGB8;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_buffer buf{};
        require(sony2fuji_session_render(session.value, &req, recipe.c_str(), &buf, nullptr) == SONY2FUJI_STATUS_OK && buf.data,
                "session render X-Trans DNG");
        std::vector<uint8_t> bytes(static_cast<const uint8_t*>(buf.data), static_cast<const uint8_t*>(buf.data) + buf.size_bytes);
        sony2fuji_release_buffer(&buf);
        return bytes;
    };
    const auto s4 = renderSession(4);
    const auto s5 = renderSession(5);
    requirePass(s4 != s5 && renderSession(4) == s4 && renderSession(5) == s5,
                "FFI session render isolates v4 and v5 X-Trans caches across switches");
}

// 5. Lensfun 按通道（红、蓝独立）色差协调：查验四种对齐组合的红蓝坐标、暗角增益跟随与报告状态。
void testLensTcaPerChannelCoordination(const TempDir& dir) {
#ifdef SONY2FUJI_ENABLE_LENSFUN
    const auto db = LensCorrectionDatabase::load(TEST_FIXTURE_DIR "/lenses.xml");
    require(db != nullptr, "load test lens database");
    LensMetadata meta;
    meta.cameraMake = "RawLab";
    meta.cameraModel = "Test Camera";
    meta.lensMake = "RawLab";
    meta.lensModel = "Test 24mm f/2.8";
    meta.focalLength = 24.0f;
    meta.aperture = 2.8f;
    meta.cropFactor = 1.0f;

    for (const bool withDistortion : {false, true}) {
        LensCorrectionOptions opts;
        opts.distortion = withDistortion;
        opts.tca = true;
        opts.vignetting = true;
        opts.autoCrop = false;
        const std::array<float, 3> wb{1.0f, 1.0f, 1.0f};

        CameraCorrection cNone(db, meta, opts, 600, 540, 3, nullptr, wb, false, false);
        CameraCorrection cRedOnly(db, meta, opts, 600, 540, 3, nullptr, wb, true, false);
        CameraCorrection cBlueOnly(db, meta, opts, 600, 540, 3, nullptr, wb, false, true);
        CameraCorrection cBoth(db, meta, opts, 600, 540, 3, nullptr, wb, true, true);

        float pNone[6]{}, pRed[6]{}, pBlue[6]{}, pBoth[6]{};
        cNone.map(48, 36, 1, 1, pNone);
        cRedOnly.map(48, 36, 1, 1, pRed);
        cBlueOnly.map(48, 36, 1, 1, pBlue);
        cBoth.map(48, 36, 1, 1, pBoth);

        // 1) 都没对齐：红、蓝保留镜头库各自偏离绿通道的 TCA 坐标
        requirePass(std::hypot(pNone[0] - pNone[2], pNone[1] - pNone[3]) > 0.2f &&
                        std::hypot(pNone[4] - pNone[2], pNone[5] - pNone[3]) > 0.2f &&
                        cNone.report().appliedTCA && cNone.report().state == LensCorrectionState::Matched,
                    "neither channel aligned keeps Lensfun R and B TCA coordinates");
        // 2) 只对齐红：红用绿坐标，蓝保留镜头库坐标；暗角增益同样跟着坐标走
        const auto gRed = cRedOnly.lensGains(48, 36, pRed);
        requirePass(pRed[0] == pRed[2] && pRed[1] == pRed[3] &&
                        pRed[4] == pNone[4] && pRed[5] == pNone[5] &&
                        gRed[0] == gRed[1] && std::abs(gRed[2] - gRed[1]) > 1e-5f &&
                        cRedOnly.report().appliedTCA && cRedOnly.report().state == LensCorrectionState::Matched,
                    "Red-only aligned uses Green coord for Red while preserving Lensfun Blue TCA and gains");
        // 3) 只对齐蓝：蓝用绿坐标，红保留镜头库坐标
        const auto gBlue = cBlueOnly.lensGains(48, 36, pBlue);
        requirePass(pBlue[0] == pNone[0] && pBlue[1] == pNone[1] &&
                        pBlue[4] == pBlue[2] && pBlue[5] == pBlue[3] &&
                        gBlue[2] == gBlue[1] && std::abs(gBlue[0] - gBlue[1]) > 1e-5f &&
                        cBlueOnly.report().appliedTCA && cBlueOnly.report().state == LensCorrectionState::Matched,
                    "Blue-only aligned uses Green coord for Blue while preserving Lensfun Red TCA and gains");
        // 4) 两路都对齐：红蓝均与绿坐标一致，且不触发镜头库重复 TCA
        requirePass(pBoth[0] == pBoth[2] && pBoth[1] == pBoth[3] &&
                        pBoth[4] == pBoth[2] && pBoth[5] == pBoth[3] &&
                        (!withDistortion ? !cBoth.hasGeometry() : cBoth.hasGeometry()) &&
                        cBoth.report().appliedTCA && cBoth.report().state == LensCorrectionState::Matched,
                    "both channels aligned matches Green coordinates without running Lensfun TCA");
    }

    // 镜头库无此镜头时：只有单路对齐不能算 appliedTCA；两路都由马赛克对齐才算 appliedTCA 与 Matched。
    LensMetadata unknownLens = meta;
    unknownLens.lensModel = "Unknown Manual 24mm";
    LensCorrectionOptions tcaOnlyOpts;
    tcaOnlyOpts.distortion = false;
    tcaOnlyOpts.tca = true;
    tcaOnlyOpts.vignetting = false;
    CameraCorrection unkHalf(db, unknownLens, tcaOnlyOpts, 600, 540, 3, nullptr, {1.f, 1.f, 1.f}, true, false);
    CameraCorrection unkBoth(db, unknownLens, tcaOnlyOpts, 600, 540, 3, nullptr, {1.f, 1.f, 1.f}, true, true);
    requirePass(!unkHalf.report().appliedTCA && unkHalf.report().state != LensCorrectionState::Matched &&
                    unkBoth.report().appliedTCA && unkBoth.report().state == LensCorrectionState::Matched,
                "appliedTCA requires both Red and Blue to be covered by mosaic alignment or Lensfun");

    // 端到端合成 X-Trans DNG（仅红通道存在马赛克色差，蓝通道无色差）：开启 lensTca 时蓝通道仍必须得到镜头库校正。
    const auto redOnlyPath = dir.file("lens_red_only.dng");
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    const float cx = 299.5f, cy = 269.5f, rMax = std::hypot(cx, cy);
    writeXTransDng(redOnlyPath, 600, 540, pat, [&](int ch, int row, int col) -> double {
        if (ch != 0) return double(evalSlantedRingChannel(float(col), float(row), 600, 540, ch));
        const float dx = float(col) - cx, dy = float(row) - cy, r = std::hypot(dx, dy);
        const float dRad = 0.95f * (r / rMax);
        const float sx = r > 1e-4f ? float(col) - dRad * (dx / r) : float(col);
        const float sy = r > 1e-4f ? float(row) - dRad * (dy / r) : float(row);
        return double(evalSlantedRingChannel(sx, sy, 600, 540, 0));
    }, true);

    auto renderEndToEnd = [&](const std::string& path, bool half, bool dist, bool tca, bool vig,
                              LensCorrectionReport& outLens, RAWXTransDemosaicReport& outXt) {
        auto opts = xtransVersionOptions(5);
        opts.halfSize = half;
        opts.lensDatabase = db;
        opts.lensCorrection.distortion = dist;
        opts.lensCorrection.tca = tca;
        opts.lensCorrection.vignetting = vig;
        RAWProcessor proc;
        ImageData img;
        require(proc.loadFile(path) == ErrorCode::Success && proc.process(opts, img) == ErrorCode::Success, "e2e lens");
        outLens = proc.getLensCorrectionReport();
        outXt = proc.getXTransDemosaicReport();
        return img;
    };
    LensCorrectionReport lr0, lr1;
    RAWXTransDemosaicReport xr0, xr1;
    const auto redNoLens = renderEndToEnd(redOnlyPath, false, false, false, false, lr0, xr0);
    const auto redWithTca = renderEndToEnd(redOnlyPath, false, false, true, false, lr1, xr1);
    requirePass(xr1.applied && xr1.redCaApplied && !xr1.blueCaApplied &&
                    !identical(redNoLens, redWithTca) && lr1.appliedTCA && lr1.state == LensCorrectionState::Matched,
                "end-to-end single-channel mosaic CA still applies Lensfun TCA to the unaligned Blue channel");
#else
    (void)dir;
#endif
}

// 6. 错位曲线与编辑解耦：白平衡切换、重开实例与 AI RAWBayerOverride 覆盖均保持逐位相同的 CA 曲线。
void testWhiteBalanceAndAiOverrideInvariance(const TempDir& dir) {
    const auto dngPath = dir.file("wb_ai_invariance.dng");
    writeMisalignedSlantedXTransDng(dngPath, 600, 540, false);

    RAWProcessor proc;
    require(proc.loadFile(dngPath) == ErrorCode::Success, "load for WB/AI invariance");
    ImageData camImg, custImg, aiImg;
    require(proc.process(xtransVersionOptions(5), camImg) == ErrorCode::Success, "camera WB");
    const auto camRep = proc.getXTransDemosaicReport();

    auto custOpts = xtransVersionOptions(5);
    custOpts.useCameraWhiteBalance = false;
    custOpts.useCustomWhiteBalance = true;
    custOpts.customWhiteBalance[0] = 2.65f;
    custOpts.customWhiteBalance[1] = 1.0f;
    custOpts.customWhiteBalance[2] = 1.12f;
    custOpts.customWhiteBalance[3] = 1.0f;
    require(proc.process(custOpts, custImg) == ErrorCode::Success, "custom WB on same processor");
    const auto custRep = proc.getXTransDemosaicReport();

    // 全新实例首帧直接用自定义白平衡解码，曲线也必须与相机白平衡首帧逐位一致。
    RAWProcessor freshCust;
    ImageData freshCustImg;
    require(freshCust.loadFile(dngPath) == ErrorCode::Success &&
            freshCust.process(custOpts, freshCustImg) == ErrorCode::Success, "fresh processor custom WB");
    const auto freshRep = freshCust.getXTransDemosaicReport();

    auto sameCurve = [](const RAWXTransDemosaicReport& a, const RAWXTransDemosaicReport& b) {
        return std::memcmp(&a.redA1, &b.redA1, sizeof(float)) == 0 &&
               std::memcmp(&a.redA3, &b.redA3, sizeof(float)) == 0 &&
               std::memcmp(&a.blueA1, &b.blueA1, sizeof(float)) == 0 &&
               std::memcmp(&a.blueA3, &b.blueA3, sizeof(float)) == 0;
    };
    requirePass(!camRep.reusedCaEstimate && custRep.reusedCaEstimate &&
                    sameCurve(camRep, custRep) && sameCurve(camRep, freshRep) && identical(custImg, freshCustImg),
                "CA curve is estimated once from unmodified raw samples and is bitwise invariant to WB");

    // 模拟高噪 X-Trans 经 AI 降噪提交 RAWBayerOverride：验证 CA 曲线保持原始逐位一致，同时门控噪声随 (1 - blend) 缩小。
    const auto noisyPath = dir.file("noisy_ai_xtrans.dng");
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    rawlab::quality::DetRng rng(20270102);
    writeXTransDng(noisyPath, 600, 540, pat, [&](int ch, int row, int col) -> double {
        const double clean = evalSlantedRingChannel(float(col), float(row), 600, 540, ch);
        return std::clamp(clean + 0.022 * rng.normal(), 0.0, 0.90);
    }, false);
    RAWProcessor noisyProc;
    ImageData noisyBase, aiHalfImg, aiFullImg;
    require(noisyProc.loadFile(noisyPath) == ErrorCode::Success &&
            noisyProc.process(xtransVersionOptions(5), noisyBase) == ErrorCode::Success, "decode noisy X-Trans");
    const auto rawNoisyRep = noisyProc.getXTransDemosaicReport();
    require(rawNoisyRep.noiseSigmaG > 0.004f, "noisy synthetic X-Trans has elevated raw noiseSigmaG");

    RAWBayerSource cfa;
    require(noisyProc.getCfaMetadata(cfa) && cfa.isXTrans(), "X-Trans CFA metadata ready");
    RAWBayerOverride aiOverride;
    aiOverride.width = cfa.width;
    aiOverride.height = cfa.height;
    aiOverride.normalizedMosaic.resize(size_t(cfa.width) * size_t(cfa.height), 0.32f);
    aiOverride.cameraCorrection.assign(size_t(cfa.width) * size_t(cfa.height), RGB(0.01f, -0.005f, 0.008f));
    aiOverride.blend = 0.5f;
    auto aiOpts = xtransVersionOptions(5);
    aiOpts.bayerOverride = &aiOverride;
    require(noisyProc.process(aiOpts, aiHalfImg) == ErrorCode::Success, "AI blend=0.5 on X-Trans");
    const auto aiHalfRep = noisyProc.getXTransDemosaicReport();

    aiOverride.blend = 1.0f;
    require(noisyProc.process(aiOpts, aiFullImg) == ErrorCode::Success, "AI blend=1.0 on X-Trans");
    const auto aiFullRep = noisyProc.getXTransDemosaicReport();
    requirePass(aiHalfRep.applied && aiFullRep.applied && aiFullRep.reusedCaEstimate &&
                    sameCurve(rawNoisyRep, aiHalfRep) && sameCurve(rawNoisyRep, aiFullRep) &&
                    std::abs(aiHalfRep.noiseSigmaG - 0.5f * rawNoisyRep.noiseSigmaG) < 1e-4f &&
                    aiFullRep.noiseSigmaG <= 2.0e-4f,
                "AI RAWBayerOverride scales down demosaic noiseSigmaG by (1 - blend) while keeping raw CA curve");
}

// 7. 统一总兜底、半尺寸预览保持、中途取消恢复与 1/3/8 线程逐位一致性。
void testFallbacksCancellationAndThreads(const TempDir& dir) {
    // 7a. 无法识别的 6x6 排列（保留 3x3 绿骨架以兼容 Markesteijn，但交换一对红蓝破坏标准富士 6x6 周期对称）回退到 Markesteijn
    uint8_t badPat[6][6]{};
    fillCanonicalPattern(badPat);
    std::swap(badPat[0][1], badPat[0][4]);
    const auto badPath = dir.file("bad_pattern.dng");
    writeXTransDng(badPath, 540, 540, badPat, [](int, int y, int x) { return 0.25 + 0.1 * std::sin(0.05 * (x + y)); });
    RAWProcessor badProc;
    ImageData badV5, badMk;
    auto mkOpts = xtransVersionOptions(5);
    mkOpts.xTransDemosaic = XTransDemosaicMethod::Markesteijn;
    require(badProc.loadFile(badPath) == ErrorCode::Success &&
            badProc.process(xtransVersionOptions(5), badV5) == ErrorCode::Success, "decode unrecognized 6x6");
    const auto badRep = badProc.getXTransDemosaicReport();
    badMk = develop(badPath, mkOpts);
    requirePass(badRep.requested && !badRep.applied &&
                    badRep.fallbackReason == XTransFallbackReason::UnrecognizedPattern && identical(badV5, badMk),
                "unrecognized 6x6 pattern falls back cleanly to Markesteijn");

    // 7b. 图像尺寸 < 528（516x516 在 Markesteijn 允许范围内但低于新方法盲估最小尺寸）回退到 Markesteijn
    uint8_t goodPat[6][6]{};
    fillCanonicalPattern(goodPat);
    const auto tinyPath = dir.file("small_516x516.dng");
    writeXTransDng(tinyPath, 516, 516, goodPat, [](int, int y, int x) { return 0.3 + 0.01 * ((x + y) % 5); });
    RAWProcessor tinyProc;
    ImageData tinyV5;
    require(tinyProc.loadFile(tinyPath) == ErrorCode::Success &&
            tinyProc.process(xtransVersionOptions(5), tinyV5) == ErrorCode::Success, "decode small 516x516");
    const auto tinyRep = tinyProc.getXTransDemosaicReport();
    requirePass(tinyRep.requested && !tinyRep.applied &&
                    tinyRep.fallbackReason == XTransFallbackReason::ImageTooSmall &&
                    identical(tinyV5, develop(tinyPath, mkOpts)),
                "image smaller than kMinXTransAlignedDim falls back cleanly to Markesteijn");

    // 7c. 半尺寸预览保持不变（1056x1056 半尺寸为 528x528 >= 512）
    const auto halfFullPath = dir.file("half_preview_1056.dng");
    writeMisalignedSlantedXTransDng(halfFullPath, 1056, 1056, false);
    auto v4Half = xtransVersionOptions(4), v5Half = xtransVersionOptions(5);
    v4Half.halfSize = v5Half.halfSize = true;
    requirePass(identical(develop(halfFullPath, v4Half), develop(halfFullPath, v5Half)),
                "half-size preview path remains unchanged in v5");

    // 7d. 1、3、8 线程逐位相同
    const auto fullPath = dir.file("cancel_threads.dng");
    writeMisalignedSlantedXTransDng(fullPath, 600, 540, false);
    auto decodeWithThreads = [&](int workers) {
        CpuExecutor::ScopedMaxThreads guard(workers);
        return develop(fullPath, xtransVersionOptions(5));
    };
    const auto outT1 = decodeWithThreads(1);
    const auto outT3 = decodeWithThreads(3);
    const auto outT8 = decodeWithThreads(8);
    requirePass(identical(outT1, outT3) && identical(outT1, outT8),
                "1, 3, and 8 worker threads produce bitwise-identical X-Trans v5 output");

    // 7e. 开头整片纯黑（前 160 行 = 96,000 像素全黑为 0）的马赛克在第 2 行带中途抛 bad_alloc（此时第 1 行带已改写 image），
    //     必须无条件精确还原全部像素，使回退结果与直接走 Markesteijn 逐位相同。
    const auto blackTopPath = dir.file("black_top_oom.dng");
    writeXTransDng(blackTopPath, 600, 540, goodPat, [](int ch, int y, int x) -> double {
        if (y < 160) return 0.0;
        const double wave = 0.35 + 0.25 * std::sin(0.09 * x + ch) * std::cos(0.07 * y - ch);
        return std::clamp(wave, 0.0, 0.85);
    });
    const auto directMk = develop(blackTopPath, mkOpts);
    struct FailBandGuard {
        explicit FailBandGuard(int b) { xtrans::setXTransFailBandForTesting(b); }
        ~FailBandGuard() { xtrans::setXTransFailBandForTesting(-1); }
    };
    RAWProcessor oomProc;
    ImageData oomFallbackImg;
    {
        FailBandGuard failAtBand2(2);
        require(oomProc.loadFile(blackTopPath) == ErrorCode::Success &&
                oomProc.process(xtransVersionOptions(5), oomFallbackImg) == ErrorCode::Success,
                "mid-band OOM falls back to Markesteijn");
    }
    const auto oomRep = oomProc.getXTransDemosaicReport();
    requirePass(oomRep.requested && !oomRep.applied &&
                    oomRep.fallbackReason == XTransFallbackReason::OutOfMemory &&
                    identical(oomFallbackImg, directMk),
                "pure-black top mosaic restores modified bands before OOM fallback, matching Markesteijn bit-for-bit");

    // 7f. 中途取消抛出 ProcessingCancelled，重载及会话重渲染均正常恢复
    struct CancelCounter {
        std::atomic<int> polls{0};
        int triggerAt = 4;
    } counter;
    auto cancelCb = [](void* ctx) -> int32_t {
        auto* c = static_cast<CancelCounter*>(ctx);
        return (++c->polls >= c->triggerAt) ? 1 : 0;
    };
    RAWProcessor cancelProc;
    require(cancelProc.loadFile(fullPath) == ErrorCode::Success, "load before cancel");
    ImageData cancelledOut, recoveredOut;
    bool caughtCancel = false;
    {
        ProcessingCancellationScope scope({cancelCb, &counter});
        try {
            cancelProc.process(xtransVersionOptions(5), cancelledOut);
        } catch (const ProcessingCancelled&) {
            caughtCancel = true;
        }
    }
    require(cancelProc.loadFile(fullPath) == ErrorCode::Success &&
            cancelProc.process(xtransVersionOptions(5), recoveredOut) == ErrorCode::Success,
            "reload and re-decode after cancel");
    requirePass(caughtCancel && cancelledOut.pixels.empty() && identical(recoveredOut, outT8),
                "cancelling mid-demosaic leaves no partial image and cleanly re-decodes");
}

// 8. 先增后减五阶回弯色差拟合（模拟第 22 张超广角变焦镜头形态）与方位不对称、低权重占比、外沿恒定截断四重门禁验证。
void testQuinticZonalCurveAndFiveGuards() {
    constexpr int w = 960, h = 720;
    uint8_t pat[6][6]{};
    fillCanonicalPattern(pat);
    const float cx = 0.5f * float(w - 1), cy = 0.5f * float(h - 1), rMax = std::hypot(cx, cy);
    auto multiRing = [&](float x, float y, float maxRadiusNorm) noexcept -> float {
        const float r = std::hypot(x - cx, y - cy);
        if (r / rMax > maxRadiusNorm) return 0.24f;
        float base = 0.16f;
        for (float r0 = 56.0f; r0 <= rMax * maxRadiusNorm - 10.0f; r0 += 32.0f) {
            const float d = std::abs(r - r0);
            if (d < 5.5f) base += 0.42f * std::exp(-(d * d) / (2.0f * 1.25f * 1.25f));
        }
        return std::clamp(base, 0.0f, 0.86f);
    };
    auto evalView = [&](const auto& shiftFn, float maxRingRho = 0.96f) {
        std::vector<uint16_t> rawBuf(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t ch = pat[y % 6][x % 6];
                const float dx = float(x) - cx, dy = float(y) - cy, r = std::hypot(dx, dy);
                const float rho = r / rMax;
                float sx = float(x), sy = float(y);
                if (ch != 1 && r > 1e-4f) {
                    const float dRad = shiftFn(ch, x, y, rho);
                    sx -= dRad * (dx / r);
                    sy -= dRad * (dy / r);
                }
                const float v = multiRing(sx, sy, maxRingRho);
                rawBuf[size_t(y) * size_t(w) + size_t(x)] =
                    uint16_t(std::clamp<long>(std::lround(v * 65535.0f), 0L, 65535L));
            }
        }
        xtrans::XTransRawMosaicView view;
        view.rawImage = rawBuf.data();
        view.rawPitch = size_t(w);
        view.width = w;
        view.height = h;
        std::memcpy(view.xtrans, pat, sizeof(pat));
        return xtrans::estimateXTransRadialCaFromRaw(view);
    };

    // 8a. 先增后减五阶回弯曲线（中场峰值 ~ +2.15 px，四角回落至 ~ +0.78 px）：旧版强正则会压成直线外推至 ~3.8 px，新版五阶模型四段残差均在 ±0.20 px 内。
    auto bellCurve = [](float rho) noexcept {
        const float r2 = rho * rho;
        return 4.50f * rho - 1.40f * rho * r2 - 3.60f * rho * r2 * r2;
    };
    const auto bellRep = evalView([&](int ch, int, int, float rho) {
        return (ch == 0) ? bellCurve(rho) : (-0.35f * bellCurve(rho));
    });
    requirePass(bellRep.redApplied && bellRep.redInlierWeightFrac >= 0.57f &&
                    std::abs(bellRep.evalRed(0.55f) - bellCurve(0.55f)) < 0.14f &&
                    std::abs(bellRep.evalRed(0.86f) - bellCurve(0.86f)) < 0.18f &&
                    std::abs(bellRep.redZoneAfter[3]) <= 0.20f,
                "quintic radial CA model accurately tracks non-monotonic corner bend-back within 0.20 px");

    // 8b. 左右半边方向相反的偏心错位（棋盘格两半看到相同混合分布，必须靠分方位与在线权重占比拦截）。
    const auto asymRep = evalView([&](int, int x, int, float rho) {
        return (float(x) < cx ? 1.15f : -0.95f) * rho;
    });
    requirePass(!asymRep.applied && !asymRep.redApplied && !asymRep.blueApplied,
                "left-vs-right azimuthal contradiction is rejected even when checkerboard sees both halves");

    // 8c. 内点数虽超过 30 个、但占总有效权重不足 57%（仅 1/3 网格落在曲线上、其余 2/3 散落偏离）时，不因点数多而免检。
    const auto lowShareRep = evalView([&](int, int x, int y, float rho) {
        const int cell = ((x / 36) + 2 * (y / 36)) % 3;
        return (cell == 0) ? (1.10f * rho) : ((cell == 1) ? (-0.95f * rho) : (0.15f * rho));
    });
    requirePass(lowShareRep.redInliers >= 25 && lowShareRep.redInlierWeightFrac < 0.57f && !lowShareRep.redApplied,
                "unconditional inlier weight share check blocks high-count (<57% share) coincidental fits");

    // 8d. 外沿无边缘（仅 rho <= 0.64 存在环状纹理）：最外可靠内点半径以外位移严格保持恒定、绝不继续外推增大。
    const auto clampRep = evalView([&](int ch, int, int, float rho) {
        return (ch == 0 ? 1.60f : -0.80f) * rho;
    }, 0.66f);
    requirePass(clampRep.redApplied && clampRep.redMaxRho >= 0.52f && clampRep.redMaxRho <= 0.72f &&
                    std::abs(clampRep.evalRed(0.99f) - clampRep.evalRed(clampRep.redMaxRho)) < 1e-5f,
                "displacement holds strictly constant beyond maxSupportedRho without corner extrapolation");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 3 && std::string(argv[1]) == "--photo") {
            return rawlab::test::xtrans_inspect::inspectExternalPhotos(argc, argv);
        }
        const TempDir dir("rawlab-xtrans-demosaic");
        testUniformColorDcConservation();
        testPatternShiftAndSampleFidelity();
        testInsufficientEvidenceAndSplitHalfGuard(dir);
        testFullPipelineVersionsAndSlantedLineRipple(dir);
        testLensTcaPerChannelCoordination(dir);
        testWhiteBalanceAndAiOverrideInvariance(dir);
        testFallbacksCancellationAndThreads(dir);
        testQuinticZonalCurveAndFiveGuards();
        rawlab::test::xtrans_review4::runReview4RegressionSuite(dir);
        return rawlab::test::exitCode();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
