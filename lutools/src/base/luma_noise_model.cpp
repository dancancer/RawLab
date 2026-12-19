#include "base/luma_noise_model.h"

#include "base/processing_cancellation.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <utility>

namespace sony2fuji::noise_model {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 周期图案判定：功率谱（三通道相加，只取 0…宽/2 列）最高 1% 的能量占比超过 0.35。
bool periodicPower(std::vector<float>& power) {
    double sum=0,peak=0;
    for (float value:power) sum+=value;
    const size_t count=std::max<size_t>(1,power.size()/100);
    std::nth_element(power.begin(),power.end()-count,power.end());
    for (auto it=power.end()-count;it!=power.end();++it) peak+=*it;
    return peak/std::max(sum,1e-20)>.35;
}

double hann(int i, int n) { return .5-.5*std::cos(2*kPi*i/(n-1)); }

// 64 点基 2 FFT（原位，正向）。
void fft64(std::complex<double>* data) {
    constexpr int n = kTileSize;
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    for (int length = 2; length <= n; length <<= 1) {
        const std::complex<double> step = std::polar(1.0, -2 * kPi / length);
        for (int i = 0; i < n; i += length) {
            std::complex<double> w = 1;
            for (int k = 0; k < length / 2; ++k, w *= step) {
                const auto u = data[i + k], v = data[i + k + length / 2] * w;
                data[i + k] = u + v;
                data[i + k + length / 2] = u - v;
            }
        }
    }
}

int mirror(int i, int n) { return i < 0 ? -i : (i >= n ? 2 * n - 2 - i : i); }

constexpr int kBlurRadius = 12;

std::array<float, 2 * kBlurRadius + 1> gaussianKernelSigma3() {
    std::array<double, 2 * kBlurRadius + 1> weights{};
    double sum = 0;
    for (int i = -kBlurRadius; i <= kBlurRadius; ++i) sum += weights[size_t(i + kBlurRadius)] = std::exp(-double(i * i) / 18.0);
    std::array<float, 2 * kBlurRadius + 1> result{};
    for (size_t i = 0; i < weights.size(); ++i) result[i] = float(weights[i] / sum);
    return result;
}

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

// BT.709 亮度残差：与样块判定相同的 σ=3 高斯与 MAD。
void lumaStatistics(const float* patch, float& outMedian, float& outSigma) {
    std::vector<float> luma(size_t(kTileSize) * kTileSize), smooth(luma.size());
    for (size_t i = 0; i < luma.size(); ++i)
        luma[i] = .2126f * patch[3 * i] + .7152f * patch[3 * i + 1] + .0722f * patch[3 * i + 2];
    gaussianBlurTile(luma.data(), smooth.data(), 1);
    std::vector<float> values(luma.size());
    for (size_t i = 0; i < luma.size(); ++i) values[i] = luma[i] - smooth[i];
    outSigma = mad(std::move(values));
    outMedian = quantile(std::move(luma));
}

} // namespace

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

bool evaluateFlatTile(const float* patch, const float* smooth, int x, int y,
                      NoiseTileRejectCounters& counters, FlatSample& outSample,
                      const std::function<bool(const float* residual)>& periodic) {
    std::vector<float> residual(kTileValues);
    for (int i = 0; i < kTileValues; ++i) residual[size_t(i)] = patch[i] - smooth[i];
    FlatSample sample{};
    sample.x = x;
    sample.y = y;
    bool flat=true, noisy=false;
    for (int c=0;c<3;++c) {
        std::vector<float> values,means,gradient;
        values.reserve(4096);
        means.reserve(4096);
        gradient.reserve(3969);
        for (int py=0;py<64;++py) for (int px=0;px<64;++px) {
            const size_t i=(size_t(py)*64+px)*3+c;
            values.push_back(residual[i]);
            means.push_back(patch[i]);
            if (py<63 && px<63) {
                const float current=smooth[i];
                gradient.push_back(std::max(std::abs(current-smooth[i+64*3]),std::abs(current-smooth[i+3])));
            }
        }
        const float sigma=mad(std::move(values));
        noisy |= sigma>=1e-7f;
        sample.gradient[c]=quantile(std::move(gradient),.9);
        if (sample.gradient[c]>std::max(.00002f,.35f*sigma)) flat=false;
        sample.mean[c]=quantile(std::move(means));
        sample.variance[c]=sigma*sigma;
    }
    if (!flat) { ++counters.rejectedStructure; return false; }
    if (!noisy) { ++counters.rejectedLowNoise; return false; }
    if (periodic(residual.data())) { ++counters.rejectedPeriodic; return false; }
    outSample = sample;
    return true;
}

