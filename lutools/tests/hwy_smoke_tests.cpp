#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "hwy_smoke_tests.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

#include "test_harness.h"
#include "backends/cpu_hwy/eaw_hwy.h"
#include "base/hdr_half.h"
#include "backends/cpu_hwy/hdr_hwy.h"
#include "base/hdr_resample.h"
#include "base/hdr_srgb_lut.h"
#include "backends/cpu_hwy/lut_hwy.h"
#include "domain/color/lut_interpolation.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/color/photo_rendering.h"
#include "base/simd_float.h"
#include "sony2fuji/color_converter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::test::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

void mulAddArray(const float* HWY_RESTRICT a, const float* HWY_RESTRICT b,
                 const float* HWY_RESTRICT c, float* HWY_RESTRICT out, size_t count) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        const auto va = hn::LoadU(d, a + i);
        const auto vb = hn::LoadU(d, b + i);
        const auto vc = hn::LoadU(d, c + i);
        hn::StoreU(hn::MulAdd(va, vb, vc), d, out + i);
    }
    for (; i < count; ++i) {
        out[i] = a[i] * b[i] + c[i];
    }
}

int64_t currentTargetId() {
    return HWY_TARGET;
}

} // namespace sony2fuji::test::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::test {
HWY_EXPORT(mulAddArray);
HWY_EXPORT(currentTargetId);

void runHighwaySmokeTest() {
    constexpr size_t kCount = 137;
    std::vector<float> a(kCount), b(kCount), c(kCount), out(kCount);
    for (size_t i = 0; i < kCount; ++i) {
        a[i] = 0.25f * static_cast<float>(i % 19) - 1.5f;
        b[i] = 0.125f * static_cast<float>((i * 7) % 23) + 0.5f;
        c[i] = -0.375f * static_cast<float>((i * 3) % 11);
    }

    HWY_DYNAMIC_DISPATCH(mulAddArray)(a.data(), b.data(), c.data(), out.data(), kCount);
    const int64_t target = HWY_DYNAMIC_DISPATCH(currentTargetId)();
    const char* targetName = hwy::TargetName(target);
    std::cout << "Highway active target: " << (targetName ? targetName : "unknown") << '\n';

    float maxErr = 0.0f;
    bool allFinite = true;
    for (size_t i = 0; i < kCount; ++i) {
        const float expected = a[i] * b[i] + c[i];
        allFinite = allFinite && std::isfinite(out[i]);
        maxErr = std::max(maxErr, std::fabs(out[i] - expected));
    }

    rawlab::test::checkPass(allFinite && maxErr <= 1e-5f,
                            "Highway dynamic dispatch MulAdd matches scalar reference");
    rawlab::test::checkPass(target != 0 && hwy::SupportedTargets() != 0,
                            "Highway dynamic dispatch selects a valid runtime target");
#if defined(__aarch64__) || defined(_M_ARM64)
    rawlab::test::checkPass((hwy::SupportedTargets() & (HWY_NEON | HWY_NEON_WITHOUT_AES)) != 0,
                            "ARM64 host supports Highway NEON target");
#endif
}

