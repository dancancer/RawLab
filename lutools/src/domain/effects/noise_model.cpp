#include "domain/effects/noise_model.h"

#include "base/processing_cancellation.h"
#include <algorithm>
#include <cmath>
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

// 仅描述已有样本和拟合，不参与阈值、样本选择或模型求解；残差不是置信概率。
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
    std::vector<FlatSample> samples;
    ColorConverter::Matrix3x3 toSRGB{};
    if (sourceSpace != ColorSpace::sRGB) {
        toSRGB = ColorConverter::getConversionMatrix(sourceSpace, ColorSpace::sRGB);
    }
    for (int y:tilePositions(rgb.rows)) for (int x:tilePositions(rgb.cols)) {
        checkProcessingCancellation();
        ++diagnostics.candidateTiles;
        cv::Mat patch=rgb(cv::Rect(x,y,std::min(64,rgb.cols-x),std::min(64,rgb.rows-y))).clone();
        // Calibration uses full 64-pixel tiles, keeping SWT's size contract explicit.
        if (patch.rows<64 || patch.cols<64) { ++diagnostics.rejectedSmall; continue; }
        if (sourceSpace != ColorSpace::sRGB) {
            for (int py = 0; py < patch.rows; ++py) {
                auto* row = patch.ptr<cv::Vec3f>(py);
                for (int px = 0; px < patch.cols; ++px) {
                    const auto converted = ColorConverter::applyMatrix(
                        RGB(row[px][0], row[px][1], row[px][2]), toSRGB);
                    row[px] = cv::Vec3f(converted.r, converted.g, converted.b);
                }
            }
        }
        FlatSample sample{};
        if (evaluateFlatPatch64(patch, x, y, diagnostics, sample)) {
            samples.push_back(sample);
        }
    }
    finalizeFlatSamples(samples, diagnostics, version);
    return samples;
}

#endif

} // namespace sony2fuji::noise_model