void finalizeFlatSamples(std::vector<FlatSample>& samples, NoiseTileRejectCounters& counters,
                         ProcessingVersion version, float sampleMeanMin[3], float sampleMeanMax[3]) {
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
                    ++counters.rejectedStructure;
                    return true;
                }
            }
            return false;
        }),samples.end());
    }
    if (!samples.empty() && sampleMeanMin && sampleMeanMax) {
        for (int c=0;c<3;++c) {
            sampleMeanMin[c]=sampleMeanMax[c]=samples.front().mean[c];
            for (const auto& sample:samples) {
                sampleMeanMin[c]=std::min(sampleMeanMin[c],sample.mean[c]);
                sampleMeanMax[c]=std::max(sampleMeanMax[c],sample.mean[c]);
            }
        }
    }
}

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

void gaussianBlurTile(const float* source, float* destination, int channels) {
    // σ=3、25 抽头，与 OpenCV 对 32 位浮点取的核长相同；核权重在双精度下归一化。
    constexpr int radius = kBlurRadius;
    static const std::array<float, 2 * kBlurRadius + 1> kernel = gaussianKernelSigma3();
    const int n = kTileSize;
    std::vector<float> rows(size_t(n) * n * channels);
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) for (int c = 0; c < channels; ++c) {
        double sum = 0;
        for (int k = -radius; k <= radius; ++k) sum += kernel[size_t(k + radius)] * source[(size_t(y) * n + mirror(x + k, n)) * channels + c];
        rows[(size_t(y) * n + x) * channels + c] = float(sum);
    }
    for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) for (int c = 0; c < channels; ++c) {
        double sum = 0;
        for (int k = -radius; k <= radius; ++k) sum += kernel[size_t(k + radius)] * rows[(size_t(mirror(y + k, n)) * n + x) * channels + c];
        destination[(size_t(y) * n + x) * channels + c] = float(sum);
    }
}

bool periodicResidualTile(const float* residual) {
    const int n = kTileSize, half = n / 2 + 1;
    std::vector<float> power(size_t(n) * half, 0);
    std::vector<std::complex<double>> plane(size_t(n) * n);
    std::array<std::complex<double>, kTileSize> column{};
    for (int c = 0; c < 3; ++c) {
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) plane[size_t(y) * n + x] = residual[(size_t(y) * n + x) * 3 + c] * hann(y, n) * hann(x, n);
            fft64(&plane[size_t(y) * n]);
        }
        for (int x = 0; x < half; ++x) {
            for (int y = 0; y < n; ++y) column[size_t(y)] = plane[size_t(y) * n + x];
            fft64(column.data());
            for (int y = 0; y < n; ++y) power[size_t(y) * half + x] += float(std::norm(column[size_t(y)]));
        }
    }
    return periodicPower(power);
}

LumaNoiseFit estimateLumaNoise(int width, int height, const TileLoader& load, ProcessingVersion version,
                               std::vector<FlatSample>* outSamples) {
    LumaNoiseFit fit;
    NoiseTileRejectCounters counters;
    std::vector<FlatSample> samples;
    std::vector<float> tileSigmas;
    std::vector<float> patch(kTileValues), smooth(kTileValues);
    for (int y : tilePositions(height)) for (int x : tilePositions(width)) {
        checkProcessingCancellation();
        ++fit.candidateTiles;
        if (width - x < 64 || height - y < 64) continue;
        if (!load(x, y, patch.data()) ||
            !std::all_of(patch.begin(), patch.end(), [](float v) { return std::isfinite(v); }))
            continue;
        float lumaMedian = 0, lumaSigma = 0;
        lumaStatistics(patch.data(), lumaMedian, lumaSigma);
        tileSigmas.push_back(lumaSigma);
        gaussianBlurTile(patch.data(), smooth.data(), 3);
        FlatSample sample{};
        if (evaluateFlatTile(patch.data(), smooth.data(), x, y, counters, sample, periodicResidualTile)) {
            sample.lumaMean = lumaMedian;
            sample.lumaVariance = lumaSigma * lumaSigma;
            samples.push_back(sample);
        }
    }
    finalizeFlatSamples(samples, counters, version);
    fit.flatTiles = static_cast<int>(samples.size());
    if (outSamples) *outSamples = samples;
    for (const auto& sample : samples) fit.flatTileOrigins.push_back({sample.x, sample.y});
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

} // namespace sony2fuji::noise_model
