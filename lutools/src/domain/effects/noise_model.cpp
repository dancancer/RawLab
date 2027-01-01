#include "domain/effects/noise_model.h"

#include "base/cpu_executor.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <mutex>
#include <utility>

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include "sony2fuji/color_converter.h"
#include <opencv2/imgproc.hpp>
#endif

namespace sony2fuji::noise_model {

bool evaluateFlatTile(const float* patch, const float* smooth, int x, int y,
                      WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample,
                      const std::function<bool(const float* residual)>& periodic) {
    NoiseTileRejectCounters counters;
    const bool ok = evaluateFlatTile(patch, smooth, x, y, counters, outSample, periodic);
    diagnostics.rejectedStructure += counters.rejectedStructure;
    diagnostics.rejectedLowNoise += counters.rejectedLowNoise;
    diagnostics.rejectedPeriodic += counters.rejectedPeriodic;
    return ok;
}

void finalizeFlatSamples(std::vector<FlatSample>& samples, WaveletNoiseEstimateDiagnostics& diagnostics,
                         ProcessingVersion version) {
    NoiseTileRejectCounters counters;
    finalizeFlatSamples(samples, counters, version, diagnostics.sampleMeanMin, diagnostics.sampleMeanMax);
    diagnostics.rejectedStructure += counters.rejectedStructure;
}

void describeFit(const std::vector<FlatSample>& samples, const ChannelNoiseFit& model,
                 WaveletNoiseEstimateDiagnostics& diagnostics) {
    diagnostics.fitAvailable = true;
    for (int c=0;c<3;++c) {
        double squared=0;
        std::vector<float> variances;
        std::vector<double> squaredErrors;
        for (const auto& sample:samples) {
            variances.push_back(sample.variance[c]);
            const double residual=double(model.a[c])*std::max(0.f,sample.mean[c])+model.b[c]-sample.variance[c];
            squared+=residual*residual;
            squaredErrors.push_back(residual*residual);
        }
        diagnostics.sampleVarianceMedian[c]=quantile(variances);
        const double scale=std::max(diagnostics.sampleVarianceMedian[c],1e-12);
        diagnostics.fitRmse[c]=std::sqrt(squared/samples.size());
        diagnostics.relativeFitRmse[c]=diagnostics.fitRmse[c]/scale;
        std::sort(squaredErrors.begin(),squaredErrors.end());
        const size_t count=squaredErrors.size();
        diagnostics.relativeFitMedianAbsResidual[c]=
            .5*(std::sqrt(squaredErrors[(count-1)/2])+std::sqrt(squaredErrors[count/2]))/scale;
        double dominant=0;
        for (size_t i=count-(count+9)/10;i<count;++i) dominant+=squaredErrors[i];
        diagnostics.fitTopDecileErrorFraction[c]=squared>0 ? dominant/squared : 0;
        diagnostics.constantVarianceFallback[c]=std::max(0.f,diagnostics.sampleMeanMax[c])-
            std::max(0.f,diagnostics.sampleMeanMin[c])<.01f;
    }
}

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)

bool periodicResidual(const cv::Mat& residual) {
    const int height=residual.rows, width=residual.cols;
    std::vector<float> power(height*(width/2+1),0);
    for (int c=0;c<3;++c) {
        cv::Mat plane(height,width,CV_64F), spectrum;
        for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            const double window=(.5-.5*std::cos(2*CV_PI*y/(height-1)))*(.5-.5*std::cos(2*CV_PI*x/(width-1)));
            plane.at<double>(y,x)=residual.at<cv::Vec3f>(y,x)[c]*window;
        }
        cv::dft(plane,spectrum,cv::DFT_COMPLEX_OUTPUT);
        for (int y=0;y<height;++y) for (int x=0;x<=width/2;++x) {
            const auto value=spectrum.at<cv::Vec2d>(y,x);
            power[y*(width/2+1)+x]+=static_cast<float>(value.dot(value));
        }
    }
    double sum=0,peak=0;
    for (float value:power) sum+=value;
    const size_t count=std::max<size_t>(1,power.size()/100);
    std::nth_element(power.begin(),power.end()-count,power.end());
    for (auto it=power.end()-count;it!=power.end();++it) peak+=*it;
    return peak/std::max(sum,1e-20)>.35;
}

bool evaluateFlatPatch64(const cv::Mat& patch, int x, int y,
                         WaveletNoiseEstimateDiagnostics& diagnostics, FlatSample& outSample) {
    const cv::Mat source = patch.isContinuous() ? patch : patch.clone();
    cv::Mat smooth;
    cv::GaussianBlur(source,smooth,{},3);
    return evaluateFlatTile(source.ptr<float>(), smooth.ptr<float>(), x, y, diagnostics, outSample,
        [](const float* residual) {
            return periodicResidual(cv::Mat(64, 64, CV_32FC3, const_cast<float*>(residual)));
        });
}

