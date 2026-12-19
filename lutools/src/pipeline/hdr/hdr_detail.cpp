#include "domain/hdr/hdr_detail.h"
#include "backends/cpu_hwy/hdr_hwy.h"
#include "base/parallel_pixels.h"
#include "base/simd_float.h"
#include "backends/gpu/common/hdr_gpu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace sony2fuji {
namespace {

double luminance(const RGB& p) { return .2126 * p.r + .7152 * p.g + .0722 * p.b; }

double darkVeil(int width, int height, const GeometryPixelReader& read) {
    const int step = std::max(1, (std::max(width, height) + 127) / 128);
    std::vector<double> samples;
    for (int y = 0; y < height; y += step) {
        checkProcessingCancellation();
        for (int x = 0; x < width; x += step) {
            const double value = luminance(read(x, y));
            if (!std::isfinite(value)) throw std::overflow_error("HDR detail analysis requires finite luminance");
            samples.push_back(std::clamp(value, 0., .3));
        }
    }
    const auto percentile = samples.begin() + (samples.size() - 1) / 10;
    std::nth_element(samples.begin(), percentile, samples.end());
    return *percentile;
}

} // namespace

bool HDRDetailOptions::valid() const {
    return sharpening >= 0 && sharpening <= 2 && clarity >= -1 && clarity <= 1 &&
        dehaze >= -1 && dehaze <= 1 && denoise >= 0 && denoise <= 1;
}

int HDRDetailOptions::halo(int width, int height) const {
    if (clarity != 0) return std::max((std::max(width, height) + 100) / 200, 2);
    return sharpening != 0 || denoise != 0 ? 1 : 0;
}

HDRDetailPlan planHDRDetail(int width, int height, const HDRDetailOptions& settings,
    double peak, const GeometryPixelReader& read) {
    return {settings, width, height, settings.halo(width, height),
        settings.dehaze == 0 ? 0 : darkVeil(width, height, read), peak};
}