void testWave2BSdrHighwayKernels() {
    using rawlab::test::checkPass;

    // 1. simd_hwy via simd_float.h (blur121RowHorizontal & sum3RowPackedRgb)
    for (int width : {1, 2, 3, 7, 17, 131}) {
        std::vector<RGB> src(static_cast<size_t>(width));
        std::vector<float> srow(static_cast<size_t>(width));
        std::vector<float> blurDst(static_cast<size_t>(width));
        std::vector<RGB> sumDst(static_cast<size_t>(width));
        for (int x = 0; x < width; ++x) {
            src[static_cast<size_t>(x)] = RGB(0.1f + 0.01f * (x % 19), 0.25f + 0.02f * (x % 11), 0.7f - 0.03f * (x % 7));
            srow[static_cast<size_t>(x)] = src[static_cast<size_t>(x)].r;
        }
        sony2fuji::simd::blur121RowHorizontal(srow.data(), blurDst.data(), width);
        sony2fuji::simd::sum3RowPackedRgb(&src[0].r, &sumDst[0].r, width);
        float maxBlurErr = 0.0f, maxSumErr = 0.0f;
        for (int x = 0; x < width; ++x) {
            const float sl = srow[static_cast<size_t>(std::max(0, x - 1))];
            const float sc = srow[static_cast<size_t>(x)];
            const float sr = srow[static_cast<size_t>(std::min(width - 1, x + 1))];
            const float refBlur = (sl + 2.0f * sc + sr) * 0.25f;
            const RGB& l = src[static_cast<size_t>(std::max(0, x - 1))];
            const RGB& c = src[static_cast<size_t>(x)];
            const RGB& r = src[static_cast<size_t>(std::min(width - 1, x + 1))];
            const RGB refSum(l.r + c.r + r.r, l.g + c.g + r.g, l.b + c.b + r.b);
            maxBlurErr = std::max(maxBlurErr, std::abs(blurDst[x] - refBlur));
            maxSumErr = std::max({maxSumErr, std::abs(sumDst[x].r - refSum.r), std::abs(sumDst[x].g - refSum.g), std::abs(sumDst[x].b - refSum.b)});
        }
        checkPass(maxBlurErr < 1e-6f && maxSumErr < 1e-6f,
                  "simd_hwy blur121RowHorizontal/sum3RowPackedRgb exact for width=" + std::to_string(width));
    }

    // 2. lut_hwy trilinear & tetrahedral interpolation + non-finite safety
    {
        constexpr int N = 5;
        std::vector<RGB> table(static_cast<size_t>(N * N * N));
        for (int b = 0; b < N; ++b) {
            for (int g = 0; g < N; ++g) {
                for (int r = 0; r < N; ++r) {
                    const float fr = static_cast<float>(r) / (N - 1);
                    const float fg = static_cast<float>(g) / (N - 1);
                    const float fb = static_cast<float>(b) / (N - 1);
                    table[static_cast<size_t>((b * N + g) * N + r)] = RGB(
                        0.9f * fr + 0.1f * fg, 0.85f * fg + 0.15f * fb, 0.8f * fb + 0.2f * fr);
                }
            }
        }
        const RGB low(0.05f, 0.05f, 0.05f), high(0.95f, 0.95f, 0.95f);
        std::vector<RGB> inputs(131);
        for (size_t i = 0; i < inputs.size(); ++i) {
            inputs[i] = RGB(-0.05f + 0.009f * float(i), 0.02f + 0.008f * float((i * 5) % 131), 0.1f + 0.007f * float((i * 11) % 131));
        }
        inputs[0] = RGB(std::numeric_limits<float>::quiet_NaN(), 0.5f, std::numeric_limits<float>::infinity());
        auto normCoord = [&](float v, float lo, float hi) {
            return std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
        };
        for (bool tet : {false, true}) {
            std::vector<RGB> got(inputs.size());
            sony2fuji::lut_hwy::applyLutBuffer(table.data(), N, low, high, false, tet, inputs.data(), got.data(), inputs.size());
            float maxErr = 0.0f;
            bool nfOk = true;
            for (size_t i = 0; i < inputs.size(); ++i) {
                const float nr = normCoord(inputs[i].r, low.r, high.r);
                const float ng = normCoord(inputs[i].g, low.g, high.g);
                const float nb = normCoord(inputs[i].b, low.b, high.b);
                const RGB ref = tet
                    ? sony2fuji::detail::tetrahedralLUT(table.data(), N, nr, ng, nb)
                    : sony2fuji::detail::interpolateLUT(table.data(), N, nr, ng, nb);
                for (int c = 0; c < 3; ++c) {
                    const float a = c == 0 ? got[i].r : (c == 1 ? got[i].g : got[i].b);
                    const float b = c == 0 ? ref.r : (c == 1 ? ref.g : ref.b);
                    if (std::isnan(a) && std::isnan(b)) continue;
                    if (!std::isfinite(a) || !std::isfinite(b)) { nfOk = false; continue; }
                    maxErr = std::max(maxErr, std::abs(a - b));
                }
            }
            checkPass(nfOk && maxErr < 1e-6f,
                      std::string("lut_hwy parity tet=") + (tet ? "1" : "0"));
        }

        // Chunk-size bit-identity (131-px row chunks vs 4096/419-px flat chunks) for trilinear/tetrahedral & VLT/non-VLT
        constexpr size_t kTotal = 131u * 97u;
        std::vector<RGB> chunkSrc(kTotal);
        for (size_t i = 0; i < kTotal; ++i) {
            chunkSrc[i] = RGB(
                -0.02f + 1.05f * static_cast<float>(i % 131) / 130.0f,
                -0.01f + 1.02f * static_cast<float>((i * 7) % 97) / 96.0f,
                0.0f + 1.0f * static_cast<float>((i * 13) % 89) / 88.0f);
        }
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        chunkSrc[0] = RGB(qnan, 0.5f, 0.25f);
        chunkSrc[130] = RGB(0.4f, qnan, -inf);
        chunkSrc[131 * 96 + 130] = RGB(inf, -inf, -qnan);
        chunkSrc[4096 + 418] = RGB(0.8f, 0.9f, qnan);

        for (bool isVlt : {false, true}) {
            const RGB domLo = isVlt ? RGB(0.0f, 0.0f, 0.0f) : low;
            const RGB domHi = isVlt ? RGB(1.0f, 1.0f, 1.0f) : high;
            for (bool tet : {false, true}) {
                std::vector<RGB> rowOut(kTotal), flatOut(kTotal), inPlaceOut = chunkSrc;
                for (size_t off = 0; off < kTotal; off += 131) {
                    const size_t n = std::min<size_t>(131, kTotal - off);
                    sony2fuji::lut_hwy::applyLutBuffer(
                        table.data(), N, domLo, domHi, isVlt, tet,
                        chunkSrc.data() + off, rowOut.data() + off, n);
                    sony2fuji::lut_hwy::applyLutBuffer(
                        table.data(), N, domLo, domHi, isVlt, tet,
                        inPlaceOut.data() + off, inPlaceOut.data() + off, n);
                }
                for (size_t off = 0; off < kTotal; off += 4096) {
                    const size_t n = std::min<size_t>(4096, kTotal - off);
                    sony2fuji::lut_hwy::applyLutBuffer(
                        table.data(), N, domLo, domHi, isVlt, tet,
                        chunkSrc.data() + off, flatOut.data() + off, n);
                }
                checkPass(std::memcmp(rowOut.data(), flatOut.data(), kTotal * sizeof(RGB)) == 0 &&
                          std::memcmp(rowOut.data(), inPlaceOut.data(), kTotal * sizeof(RGB)) == 0,
                          std::string("lut_hwy 131-px vs 4096/419-px bit-identical vlt=") +
                          (isVlt ? "1" : "0") + " tet=" + (tet ? "1" : "0"));
                checkPass(std::isnan(rowOut[0].r) && std::isnan(rowOut[0].g) && std::isnan(rowOut[0].b) &&
                          std::isnan(rowOut[130].g) && std::isnan(rowOut[131 * 96 + 130].r) &&
                          std::isnan(rowOut[4096 + 418].b),
                          std::string("lut_hwy tail NaN propagation vlt=") +
                          (isVlt ? "1" : "0") + " tet=" + (tet ? "1" : "0"));
            }
        }
    }

    // 3. photo_color_hwy chunk-length invariance + parity vs scalar formulas
    {
        std::vector<RGB> src(131);
        for (size_t i = 0; i < src.size(); ++i) {
            src[i] = RGB(-0.02f + 0.015f * float(i % 97), 0.003f + 0.012f * float((i * 3) % 89), 0.05f + 0.018f * float((i * 7) % 73));
        }
        std::vector<RGB> fullDisp(src.size()), rowDisp(src.size());
        sony2fuji::photo_color_hwy::applyNeutralDisplay(src.data(), fullDisp.data(), src.size());
        // Calling on 17-pixel chunks must match calling on 131 pixels bit-identically
        for (size_t off = 0; off < src.size(); off += 17) {
            const size_t n = std::min<size_t>(17, src.size() - off);
            sony2fuji::photo_color_hwy::applyNeutralDisplay(src.data() + off, rowDisp.data() + off, n);
        }
        checkPass(std::memcmp(fullDisp.data(), rowDisp.data(), src.size() * sizeof(RGB)) == 0,
                  "photo_color_hwy::applyNeutralDisplay is chunk-alignment invariant");

        float maxDispErr = 0.0f;
        for (size_t i = 0; i < src.size(); ++i) {
            maxDispErr = std::max({maxDispErr,
                std::abs(fullDisp[i].r - sony2fuji::neutralDisplay(src[i].r)),
                std::abs(fullDisp[i].g - sony2fuji::neutralDisplay(src[i].g)),
                std::abs(fullDisp[i].b - sony2fuji::neutralDisplay(src[i].b))});
        }
        checkPass(maxDispErr < 1e-5f, "photo_color_hwy::applyNeutralDisplay matches scalar neutralDisplay");

        std::vector<RGB> enc(src.size()), dec(src.size());
        sony2fuji::photo_color_hwy::applySrgbEncode(src.data(), enc.data(), src.size());
        sony2fuji::photo_color_hwy::applySrgbDecode(enc.data(), dec.data(), src.size());
        float maxRoundErr = 0.0f;
        for (size_t i = 0; i < src.size(); ++i) {
            maxRoundErr = std::max({maxRoundErr,
                std::abs(dec[i].r - src[i].r), std::abs(dec[i].g - src[i].g), std::abs(dec[i].b - src[i].b)});
        }
        checkPass(maxRoundErr < 2e-5f, "photo_color_hwy sRGB encode/decode round-trip within 2e-5");

        const float flogMat[9] = {1.05f, -0.03f, -0.02f, -0.01f, 1.02f, -0.01f, 0.01f, -0.02f, 1.01f};
        std::vector<RGB> logBuf(src.size());
        sony2fuji::photo_color_hwy::applyMatrixAndLogEncode(src.data(), logBuf.data(), src.size(), flogMat, false);
        sony2fuji::photo_color_hwy::applyLogDecodeAndNeutralDisplay(logBuf.data(), src.size(), false);
        bool allFlogFinite = true;
        for (const RGB& p : logBuf) {
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
                allFlogFinite = false;
                break;
            }
        }
        checkPass(allFlogFinite, "photo_color_hwy F-Log2 encode/decode finite");

        // Unaligned lengths (7, 17, 1023) NaN / +/-Inf propagation regression checks
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        const float nonZeroMat[9] = {1.f, 0.05f, 0.05f, 0.05f, 1.f, 0.05f, 0.05f, 0.05f, 1.f};
        auto nearOne = [](float v) { return std::isfinite(v) && std::abs(v - 1.0f) <= 1e-6f; };
        for (size_t len : {size_t(7), size_t(17), size_t(1023)}) {
            std::vector<RGB> nfSrc(len, RGB(0.1845f, 0.5f, 0.9f));
            nfSrc[0] = RGB(qnan, inf, -inf);
            nfSrc[len / 2] = RGB(-inf, -qnan, inf);
            nfSrc[len - 2] = RGB(1e20f, qnan, -0.25f);
            nfSrc[len - 1] = RGB(qnan, inf, -inf);

            std::vector<RGB> nfDst(len);
            sony2fuji::photo_color_hwy::applyNeutralDisplay(nfSrc.data(), nfDst.data(), len);
            const bool ndOk =
                std::isnan(nfDst[0].r) && nearOne(nfDst[0].g) && nfDst[0].b == 0.0f &&
                nfDst[len / 2].r == 0.0f && std::isnan(nfDst[len / 2].g) && nearOne(nfDst[len / 2].b) &&
                nearOne(nfDst[len - 2].r) && std::isnan(nfDst[len - 2].g) && nfDst[len - 2].b == 0.0f &&
                std::isnan(nfDst[len - 1].r) && nearOne(nfDst[len - 1].g) && nfDst[len - 1].b == 0.0f;
            checkPass(ndOk, "photo_color_hwy::applyNeutralDisplay NaN/+Inf/-Inf on len=" + std::to_string(len));

            // Use non-zero matrix entries so 0 * Inf cross-terms do not turn uniform +/-Inf into NaN.
            std::vector<RGB> logSrc(len, RGB(0.1845f, 0.5f, 0.9f));
            logSrc[0] = RGB(qnan, 0.25f, 0.5f);
            logSrc[1] = RGB(inf, inf, inf);
            logSrc[len / 2] = RGB(-inf, -inf, -inf);
            logSrc[len - 2] = RGB(1e20f, 0.5f, -0.25f);
            logSrc[len - 1] = RGB(-qnan, 0.3f, 0.7f);

            for (bool isFLog : {false, true}) {
                std::vector<RGB> logEnc(len), logDec(len);
                sony2fuji::photo_color_hwy::applyMatrixAndLogEncode(logSrc.data(), logEnc.data(), len, nonZeroMat, isFLog);
                const bool encOk =
                    std::isnan(logEnc[0].r) &&
                    logEnc[1].r == 1.0f && logEnc[1].g == 1.0f && logEnc[1].b == 1.0f &&
                    logEnc[len / 2].r == 0.0f && logEnc[len / 2].g == 0.0f && logEnc[len / 2].b == 0.0f &&
                    logEnc[len - 2].r == 1.0f && logEnc[len - 2].g == 1.0f && logEnc[len - 2].b == 1.0f &&
                    std::isnan(logEnc[len - 1].r);
                checkPass(encOk, std::string("photo_color_hwy::applyMatrixAndLogEncode NaN/Inf isFLog=") +
                          (isFLog ? "1" : "0") + " len=" + std::to_string(len));

                logDec = nfSrc;
                sony2fuji::photo_color_hwy::applyLogDecodeAndNeutralDisplay(logDec.data(), len, isFLog);
                const bool decOk =
                    std::isnan(logDec[0].r) && nearOne(logDec[0].g) && logDec[0].b == 0.0f &&
                    logDec[len / 2].r == 0.0f && std::isnan(logDec[len / 2].g) && nearOne(logDec[len / 2].b) &&
                    nearOne(logDec[len - 2].r) && std::isnan(logDec[len - 2].g) && logDec[len - 2].b == 0.0f &&
                    std::isnan(logDec[len - 1].r) && nearOne(logDec[len - 1].g) && logDec[len - 1].b == 0.0f;
                checkPass(decOk, std::string("photo_color_hwy::applyLogDecodeAndNeutralDisplay NaN/Inf isFLog=") +
                          (isFLog ? "1" : "0") + " len=" + std::to_string(len));
            }
        }
    }

    // 4. eaw_hwy direct smoke test (filterScaleRow, accumulateThresholded, sumEnergy)
    {
        constexpr int W = 33, H = 9, step = 1;
        std::vector<float> plane(static_cast<size_t>(W * H * 3));
        for (size_t i = 0; i < plane.size(); ++i) {
            plane[i] = 0.25f * std::sin(0.17f * static_cast<float>(i)) + 1.5f;
        }
        const float* rows[5] = {
            plane.data() + 2 * W * 3,
            plane.data() + 3 * W * 3,
            plane.data() + 4 * W * 3,
            plane.data() + 5 * W * 3,
            plane.data() + 6 * W * 3,
        };
        std::vector<float> next(W * 3), detail(W * 3), accum(W * 3, 0.0f);
        const float invVar[3] = {1.2f, 1.4f, 1.3f};
        sony2fuji::eaw_hwy::filterScaleRow(rows, rows[2], next.data(), detail.data(), W, W, 0, step, invVar);
        const float thresh[3] = {0.05f, 0.08f, 0.06f};
        sony2fuji::eaw_hwy::accumulateThresholded(detail.data(), accum.data(), W, thresh);
        double energy[3]{};
        sony2fuji::eaw_hwy::sumEnergy(detail.data(), W, energy);
        checkPass(std::isfinite(energy[0]) && energy[0] >= 0.0 && std::isfinite(accum[10]),
                  "eaw_hwy filterScaleRow + accumulateThresholded + sumEnergy finite");
    }
}