std::vector<FlatSample> flatSamples(const cv::Mat& rgb, WaveletNoiseEstimateDiagnostics& diagnostics,
                                    ProcessingVersion version, ColorSpace sourceSpace) {
    ColorConverter::Matrix3x3 toSRGB{};
    if (sourceSpace != ColorSpace::sRGB) {
        toSRGB = ColorConverter::getConversionMatrix(sourceSpace, ColorSpace::sRGB);
    }
    const auto ys = tilePositions(rgb.rows);
    const auto xs = tilePositions(rgb.cols);
    struct TileCoord { int x, y; };
    std::vector<TileCoord> coords;
    coords.reserve(ys.size() * xs.size());
    for (int y : ys) for (int x : xs) coords.push_back({x, y});

    struct TileResult {
        bool small = false;
        bool accepted = false;
        NoiseTileRejectCounters counters{};
        FlatSample sample{};
    };
    std::vector<TileResult> results(coords.size());
    const auto cancellation = sony2fuji::processingCancellation;
    std::atomic<bool> failed{false};
    std::atomic<bool> cancelled{false};
    std::exception_ptr workerError;
    std::mutex errorMutex;

    auto evalRange = [&](size_t first, size_t last) {
        struct Guard {
            ProcessingCancellation prev;
            explicit Guard(const ProcessingCancellation& c) : prev(processingCancellation) { processingCancellation = c; }
            ~Guard() { processingCancellation = prev; }
        } guard(cancellation);
        try {
            for (size_t i = first; i < last; ++i) {
                if (failed.load(std::memory_order_acquire)) return;
                if (cancellation.cancelled()) {
                    cancelled.store(true, std::memory_order_release);
                    failed.store(true, std::memory_order_release);
                    return;
                }
                const int x = coords[i].x, y = coords[i].y;
                const int pw = std::min(64, rgb.cols - x), ph = std::min(64, rgb.rows - y);
                if (ph < 64 || pw < 64) { results[i].small = true; continue; }
                cv::Mat patch = rgb(cv::Rect(x, y, pw, ph)).clone();
                if (sourceSpace != ColorSpace::sRGB) {
                    for (int py = 0; py < 64; ++py) {
                        auto* row = patch.ptr<cv::Vec3f>(py);
                        for (int px = 0; px < 64; ++px) {
                            const auto c = ColorConverter::applyMatrix(RGB(row[px][0], row[px][1], row[px][2]), toSRGB);
                            row[px] = cv::Vec3f(c.r, c.g, c.b);
                        }
                    }
                }
                cv::Mat smooth;
                cv::GaussianBlur(patch, smooth, {}, 3);
                results[i].accepted = evaluateFlatTile(
                    patch.ptr<float>(), smooth.ptr<float>(), x, y, results[i].counters, results[i].sample,
                    [](const float* residual) {
                        return periodicResidual(cv::Mat(64, 64, CV_32FC3, const_cast<float*>(residual)));
                    });
            }
        } catch (const ProcessingCancelled&) {
            cancelled.store(true, std::memory_order_release);
            failed.store(true, std::memory_order_release);
        } catch (...) {
            std::lock_guard<std::mutex> lock(errorMutex);
            if (!workerError) workerError = std::current_exception();
            failed.store(true, std::memory_order_release);
        }
    };

    if (coords.size() > 1 && CpuExecutor::effectiveThreads(16) > 1 && !CpuExecutor::inWorker()) {
        CpuExecutor::parallelForRangesWithCap(coords.size(), 1, 16,
            [&](size_t first, size_t last) { evalRange(first, last); });
    } else {
        evalRange(0, coords.size());
    }
    if (workerError) std::rethrow_exception(workerError);
    if (cancelled.load(std::memory_order_acquire)) checkProcessingCancellation();

    std::vector<FlatSample> samples;
    samples.reserve(coords.size());
    for (const auto& r : results) {
        ++diagnostics.candidateTiles;
        if (r.small) { ++diagnostics.rejectedSmall; continue; }
        diagnostics.rejectedStructure += r.counters.rejectedStructure;
        diagnostics.rejectedLowNoise += r.counters.rejectedLowNoise;
        diagnostics.rejectedPeriodic += r.counters.rejectedPeriodic;
        if (r.accepted) samples.push_back(r.sample);
    }
    finalizeFlatSamples(samples, diagnostics, version);
    return samples;
}

#endif

}
