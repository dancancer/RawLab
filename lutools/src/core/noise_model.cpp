#include "noise_model.h"

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include "sony2fuji/color_converter.h"
#include "processing_cancellation.h"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <utility>
#endif

namespace sony2fuji::noise_model {

bool available() {
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    return true;
#else
    return false;
#endif
}

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)

float quantile(std::vector<float> values, double fraction) {
    if (values.empty()) return 0;
    const double position = (values.size()-1)*fraction;
    const size_t index = static_cast<size_t>(position);
    std::nth_element(values.begin(),values.begin()+index,values.end());
    const float lower = values[index];
    if (index+1 == values.size()) return lower;
    return lower + static_cast<float>(position-index)*(*std::min_element(values.begin()+index+1,values.end())-lower);
}

float mad(std::vector<float> values) {
    const float median = quantile(values);
    for (auto& value : values) value = std::abs(value-median);
    return quantile(std::move(values))/.67448975f;
}

std::vector<int> tilePositions(int length) {
    const int count = std::min(12,std::max(1,length/64));
    std::vector<int> result;
    for (int i=0;i<count;++i)
        result.push_back(count==1 ? 0 : static_cast<int>(double(i)*std::max(0,length-64)/(count-1)));
    return result;
}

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
    cv::Mat smooth;
    cv::GaussianBlur(patch,smooth,{},3);
    const cv::Mat residual=patch-smooth;
    FlatSample sample{x,y,{}, {}};
    bool flat=true, noisy=false;
    for (int c=0;c<3;++c) {
        std::vector<float> values,means,gradient;
        values.reserve(4096);
        means.reserve(4096);
        gradient.reserve(3969);
        for (int py=0;py<64;++py) for (int px=0;px<64;++px) {
            values.push_back(residual.at<cv::Vec3f>(py,px)[c]);
            means.push_back(patch.at<cv::Vec3f>(py,px)[c]);
            if (py<63 && px<63) {
                const float current=smooth.at<cv::Vec3f>(py,px)[c];
                gradient.push_back(std::max(std::abs(current-smooth.at<cv::Vec3f>(py+1,px)[c]),
                    std::abs(current-smooth.at<cv::Vec3f>(py,px+1)[c])));
            }
        }
        const float sigma=mad(std::move(values));
        noisy |= sigma>=1e-7f;
        sample.gradient[c]=quantile(std::move(gradient),.9);
        if (sample.gradient[c]>std::max(.00002f,.35f*sigma)) flat=false;
        sample.mean[c]=quantile(std::move(means));
        sample.variance[c]=sigma*sigma;
    }
    if (!flat) { ++diagnostics.rejectedStructure; return false; }
    if (!noisy) { ++diagnostics.rejectedLowNoise; return false; }
    if (periodicResidual(residual)) { ++diagnostics.rejectedPeriodic; return false; }
    outSample = sample;
    return true;
}