void testWave2BHdrHighwayKernels() {
    using rawlab::test::checkPass;
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // 1. allFiniteRgb, validateAndMaxLuma, maxRgbChannel across non-aligned counts
    for (size_t n : {size_t(1), size_t(3), size_t(7), size_t(17), size_t(131)}) {
        std::vector<RGB> px(n);
        float expectedLumaMax = 0.0f;
        float expectedChanMax = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            px[i] = RGB(0.1f + 0.03f * float(i % 29), 0.2f + 0.05f * float((i * 3) % 19), -0.02f + 0.04f * float((i * 7) % 23));
            const float y = (.2126f * px[i].r + .7152f * px[i].g) + .0722f * px[i].b;
            expectedLumaMax = std::max(expectedLumaMax, y);
            expectedChanMax = std::max({expectedChanMax, px[i].r, px[i].g, px[i].b});
        }
        float gotLuma = -std::numeric_limits<float>::infinity();
        float gotChan = -std::numeric_limits<float>::infinity();
        checkPass(sony2fuji::hdr_hwy::allFiniteRgb(px.data(), n) &&
                  sony2fuji::hdr_hwy::validateAndMaxLuma(px.data(), n, gotLuma) &&
                  sony2fuji::hdr_hwy::maxRgbChannel(px.data(), n, gotChan) &&
                  std::abs(gotLuma - expectedLumaMax) <= 1e-6f &&
                  std::abs(gotChan - expectedChanMax) <= 1e-6f,
                  "hdr_hwy finite/max reductions match for count=" + std::to_string(n));

        px.back().b = qnan;
        float nanLuma = 0.0f, nanChan = 0.0f;
        checkPass(!sony2fuji::hdr_hwy::allFiniteRgb(px.data(), n) &&
                  !sony2fuji::hdr_hwy::validateAndMaxLuma(px.data(), n, nanLuma) &&
                  !sony2fuji::hdr_hwy::maxRgbChannel(px.data(), n, nanChan),
                  "hdr_hwy finite checks reject tail NaN for count=" + std::to_string(n));
    }

    // 2. applyExposureWb, applyToneHdr, applyHdrGrade, applyLimitHdrLuminance, computeStopsRow
    {
        constexpr size_t n = 131;
        std::vector<RGB> src(n), dst(n);
        for (size_t i = 0; i < n; ++i) {
            src[i] = RGB(0.05f + 0.04f * float(i), 0.03f + 0.03f * float((i * 5) % 97), 0.01f + 0.02f * float((i * 7) % 83));
        }
        src[0] = {0.0f, 0.0f, 0.0f};
        src[1] = {0.18f, 0.18f, 0.18f};
        src[2] = {4.0f, 2.5f, 1.2f};

        sony2fuji::hdr_hwy::applyExposureWb(src.data(), dst.data(), n, 1.5f, 1.0f, 0.75f);
        checkPass(std::abs(dst[1].r - 0.27f) < 1e-6f && std::abs(dst[1].g - 0.18f) < 1e-6f &&
                  std::abs(dst[1].b - 0.135f) < 1e-6f,
                  "hdr_hwy::applyExposureWb scales channels accurately");

        auto toneBuf = src;
        sony2fuji::hdr_hwy::applyToneHdr(toneBuf.data(), n, 40.0f, -30.0f, 25.0f, 15.0f);
        checkPass(toneBuf[0].r == 0.0f && toneBuf[0].g == 0.0f && toneBuf[0].b == 0.0f &&
                  std::all_of(toneBuf.begin(), toneBuf.end(), [](const RGB& p) {
                      return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
                  }),
                  "hdr_hwy::applyToneHdr preserves black and produces finite results");

        const float lum[4] = {0.2f, -0.1f, 0.3f, 0.05f};
        const float cr[4] = {0.1f, -0.05f, 0.2f, 0.0f};
        const float cg[4] = {0.0f, 0.05f, -0.1f, 0.02f};
        const float cb[4] = {-0.1f, 0.02f, 0.15f, -0.03f};
        auto gradeA = src, gradeB = src;
        sony2fuji::hdr_hwy::applyHdrGrade(gradeA.data(), n, 50.0f, 0.0f, lum, cr, cg, cb);
        sony2fuji::hdr_hwy::applyHdrGrade(gradeB.data(), n, 75.0f, -20.0f, lum, cr, cg, cb);
        checkPass(gradeA[0].r == 0.0f && std::isfinite(gradeA[2].r) && std::isfinite(gradeB[2].r) &&
                  (gradeA[2].r != gradeB[2].r),
                  "hdr_hwy::applyHdrGrade default and custom blending/balance produce finite distinct outputs");

        auto limitBuf = src;
        sony2fuji::hdr_hwy::applyLimitHdrLuminance(limitBuf.data(), n, 1.0, 1.0);
        const float peakY = (.2126f * limitBuf[2].r + .7152f * limitBuf[2].g) + .0722f * limitBuf[2].b;
        checkPass(peakY <= 2.0f + 1e-5f && std::abs(limitBuf[1].r - 0.18f) < 1e-6f,
                  "hdr_hwy::applyLimitHdrLuminance compresses above knee and preserves below knee");

        std::vector<float> stops(n);
        sony2fuji::hdr_hwy::computeStopsRow(src.data(), stops.data(), static_cast<int>(n));
        checkPass(std::abs(stops[0] - (-16.0f)) < 1e-4f &&
                  std::abs(stops[1] - std::log2f(0.18f)) < 1e-4f,
                  "hdr_hwy::computeStopsRow matches log2(max(y, 1/65536))");
    }

    // 3. packJpegHdrHalf, packJpegSdrRgba8, encodeSdrRowRgb8
    {
        constexpr size_t n = 35;
        std::vector<RGB> hdrPx(n), sdrPx(n);
        for (size_t i = 0; i < n; ++i) {
            hdrPx[i] = RGB(0.1f * float(i % 15), 0.2f * float((i * 3) % 11), 0.15f * float((i * 5) % 13));
            sdrPx[i] = RGB(float(i) / float(n), float((i * 7) % n) / float(n), 0.5f);
        }
        std::vector<uint16_t> out16(n * 4);
        float headroom = 1.0f;
        checkPass(sony2fuji::hdr_hwy::packJpegHdrHalf(hdrPx.data(), n, true, out16.data(), headroom) &&
                  headroom > 1.0f && out16[3] == sony2fuji::hdr::floatToHalf(1.0f),
                  "hdr_hwy::packJpegHdrHalf Display P3 succeeds and tracks headroom");
        hdrPx[n - 1].r = 70000.0f;
        float ovHeadroom = 1.0f;
        checkPass(!sony2fuji::hdr_hwy::packJpegHdrHalf(hdrPx.data(), n, false, out16.data(), ovHeadroom),
                  "hdr_hwy::packJpegHdrHalf rejects |c| > 65504");

        std::vector<uint8_t> rgba8(n * 4), rgb8(n * 3);
        checkPass(sony2fuji::hdr_hwy::packJpegSdrRgba8(sdrPx.data(), n, false, rgba8.data()),
                  "hdr_hwy::packJpegSdrRgba8 sRGB succeeds");
        sony2fuji::hdr_hwy::encodeSdrRowRgb8(sdrPx.data(), rgb8.data(), static_cast<int>(n));
        int maxByteDiff = 0;
        for (size_t i = 0; i < n; ++i) {
            maxByteDiff = std::max(maxByteDiff, std::abs(int(rgba8[i * 4 + 0]) - int(sony2fuji::hdr::exactSrgbToUInt8(sdrPx[i].r))));
            maxByteDiff = std::max(maxByteDiff, std::abs(int(rgb8[i * 3 + 0]) - int(sony2fuji::hdr::exactSrgbToUInt8(sdrPx[i].r))));
            checkPass(rgba8[i * 4 + 3] == 255, "hdr_hwy::packJpegSdrRgba8 sets alpha=255");
        }
        checkPass(maxByteDiff <= 1, "hdr_hwy sRGB uint8 packing within 1 LSB of exactSrgbToUInt8");

        sdrPx[n - 1].g = inf;
        checkPass(!sony2fuji::hdr_hwy::packJpegSdrRgba8(sdrPx.data(), n, true, rgba8.data()),
                  "hdr_hwy::packJpegSdrRgba8 rejects +Inf");
    }
}
} // namespace sony2fuji::test

int main() {
    rawlab::test::resetFailures();
    sony2fuji::test::runHighwaySmokeTest();
    sony2fuji::test::testWave2BSdrHighwayKernels();
    sony2fuji::test::testWave2BHdrHighwayKernels();
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
#endif
