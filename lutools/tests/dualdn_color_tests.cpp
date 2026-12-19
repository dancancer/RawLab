#include "backends/ai/dualdn_bridge.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace sony2fuji;
using namespace sony2fuji::ai;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

int main() {
    try {
        const Matrix identity{{{1,0,0}, {0,1,0}, {0,0,1}}};
        const std::array<float, 4> wb{2, 1, 1.5, 1};
        Tensor raw{32, 32, 1, std::vector<float>(1024, .1f)};
        Tensor skip{32, 32, 3, std::vector<float>(3072, .3f)};
        auto noisy = raw;
        auto zero = rgbCameraCorrection(raw, noisy, skip, skip, wb, identity);
        require(std::all_of(zero.values.begin(), zero.values.end(), [](float x) { return x == 0; }), "zero residual is not identity");
        auto changed = skip;
        for (auto& value : changed.values) value += .03f;
        auto correction = rgbCameraCorrection(raw, noisy, skip, changed, wb, identity);
        require(std::any_of(correction.values.begin(), correction.values.end(), [](float x) { return x != 0; }), "RGB residual discarded");
        // 一个传感器红色样点经 WB 超白；保护邻域严格为零，不影响远处。
        raw.values[16 * 32 + 16] = .6f;
        auto protectedResult = rgbCameraCorrection(raw, noisy, skip, changed, wb, identity);
        for (int c = 0; c < 3; ++c) for (int y = 8; y <= 24; ++y) for (int x = 8; x <= 24; ++x)
            require(protectedResult.values[size_t(c) * 1024 + y * 32 + x] == 0, "clipped highlight received RGB correction");
        require(protectedResult.values[0] == correction.values[0], "highlight protection changed distant pixels");
        noisy.values[16 * 32 + 16] = .6f;
        raw.values[16 * 32 + 16] = .1f;
        auto originalProtected = rgbCameraCorrection(raw, noisy, skip, changed, wb, identity);
        require(originalProtected.values == protectedResult.values,
                "RAW network lowering a saturated input removed highlight protection");
        require(std::abs(inverseRec709(-.45f) + .1f) < 1e-7f && inverseRec709(2.f) > 1,
                "inverse transfer clipped scene-linear values");
        RAWBayerSource source;
        source.cameraCalibration = {{{.7f,.2f,.1f}, {.15f,.75f,.1f}, {.04f,.2f,.76f}}};
        const auto matrix = officialCameraToXYZ(source);
        source.whiteBalance = wb;
        require(supportsDualDnBridge(source), "valid DualDn bridge rejected");
        source.whiteBalance[3] = 1.2f;
        require(!supportsDualDnBridge(source), "unequal green WB did not select generic RGB");
        source.whiteBalance = wb;
        source.cameraCalibration = {{{1,1,1},{1,1,1},{1,1,1}}};
        require(!supportsDualDnBridge(source), "singular matrix did not select generic RGB");
        source.cameraCalibration = {{{.7f,.2f,.1f}, {.15f,.75f,.1f}, {.04f,.2f,.76f}}};
        const auto roundtrip = ColorConverter::multiplyMatrices(source.cameraCalibration, matrix);
        for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)
            require(std::abs(roundtrip[i][j] - identity[i][j]) < 1e-5, "camera matrix inverse parity");
        bool rejected = false;
        try { rgbCameraCorrection(raw, noisy, skip, changed, {2,1,1.5f,1.2f}, identity); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "unequal green WB accepted by three-channel bridge");

        // Regression test: vHGW O(1) dilation matches exact brute-force 2D radius=8 max-filter
        // across boundary-sensitive dimensions {1, 2, 7, 17, 32, 65, 130} (remainder/single-block/multi-block).
        for (int h : {1, 2, 7, 17, 32, 65}) {
            for (int w : {1, 2, 7, 17, 32, 65, 130}) {
                const size_t plane = size_t(h) * w;
                Tensor denoised{w, h, 1, std::vector<float>(plane, 0.1f)};
                Tensor origNoisy{w, h, 1, std::vector<float>(plane, 0.1f)};
                Tensor baseSkip{w, h, 3, std::vector<float>(plane * 3, 0.3f)};
                Tensor res{w, h, 3, std::vector<float>(plane * 3, 0.35f)};
                // Place sparse spots >= 0.9f on clean and noisy mosaics covering corners & mid-span blocks.
                denoised.values[0] = 0.6f; // (0,0) R*2.0 = 1.2 >= 1.0 (full clip protection)
                if (w > 10 && h > 10) origNoisy.values[size_t(h / 2) * w + (w / 2)] = 0.92f; // in transition band [0.85..1.0+]
                if (w > 20 && h > 20) denoised.values[size_t(h - 3) * w + (w - 4)] = 1.1f; // full clip regardless of Bayer phase
                const auto actual = rgbCameraCorrection(denoised, origNoisy, baseSkip, res, wb, identity);
                const float darkVal = res.values[0] - baseSkip.values[0];
                const float darkLinear = inverseRec709(res.values[0]) - inverseRec709(baseSkip.values[0]);
                (void)darkVal;
                (void)darkLinear;
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < w; ++x) {
                        float maxPeak = 0.0f;
                        const int y0 = std::max(0, y - 8), y1 = std::min(h - 1, y + 8);
                        const int x0 = std::max(0, x - 8), x1 = std::min(w - 1, x + 8);
                        for (int py = y0; py <= y1; ++py) {
                            const float wg = wb[((py & 1) == 0) ? 1 : 3];
                            const float w1 = (py & 1) == 0 ? wb[0] : wg;
                            const float w2 = (py & 1) == 0 ? wg : wb[2];
                            for (int px = x0; px <= x1; ++px) {
                                const float gain = ((px & 1) == 0) ? w1 : w2;
                                const size_t idx = size_t(py) * w + px;
                                maxPeak = std::max(maxPeak, std::max(denoised.values[idx], origNoisy.values[idx]) * gain);
                            }
                        }
                        const float t = std::clamp((1.0f - maxPeak) / 0.15f, 0.0f, 1.0f);
                        const float expectedRatio = t * t * (3.0f - 2.0f * t);
                        for (int c = 0; c < 3; ++c) {
                            const float v = actual.values[size_t(c) * plane + size_t(y) * w + x];
                            if (expectedRatio == 0.0f) {
                                require(v == 0.0f, "vHGW dilation missed a highlight-protected pixel");
                            } else {
                                require(std::abs(v - expectedRatio * darkLinear) < 1e-6f,
                                        "vHGW dilation weight mismatched brute-force 2D max filter");
                            }
                        }
                    }
                }
            }
        }

        // Regression test: rgbCameraCorrectionScatter matches cropped rgbCameraCorrection and preserves halo border.
        {
            const int side = 24, halo = 4, core = side - 2 * halo;
            const size_t tilePlane = size_t(side) * side;
            Tensor dm{side, side, 1, std::vector<float>(tilePlane, 0.12f)};
            Tensor nm{side, side, 1, std::vector<float>(tilePlane, 0.12f)};
            Tensor sk{side, side, 3, std::vector<float>(tilePlane * 3, 0.25f)};
            Tensor rs{side, side, 3, std::vector<float>(tilePlane * 3, 0.31f)};
            for (size_t i = 0; i < tilePlane; ++i) {
                dm.values[i] += 0.0005f * float(i % 19);
                rs.values[i] += 0.01f * float(i % 7);
            }
            dm.values[10 * side + 11] = 0.65f; // highlight inside core that dilates within/near core
            const Matrix cal{{{0.85f, 0.1f, 0.05f}, {0.05f, 0.9f, 0.05f}, {0.02f, 0.08f, 0.9f}}};
            const auto expected = rgbCameraCorrection(dm, nm, sk, rs, wb, cal);

            const int outW = 40, outH = 40, top = 6, left = 8, offX = 1, offY = 1;
            const size_t outPlane = size_t(outW) * outH;
            std::vector<float> outPlanes(outPlane * 3, -999.0f);
            BridgeScratch scratch;
            rgbCameraCorrectionScatter(
                dm.values.data(), nm.values.data(), sk.values.data(), rs.values.data(),
                side, halo, wb, cal, outPlanes.data(), outW, outH, top, left, offX, offY, scratch);
            for (int c = 0; c < 3; ++c) {
                for (int y = 0; y < outH; ++y) {
                    for (int x = 0; x < outW; ++x) {
                        const float got = outPlanes[size_t(c) * outPlane + size_t(y) * outW + x];
                        const bool inside = (y >= top - offY && y < top - offY + core &&
                                             x >= left - offX && x < left - offX + core);
                        if (inside) {
                            const int ty = halo + (y - (top - offY));
                            const int tx = halo + (x - (left - offX));
                            const float want = expected.values[size_t(c) * tilePlane + size_t(ty) * side + tx];
                            require(got == want, "rgbCameraCorrectionScatter diverged from rgbCameraCorrection");
                        } else {
                            require(got == -999.0f, "rgbCameraCorrectionScatter wrote outside canonical core");
                        }
                    }
                }
            }
        }
        std::cout << "PASS DualDn inverse transfer, matrix, zero residual, vHGW dilation, scatter and highlight protection\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