namespace {

void renderHDRDetailRange(const HDRDetailPlan& plan, const RGB* input, int inputTop, int inputRows,
    RGB* output, int outputTop, int outputRows) {
    const int width = plan.width;
    const int height = plan.height;
    if (width <= 0 || height <= 0 || outputRows <= 0 || inputRows <= 0) return;

    const auto& settings = plan.settings;
    const int halo = std::max(0, plan.halo);
    const int ringPeriod = 2 * halo + 1;
    const bool doDenoise = settings.denoise > 0 && halo > 0;
    const bool doSharpen = settings.sharpening > 0 && halo > 0;
    const bool doClarity = settings.clarity != 0 && halo > 0;
    const bool needStops = halo > 0 && (doDenoise || doSharpen || doClarity);
    const double denoiseMix = .65 * settings.denoise;
    const double dehazeVeil = settings.dehaze < 0 ? std::max(plan.veil, .03) : plan.veil;
    constexpr int weights[3] = {1, 2, 1};

    std::atomic<bool> overflow{false};
    parallelRowRanges(outputRows, width, [&](int rBegin, int rEnd) {
        std::vector<float> stopsRing;
        if (needStops) {
            stopsRing.resize(size_t(ringPeriod) * width);
        }
        auto inputRowPtr = [&](int canvasY) -> const RGB* {
            const int clampedY = std::clamp(canvasY, 0, height - 1);
            return input + size_t(clampedY - inputTop) * width;
        };
        auto stopsRowPtr = [&](int canvasY) -> float* {
            return stopsRing.data() + size_t(simd::ringSlot(canvasY, ringPeriod)) * width;
        };
        auto fillStopsRow = [&](int canvasY) {
            hdr_hwy::computeStopsRow(inputRowPtr(canvasY), stopsRowPtr(canvasY), width);
        };

        const int yStart = outputTop + rBegin;
        const int yEnd = outputTop + rEnd;
        if (needStops && yStart < yEnd) {
            for (int ry = yStart - halo; ry <= yStart + halo; ++ry) {
                fillStopsRow(ry);
            }
        }

        for (int r = rBegin; r < rEnd; ++r) {
            const int y = outputTop + r;
            const RGB* inRow = inputRowPtr(y);
            RGB* outRow = output + size_t(r) * width;

            const RGB* inRows1[3] = {};
            const float* stopsRows1[3] = {};
            const float* stopsRowsHalo[3] = {};
            const float* centerStops = nullptr;
            if (needStops) {
                centerStops = stopsRowPtr(y);
                if (doDenoise || doSharpen) {
                    stopsRows1[0] = stopsRowPtr(y - 1);
                    stopsRows1[1] = centerStops;
                    stopsRows1[2] = stopsRowPtr(y + 1);
                }
                if (doDenoise) {
                    inRows1[0] = inputRowPtr(y - 1);
                    inRows1[1] = inRow;
                    inRows1[2] = inputRowPtr(y + 1);
                }
                if (doClarity) {
                    stopsRowsHalo[0] = stopsRowPtr(y - halo);
                    stopsRowsHalo[1] = centerStops;
                    stopsRowsHalo[2] = stopsRowPtr(y + halo);
                }
            }

            auto localDetailRow = [&](int x, int radius, const float* const rows[3], float center) {
                float sum = 0.0f;
                if (x >= radius && x + radius < width) {
                    for (int dy = 0; dy < 3; ++dy) {
                        const float* sr = rows[dy];
                        sum += (sr[x - radius] + sr[x] * 2.0f + sr[x + radius]) * weights[dy];
                    }
                } else {
                    const int xm = std::clamp(x - radius, 0, width - 1);
                    const int xp = std::clamp(x + radius, 0, width - 1);
                    for (int dy = 0; dy < 3; ++dy) {
                        const float* sr = rows[dy];
                        sum += (sr[xm] + sr[x] * 2.0f + sr[xp]) * weights[dy];
                    }
                }
                return center - sum / 16.0f;
            };

            for (int x = 0; x < width; ++x) {
                RGB pixel = inRow[x];
                if (luminance(pixel) > 0) {
                    if (doDenoise) {
                        const float center = centerStops[x];
                        double red = 0, green = 0, blue = 0, total = 0;
                        const int xm = std::clamp(x - 1, 0, width - 1);
                        const int xp = std::clamp(x + 1, 0, width - 1);
                        const int xs[3] = {xm, x, xp};
                        for (int dy = 0; dy < 3; ++dy) {
                            const float* sr = stopsRows1[dy];
                            const RGB* ir = inRows1[dy];
                            const int wy = weights[dy];
                            for (int dx = 0; dx < 3; ++dx) {
                                const int sx = xs[dx];
                                const double difference = sr[sx] - center;
                                const double weight = (weights[dx] * wy) / (1.0 + 24.0 * difference * difference);
                                const auto& p = ir[sx];
                                red += p.r * weight;
                                green += p.g * weight;
                                blue += p.b * weight;
                                total += weight;
                            }
                        }
                        pixel = {
                            float(pixel.r + (red / total - pixel.r) * denoiseMix),
                            float(pixel.g + (green / total - pixel.g) * denoiseMix),
                            float(pixel.b + (blue / total - pixel.b) * denoiseMix)
                        };
                    }
                    float shift = 0.0f;
                    if (doSharpen) {
                        const float detail = localDetailRow(x, 1, stopsRows1, centerStops[x]);
                        const float weight = std::clamp((std::abs(detail) - .012f) / .06f, 0.f, 1.f);
                        shift += std::clamp(detail * weight * settings.sharpening * .5f, -.45f, .45f);
                    }
                    if (doClarity) {
                        const float detail = localDetailRow(x, halo, stopsRowsHalo, centerStops[x]);
                        shift += std::clamp(detail * settings.clarity * .7f, -.8f, .8f);
                    }
                    const double luma = luminance(pixel);
                    if (luma > 0 && (shift != 0 || settings.dehaze != 0 || plan.peak > 0)) {
                        double target = luma * std::exp2(double(shift));
                        if (settings.dehaze != 0) {
                            const double position = target / .7;
                            const double change = .45 * settings.dehaze * dehazeVeil / (1 + position * position);
                            target = std::max(target / 4, target - change);
                        }
                        if (plan.peak > 0) target = std::min(target, plan.peak);
                        const double gain = target / luma;
                        pixel = {float(pixel.r * gain), float(pixel.g * gain), float(pixel.b * gain)};
                    }
                }
                if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                    overflow.store(true, std::memory_order_relaxed);
                }
                outRow[x] = pixel;
            }

            if (needStops && r + 1 < rEnd) {
                fillStopsRow(y + 1 + halo);
            }
        }
    });
    if (overflow.load(std::memory_order_relaxed)) {
        throw std::overflow_error("HDR detail exceeded finite float range");
    }
}