void finalizeFlatSamples(std::vector<FlatSample>& samples, WaveletNoiseEstimateDiagnostics& diagnostics,
                         ProcessingVersion version) {
    if (version != ProcessingVersion::Legacy && samples.size()>=8) {
        const auto model=fitChannelNoise(samples);
        // 图案不能用自身抬高的 MAD 无限放宽结构门；固定首轮模型，只筛选一次。
        samples.erase(std::remove_if(samples.begin(),samples.end(),[&](const FlatSample& sample) {
            for (int c=0;c<3;++c) {
                // 约束下限不是测得的噪声底，不用它收紧该通道的门限。
                if (model.b[c]<=1e-12f) continue;
                const float expected=model.a[c]*std::max(0.f,sample.mean[c])+model.b[c];
                const float sigmaLimit=4*std::sqrt(expected);
                if (std::isfinite(expected) && expected>0 &&
                    sample.gradient[c]>std::max(.00002f,.35f*sigmaLimit)) {
                    ++diagnostics.rejectedStructure;
                    return true;
                }
            }
            return false;
        }),samples.end());
    }
    if (!samples.empty()) for (int c=0;c<3;++c) {
        diagnostics.sampleMeanMin[c]=diagnostics.sampleMeanMax[c]=samples.front().mean[c];
        for (const auto& sample:samples) {
            diagnostics.sampleMeanMin[c]=std::min(diagnostics.sampleMeanMin[c],sample.mean[c]);
            diagnostics.sampleMeanMax[c]=std::max(diagnostics.sampleMeanMax[c],sample.mean[c]);
        }
    }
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

namespace {

// 二变量凸回归用 soft-L1 的迭代加权最小二乘；边界解显式检查，避免负方差。
void fitLinearVariance(const std::vector<float>& means, const std::vector<float>& variances, float& outA, float& outB) {
    const double scale=std::max(double(quantile(variances)),1e-12);
    const auto range=std::minmax_element(means.begin(),means.end());
    if (*range.second-*range.first<.01f) { outA=0; outB=scale; return; }
    double a=scale/std::max(double(quantile(means)),.01), b=scale*.1;
    for (int iteration=0;iteration<100;++iteration) {
        double sw=0,sx=0,sy=0,sxx=0,sxy=0;
        for (size_t i=0;i<means.size();++i) {
            const double x=means[i], y=variances[i];
            const double r=(a*x+b-y)/(scale*.3), weight=1/std::sqrt(1+r*r);
            sw+=weight; sx+=weight*x; sy+=weight*y; sxx+=weight*x*x; sxy+=weight*x*y;
        }
        const double determinant=sw*sxx-sx*sx;
        double nextA=0, nextB=sy/sw;
        if (determinant>1e-20) {
            nextA=(sw*sxy-sx*sy)/determinant;
            nextB=(sy-nextA*sx)/sw;
        }
        if (nextA<0 || nextB<1e-12) {
            const double boundaryA=std::max(0.,(sxy-1e-12*sx)/std::max(sxx,1e-20));
            const double boundaryB=std::max(1e-12,sy/sw);
            const double zeroSlope=sw*boundaryB*boundaryB-2*sy*boundaryB;
            const double zeroFloor=sxx*boundaryA*boundaryA+sw*1e-24+2*sx*boundaryA*1e-12-2*sxy*boundaryA-2*sy*1e-12;
            if (zeroSlope<=zeroFloor) { nextA=0; nextB=boundaryB; }
            else { nextA=boundaryA; nextB=1e-12; }
        }
        const double change=std::abs(nextA-a)+std::abs(nextB-b);
        a=nextA; b=nextB;
        if (change<1e-9*std::max(scale,std::abs(a)+std::abs(b))) break;
    }
    outA=static_cast<float>(a); outB=static_cast<float>(b);
}

// BT.709 亮度残差：与 evaluateFlatPatch64 相同的 σ=3 高斯与 MAD。
void lumaStatistics(const cv::Mat& patch, float& outMedian, float& outSigma) {
    cv::Mat luma(patch.rows, patch.cols, CV_32F), smooth;
    for (int py = 0; py < patch.rows; ++py) {
        const auto* row = patch.ptr<cv::Vec3f>(py);
        auto* out = luma.ptr<float>(py);
        for (int px = 0; px < patch.cols; ++px)
            out[px] = .2126f * row[px][0] + .7152f * row[px][1] + .0722f * row[px][2];
    }
    cv::GaussianBlur(luma, smooth, {}, 3);
    std::vector<float> values, levels;
    values.reserve(size_t(patch.rows) * patch.cols);
    levels.reserve(size_t(patch.rows) * patch.cols);
    for (int py = 0; py < patch.rows; ++py) {
        const float* l = luma.ptr<float>(py);
        const float* s = smooth.ptr<float>(py);
        for (int px = 0; px < patch.cols; ++px) {
            values.push_back(l[px] - s[px]);
            levels.push_back(l[px]);
        }
    }
    outSigma = mad(std::move(values));
    outMedian = quantile(std::move(levels));
}

} // namespace

ChannelNoiseFit fitChannelNoise(const std::vector<FlatSample>& samples) {
    ChannelNoiseFit model{};
    for (int c=0;c<3;++c) {
        std::vector<float> means,variances;
        for (const auto& sample:samples) {
            means.push_back(std::max(0.f,sample.mean[c]));
            variances.push_back(sample.variance[c]);
        }
        fitLinearVariance(means, variances, model.a[c], model.b[c]);
    }
    return model;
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

LumaNoiseFit estimateLumaNoise(int width, int height, const LinearSrgbTileLoader& load,
                               ProcessingVersion version) {
    LumaNoiseFit fit;
    WaveletNoiseEstimateDiagnostics diagnostics;
    std::vector<FlatSample> samples;
    std::vector<float> tileSigmas;
    cv::Mat patch(64, 64, CV_32FC3);
    for (int y : tilePositions(height)) for (int x : tilePositions(width)) {
        checkProcessingCancellation();
        ++fit.candidateTiles;
        if (width - x < 64 || height - y < 64) continue;
        if (!load(x, y, patch) || patch.rows != 64 || patch.cols != 64 || patch.type() != CV_32FC3 ||
            !cv::checkRange(patch))
            continue;
        float lumaMedian = 0, lumaSigma = 0;
        lumaStatistics(patch, lumaMedian, lumaSigma);
        tileSigmas.push_back(lumaSigma);
        FlatSample sample{};
        if (evaluateFlatPatch64(patch, x, y, diagnostics, sample)) {
            sample.lumaMean = lumaMedian;
            sample.lumaVariance = lumaSigma * lumaSigma;
            samples.push_back(sample);
        }
    }
    finalizeFlatSamples(samples, diagnostics, version);
    fit.flatTiles = static_cast<int>(samples.size());
    if (tileSigmas.empty()) return fit;
    fit.available = true;
    if (samples.size() >= 8) {
        std::vector<float> means, variances;
        for (const auto& sample : samples) {
            means.push_back(std::max(0.f, sample.lumaMean));
            variances.push_back(sample.lumaVariance);
        }
        fitLinearVariance(means, variances, fit.a, fit.b);
    } else {
        // 平坦区不足时退回常数方差：取最安静的十分之一样块，避免把纹理当噪声而放松细节遮罩。
        const float sigma = quantile(std::move(tileSigmas), .1);
        fit.a = 0;
        fit.b = sigma * sigma;
        fit.constantFallback = true;
    }
    return fit;
}

#endif

} // namespace sony2fuji::noise_model