void renderHDROutputSharpeningRange(OutputSharpening level, int width, int height, double peak,
    const RGB* input, int inputTop, int inputRows,
    RGB* output, int outputTop, int outputRows) {
    if (width <= 0 || height <= 0 || outputRows <= 0 || inputRows <= 0) return;
    if (level == OutputSharpening::Off || width <= 1 || height <= 1) {
        for (int r = 0; r < outputRows; ++r) {
            const int y = outputTop + r;
            std::copy_n(input + size_t(y - inputTop) * width, width, output + size_t(r) * width);
        }
        return;
    }
    float strength = 0.0f;
    switch (level) {
        case OutputSharpening::Low: strength = 0.20f; break;
        case OutputSharpening::Standard: strength = 0.40f; break;
        case OutputSharpening::High: strength = 0.70f; break;
        case OutputSharpening::Off: return;
    }
    constexpr int halo = 1;
    constexpr int ringPeriod = 3;
    constexpr int weights[3] = {1, 2, 1};
    std::atomic<bool> overflow{false};

    parallelRowRanges(outputRows, width, [&](int rBegin, int rEnd) {
        std::vector<float> stopsRing(size_t(ringPeriod) * width);
        auto inputRowPtr = [&](int canvasY) -> const RGB* {
            const int clampedY = std::clamp(canvasY, 0, height - 1);
            return input + size_t(clampedY - inputTop) * width;
        };
        auto stopsRowPtr = [&](int canvasY) -> float* {
            return stopsRing.data() + size_t(simd::ringSlot(canvasY, ringPeriod)) * width;
        };
        auto fillStopsRow = [&](int canvasY) {
            hdr_hwy::computeStopsRow(inputRowPtr(canvasY), stopsRowPtr(canvasY), width);
        };

        const int yStart = outputTop + rBegin;
        if (rBegin < rEnd) {
            for (int ry = yStart - halo; ry <= yStart + halo; ++ry) {
                fillStopsRow(ry);
            }
        }

        for (int r = rBegin; r < rEnd; ++r) {
            const int y = outputTop + r;
            const RGB* inRow = inputRowPtr(y);
            RGB* outRow = output + size_t(r) * width;
            const float* sr0 = stopsRowPtr(y - 1);
            const float* sr1 = stopsRowPtr(y);
            const float* sr2 = stopsRowPtr(y + 1);

            for (int x = 0; x < width; ++x) {
                RGB pixel = inRow[x];
                const double luma = luminance(pixel);
                if (luma > 0) {
                    float sum = 0.0f;
                    if (x >= 1 && x + 1 < width) {
                        sum = (sr0[x - 1] + sr0[x] * 2.0f + sr0[x + 1]) * weights[0] +
                              (sr1[x - 1] + sr1[x] * 2.0f + sr1[x + 1]) * weights[1] +
                              (sr2[x - 1] + sr2[x] * 2.0f + sr2[x + 1]) * weights[2];
                    } else {
                        const int xm = std::clamp(x - 1, 0, width - 1);
                        const int xp = std::clamp(x + 1, 0, width - 1);
                        sum = (sr0[xm] + sr0[x] * 2.0f + sr0[xp]) * weights[0] +
                              (sr1[xm] + sr1[x] * 2.0f + sr1[xp]) * weights[1] +
                              (sr2[xm] + sr2[x] * 2.0f + sr2[xp]) * weights[2];
                    }
                    const float detail = sr1[x] - sum / 16.0f;
                    const float weight = std::clamp((std::abs(detail) - .012f) / .06f, 0.f, 1.f);
                    const float shift = std::clamp(detail * weight * strength, -.45f, .45f);
                    if (shift != 0) {
                        double target = luma * std::exp2(double(shift));
                        if (peak > 0) target = std::min(target, peak);
                        const double gain = target / luma;
                        pixel = {float(pixel.r * gain), float(pixel.g * gain), float(pixel.b * gain)};
                    }
                }
                if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                    overflow.store(true, std::memory_order_relaxed);
                }
                outRow[x] = pixel;
            }

            if (r + 1 < rEnd) {
                fillStopsRow(y + 1 + halo);
            }
        }
    });
    if (overflow.load(std::memory_order_relaxed)) {
        throw std::overflow_error("HDR output sharpening exceeded finite float range");
    }
}

} // namespace

void renderHDRDetail(const HDRDetailPlan& plan, const RGB* input, RGB* output) {
    renderHDRDetail(plan, input, output, hdr::currentHdrGpuMode());
}

void renderHDRDetail(const HDRDetailPlan& plan, const RGB* input, RGB* output, GpuMode gpuMode) {
    if (gpuMode != GpuMode::Off) {
        hdr::HdrGpuOutcome outcome;
        if (hdr::hdrGpuRenderDetail(plan, input, output, gpuMode, &outcome)) {
            return;
        }
        if (gpuMode == GpuMode::Force) {
            throw std::runtime_error(outcome.message.empty() ? "Forced HDR detail GPU render unavailable" : outcome.message);
        }
    }
    renderHDRDetailRange(plan, input, 0, plan.height, output, 0, plan.height);
}

void renderHDROutputSharpening(OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output) {
    renderHDROutputSharpening(level, width, height, peak, input, output, hdr::currentHdrGpuMode());
}

void renderHDROutputSharpening(OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, GpuMode gpuMode) {
    if (gpuMode != GpuMode::Off && level != OutputSharpening::Off && width > 1 && height > 1) {
        hdr::HdrGpuOutcome outcome;
        if (hdr::hdrGpuRenderOutputSharpening(level, width, height, peak, input, output, gpuMode, &outcome)) {
            return;
        }
        if (gpuMode == GpuMode::Force) {
            throw std::runtime_error(outcome.message.empty() ? "Forced HDR output sharpening GPU unavailable" : outcome.message);
        }
    }
    renderHDROutputSharpeningRange(level, width, height, peak, input, 0, height, output, 0, height);
}

void renderHDRDetailBand(const HDRDetailPlan& plan, const RGB* input, int inputTop, int inputRows,
    RGB* output, int outputTop, int outputRows) {
    renderHDRDetailRange(plan, input, inputTop, inputRows, output, outputTop, outputRows);
}

void renderHDROutputSharpeningBand(OutputSharpening level, int width, int height, double peak,
    const RGB* input, int inputTop, int inputRows,
    RGB* output, int outputTop, int outputRows) {
    renderHDROutputSharpeningRange(level, width, height, peak, input, inputTop, inputRows,
        output, outputTop, outputRows);
}

} // namespace sony2fuji
