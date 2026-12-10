#include "wavelet_denoise.h"
#include "sony2fuji/color_converter.h"
#include "gpu/denoise.h"
#include "gpu/eaw_gpu.h"
#include <atomic>
#include <cmath>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <vector>
#include <stdexcept>

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include "wavelet_tile.h"
#include "processing_cancellation.h"
#include "core/parallel_pixels.h"
#include "core/eaw_hwy.h"
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include <exception>
#include <mutex>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <wavelib.h>

namespace {
struct WaveletGpuFailure {
    sony2fuji::GpuFailureKind failure = sony2fuji::GpuFailureKind::ProcessingError;
    sony2fuji::GpuBackendFault fault = sony2fuji::GpuBackendFault::FilterError;
    std::string message;
};
constexpr int levels = 4, halo = 96, tileSize = 512;
constexpr int coarseLevels = 6, coarseHalo = 256;
using Bands = std::array<std::array<float,3>,levels>;
struct Sample { int x, y; cv::Vec3f mean, variance, gradient{}; };
struct NoiseModel {
    cv::Vec3f a, b;
    std::array<Bands,3> sigma;
    std::array<std::array<std::array<float,3>,coarseLevels-levels>,2> coarseSigma{};
    std::array<std::array<float,3>,coarseLevels-levels> lumaCoarseSigma{};
};

NoiseModel fitNoise(const std::vector<Sample>& samples);

float quantile(std::vector<float> values, double fraction = .5) {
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

cv::Matx33f opponent() {
    const float a=1/std::sqrt(3.f), b=1/std::sqrt(2.f), c=1/std::sqrt(6.f);
    return {a,a,a, b,0,-b, c,-2*c,c};
}

void transformOpponent(const cv::Mat& source,cv::Mat& output,const cv::Matx33f& matrix) {
    // 保留 v0.8.2 的 OpenCV 计算顺序，分块重建也必须使用同一实现。
    cv::transform(source,output,matrix);
}

std::vector<int> positions(int length) {
    const int count = std::min(12,std::max(1,length/64));
    std::vector<int> result;
    for (int i=0;i<count;++i)
        result.push_back(count==1 ? 0 : static_cast<int>(double(i)*std::max(0,length-64)/(count-1)));
    return result;
}

bool periodic(const cv::Mat& residual) {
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
                         sony2fuji::WaveletNoiseEstimateDiagnostics& diagnostics, Sample& outSample) {
    cv::Mat smooth;
    cv::GaussianBlur(patch,smooth,{},3);
    const cv::Mat residual=patch-smooth;
    Sample sample{x,y,{}, {}};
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
    if (periodic(residual)) { ++diagnostics.rejectedPeriodic; return false; }
    outSample = sample;
    return true;
}

void finalizeFlatSamples(std::vector<Sample>& samples,
                         sony2fuji::WaveletNoiseEstimateDiagnostics& diagnostics,
                         sony2fuji::ProcessingVersion version) {
    if (version != sony2fuji::ProcessingVersion::Legacy && samples.size()>=8) {
        const auto model=fitNoise(samples);
        // 图案不能用自身抬高的 MAD 无限放宽结构门；固定首轮模型，只筛选一次。
        samples.erase(std::remove_if(samples.begin(),samples.end(),[&](const Sample& sample) {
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

std::vector<Sample> flatSamples(const cv::Mat& rgb, sony2fuji::WaveletNoiseEstimateDiagnostics& diagnostics,
                              sony2fuji::ProcessingVersion version = sony2fuji::ProcessingVersion::C5V2,
                              sony2fuji::ColorSpace sourceSpace = sony2fuji::ColorSpace::sRGB) {
    std::vector<Sample> samples;
    sony2fuji::ColorConverter::Matrix3x3 toSRGB{};
    if (sourceSpace != sony2fuji::ColorSpace::sRGB) {
        toSRGB = sony2fuji::ColorConverter::getConversionMatrix(sourceSpace, sony2fuji::ColorSpace::sRGB);
    }
    for (int y:positions(rgb.rows)) for (int x:positions(rgb.cols)) {
        sony2fuji::checkProcessingCancellation();
        ++diagnostics.candidateTiles;
        cv::Mat patch=rgb(cv::Rect(x,y,std::min(64,rgb.cols-x),std::min(64,rgb.rows-y))).clone();
        // Calibration uses full 64-pixel tiles, keeping SWT's size contract explicit.
        if (patch.rows<64 || patch.cols<64) { ++diagnostics.rejectedSmall; continue; }
        if (sourceSpace != sony2fuji::ColorSpace::sRGB) {
            for (int py = 0; py < patch.rows; ++py) {
                auto* row = patch.ptr<cv::Vec3f>(py);
                for (int px = 0; px < patch.cols; ++px) {
                    const auto converted = sony2fuji::ColorConverter::applyMatrix(
                        sony2fuji::RGB(row[px][0], row[px][1], row[px][2]), toSRGB);
                    row[px] = cv::Vec3f(converted.r, converted.g, converted.b);
                }
            }
        }
        Sample sample{};
        if (evaluateFlatPatch64(patch, x, y, diagnostics, sample)) {
            samples.push_back(sample);
        }
    }
    finalizeFlatSamples(samples, diagnostics, version);
    return samples;
}

// 二变量凸回归用 soft-L1 的迭代加权最小二乘；边界解显式检查，避免负方差。
NoiseModel fitNoise(const std::vector<Sample>& samples) {
    NoiseModel model{};
    for (int c=0;c<3;++c) {
        std::vector<float> means,variances;
        for (const auto& sample:samples) {
            means.push_back(std::max(0.f,sample.mean[c]));
            variances.push_back(sample.variance[c]);
        }
        const double scale=std::max(double(quantile(variances)),1e-12);
        const auto range=std::minmax_element(means.begin(),means.end());
        if (*range.second-*range.first<.01f) { model.a[c]=0; model.b[c]=scale; continue; }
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
        model.a[c]=static_cast<float>(a); model.b[c]=static_cast<float>(b);
    }
    return model;
}

// 仅描述已有样本和拟合，不参与阈值、样本选择或模型求解；残差不是置信概率。
void describeFit(const std::vector<Sample>& samples, const NoiseModel& model,
                 sony2fuji::WaveletNoiseEstimateDiagnostics& diagnostics) {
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

void normalizeInto(const cv::Mat& rgb, const NoiseModel& model, cv::Mat& result, bool allowParallel = true) {
    result.create(rgb.size(), CV_32FC3);
    const float a0 = std::max(model.a[0], 1e-12f), b0 = std::max(model.b[0], 1e-12f) + .375f * a0 * a0, r0 = std::sqrt(b0);
    const float a1 = std::max(model.a[1], 1e-12f), b1 = std::max(model.b[1], 1e-12f) + .375f * a1 * a1, r1 = std::sqrt(b1);
    const float a2 = std::max(model.a[2], 1e-12f), b2 = std::max(model.b[2], 1e-12f) + .375f * a2 * a2, r2 = std::sqrt(b2);
    auto processRows = [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const auto* input = rgb.ptr<cv::Vec3f>(y);
            auto* output = result.ptr<cv::Vec3f>(y);
            for (int x = 0; x < rgb.cols; ++x) {
                const float v0 = input[x][0], v1 = input[x][1], v2 = input[x][2];
                output[x][0] = v0 >= 0 ? 2 * v0 / (std::sqrt(a0 * v0 + b0) + r0) : v0 / r0;
                output[x][1] = v1 >= 0 ? 2 * v1 / (std::sqrt(a1 * v1 + b1) + r1) : v1 / r1;
                output[x][2] = v2 >= 0 ? 2 * v2 / (std::sqrt(a2 * v2 + b2) + r2) : v2 / r2;
            }
        }
    };
    if (allowParallel) {
        sony2fuji::parallelRowRanges(rgb.rows, rgb.cols, processRows);
    } else {
        processRows(0, rgb.rows);
    }
}

cv::Mat normalize(const cv::Mat& rgb,const NoiseModel& model) {
    cv::Mat result;
    normalizeInto(rgb, model, result, true);
    return result;
}

template <typename Fn>
void runParallelTiles(int count, int maxConcurrency, Fn&& fn) {
    const auto cancellation = sony2fuji::processingCancellation;
    cancellation.check();
    if (count <= 0) return;

    std::atomic<bool> failed{false};
    std::atomic<bool> localCancelled{false};
    std::exception_ptr workerError;
    std::mutex errorMutex;

    auto invokeRange = [&](int first, int last) {
        try {
            for (int index = first; index < last; ++index) {
                if (failed.load(std::memory_order_acquire)) return;
                if (cancellation.cancelled()) {
                    localCancelled.store(true, std::memory_order_release);
                    failed.store(true, std::memory_order_release);
                    return;
                }
                fn(index);
            }
        } catch (const sony2fuji::ProcessingCancelled&) {
            localCancelled.store(true, std::memory_order_release);
            failed.store(true, std::memory_order_release);
        } catch (...) {
            std::lock_guard<std::mutex> lock(errorMutex);
            if (!workerError) workerError = std::current_exception();
            failed.store(true, std::memory_order_release);
        }
    };

    const int cvThreads = cv::getNumThreads();
    const int cap = cvThreads > 0 ? std::min(maxConcurrency, cvThreads) : maxConcurrency;
    if (count > 1 && sony2fuji::CpuExecutor::effectiveThreads(cap) > 1 && !sony2fuji::CpuExecutor::inWorker()) {
        struct WorkerCancellationGuard {
            sony2fuji::ProcessingCancellation previous;
            explicit WorkerCancellationGuard(const sony2fuji::ProcessingCancellation& active)
                : previous(sony2fuji::processingCancellation) {
                sony2fuji::processingCancellation = active;
            }
            ~WorkerCancellationGuard() { sony2fuji::processingCancellation = previous; }
        };
        sony2fuji::CpuExecutor::parallelForRangesWithCap(
            static_cast<size_t>(count), 1, cap,
            [&](size_t first, size_t last) {
                const WorkerCancellationGuard guard(cancellation);
                invokeRange(static_cast<int>(first), static_cast<int>(last));
            });
    } else {
        invokeRange(0, count);
    }

    if (workerError) std::rethrow_exception(workerError);
    if (localCancelled.load(std::memory_order_acquire)) throw sony2fuji::ProcessingCancelled();
    cancellation.check();
}

class StationaryWavelet {
    std::unique_ptr<wave_set,decltype(&wave_free)> wave{wave_init("db2"),wave_free};
    std::unique_ptr<wt2_set,decltype(&wt2_free)> transform;
    std::unique_ptr<double,decltype(&std::free)> data{nullptr,std::free};
    size_t count;
    int depth;
public:
    explicit StationaryWavelet(const cv::Mat& plane,int levelCount=levels)
        : transform(wt2_init(wave.get(),"swt",plane.rows,plane.cols,levelCount),wt2_free),
          count(plane.total()),depth(levelCount) {
        std::vector<double> input(count);
        for (int y=0;y<plane.rows;++y) for (int x=0;x<plane.cols;++x) input[y*plane.cols+x]=plane.at<float>(y,x);
        data.reset(swt2(transform.get(),input.data()));
        if (!data) throw std::bad_alloc();
    }
    cv::Mat band(int scale,int direction) const {
        const int block=1+scale*3+direction;
        const float divisor=static_cast<float>(1<<(depth-scale));
        cv::Mat result(transform->rows,transform->cols,CV_32F);
        for (size_t i=0;i<count;++i) result.ptr<float>()[i]=static_cast<float>(data.get()[block*count+i]/divisor);
        return result;
    }
    void setBand(int scale,int direction,const cv::Mat& values) {
        const int block=1+scale*3+direction;
        const double multiplier=1<<(depth-scale);
        for (size_t i=0;i<count;++i) data.get()[block*count+i]=values.ptr<float>()[i]*multiplier;
    }
    cv::Mat reconstruct() {
        std::vector<double> output(count);
        iswt2(transform.get(),data.get(),output.data());
        cv::Mat result(transform->rows,transform->cols,CV_32F);
        for (size_t i=0;i<count;++i) result.ptr<float>()[i]=static_cast<float>(output[i]);
        return result;
    }
};

void calibrateBands(NoiseModel& model,const cv::Mat& transformed,const std::vector<Sample>& samples) {
    const int count=std::min(24,static_cast<int>(samples.size()));
    std::array<std::array<std::array<std::vector<float>,3>,levels>,3> measurements;
    for (auto& channel:measurements) for (auto& scale:channel) for (auto& direction:scale) direction.resize(count);
    cv::parallel_for_(cv::Range(0,count),[&](const cv::Range& range) {
        for (int i=range.start;i<range.end;++i) {
            const auto& sample=samples[static_cast<size_t>(double(i)*(samples.size()-1)/(count-1))];
            cv::Mat patch;
            cv::copyMakeBorder(transformed(cv::Rect(sample.x,sample.y,64,64)).clone(),patch,halo,halo,halo,halo,cv::BORDER_REFLECT_101);
            for (int c=0;c<3;++c) {
                cv::Mat plane;
                cv::extractChannel(patch,plane,c);
                StationaryWavelet transform(plane);
                for (int scale=0;scale<levels;++scale) for (int direction=0;direction<3;++direction) {
                    const auto band=transform.band(scale,direction);
                    std::vector<float> values;
                    for (int y=halo;y<halo+64;++y) for (int x=halo;x<halo+64;++x) values.push_back(band.at<float>(y,x));
                    measurements[c][scale][direction][i]=mad(std::move(values));
                }
            }
        }
    },4);
    for (int c=0;c<3;++c) for (int scale=0;scale<levels;++scale) for (int direction=0;direction<3;++direction)
        model.sigma[c][scale][direction]=std::max(1e-6f,quantile(std::move(measurements[c][scale][direction])));
}

void calibrateCoarseBands(NoiseModel& model,const cv::Mat& transformed,const std::vector<Sample>& samples) {
    constexpr int extraLevels=coarseLevels-levels;
    using CoarseCoefficients=std::array<std::array<std::array<std::vector<float>,3>,extraLevels>,2>;
    CoarseCoefficients measurements;
    std::array<std::array<std::vector<float>,3>,extraLevels> sharedNoise;
    const int count=std::min(16,static_cast<int>(samples.size()));
    for (auto& channel:measurements) for (auto& scale:channel) for (auto& direction:scale) direction.resize(count);
    for (auto& scale:sharedNoise) for (auto& direction:scale) direction.resize(count);
    const int width=std::min(128,transformed.cols/64*64),height=std::min(128,transformed.rows/64*64);
    cv::parallel_for_(cv::Range(0,count),[&](const cv::Range& range) {
        for (int i=range.start;i<range.end;++i) {
            const auto& sample=samples[static_cast<size_t>(double(i)*(samples.size()-1)/(count-1))];
            const int x=std::clamp(sample.x+32-width/2,0,transformed.cols-width);
            const int y=std::clamp(sample.y+32-height/2,0,transformed.rows-height);
            // 粗层读取真实邻域，不能靠重复反射 64 像素样块来估计更大色斑。
            CoarseCoefficients coefficients;
            for (int c=1;c<3;++c) {
                const auto plane=sony2fuji::waveletTilePlane(transformed,{x,y,width,height},coarseHalo,1,c);
                StationaryWavelet transform(plane,coarseLevels);
                for (int scale=0;scale<extraLevels;++scale) for (int direction=0;direction<3;++direction) {
                    const auto band=transform.band(scale,direction);
                    std::vector<float> values;
                    values.reserve(width*height);
                    for (int py=coarseHalo;py<coarseHalo+height;++py) for (int px=coarseHalo;px<coarseHalo+width;++px)
                        values.push_back(band.at<float>(py,px));
                    measurements[c-1][scale][direction][i]=mad(values);
                    coefficients[c-1][scale][direction]=std::move(values);
                }
            }
            for (int scale=0;scale<extraLevels;++scale) for (int direction=0;direction<3;++direction) {
                const auto& u=coefficients[0][scale][direction];
                const auto& v=coefficients[1][scale][direction];
                double su=0,sv=0,suu=0,svv=0,suv=0;
                for (size_t j=0;j<u.size();++j) {
                    su+=u[j]; sv+=v[j]; suu+=double(u[j])*u[j];
                    svv+=double(v[j])*v[j]; suv+=double(u[j])*v[j];
                }
                const double count=u.size();
                const double vu=(suu-su*su/count)/(count-1),vv=(svv-sv*sv/count)/(count-1);
                const double covariance=(suv-su*sv/count)/(count-1);
                // 单一色相渐变主要沿一个方向变化；较小特征值只补充两方向共有的波动。
                const double variance=.5*(vu+vv-std::hypot(vu-vv,2*covariance));
                sharedNoise[scale][direction][i]=static_cast<float>(std::sqrt(std::max(0.,variance)));
            }
        }
    },4);
    for (int c=1;c<3;++c) for (int scale=0;scale<extraLevels;++scale) for (int direction=0;direction<3;++direction) {
        const float anchor=model.sigma[c][0][direction];
        const float correlation=std::clamp(anchor/model.sigma[c][1][direction],1.f,2.f);
        // 用细层的相关噪声证据限制粗层估计，避免真实颜色渐变被当成噪声。
        const float limit=std::max(anchor*correlation/std::sqrt(static_cast<float>(1<<(extraLevels-scale))),
            quantile(sharedNoise[scale][direction]));
        model.coarseSigma[c-1][scale][direction]=std::max(1e-6f,
            std::min(limit,quantile(std::move(measurements[c-1][scale][direction]))));
    }
}

void calibrateLumaCoarseBands(NoiseModel& model,const cv::Mat& transformed,const std::vector<Sample>& samples) {
    constexpr int extraLevels=coarseLevels-levels;
    std::array<std::array<std::vector<float>,3>,extraLevels> measurements;
    const int count=std::min(16,static_cast<int>(samples.size()));
    for (auto& scale:measurements) for (auto& direction:scale) direction.resize(count);
    const int width=std::min(128,transformed.cols/64*64),height=std::min(128,transformed.rows/64*64);
    cv::parallel_for_(cv::Range(0,count),[&](const cv::Range& range) {
        for (int i=range.start;i<range.end;++i) {
            const auto& sample=samples[static_cast<size_t>(double(i)*(samples.size()-1)/(count-1))];
            const int x=std::clamp(sample.x+32-width/2,0,transformed.cols-width);
            const int y=std::clamp(sample.y+32-height/2,0,transformed.rows-height);
            const auto plane=sony2fuji::waveletTilePlane(transformed,{x,y,width,height},coarseHalo,1,0);
            StationaryWavelet transform(plane,coarseLevels);
            for (int scale=0;scale<extraLevels;++scale) for (int direction=0;direction<3;++direction) {
                const auto band=transform.band(scale,direction);
                std::vector<float> values;
                values.reserve(width*height);
                for (int py=coarseHalo;py<coarseHalo+height;++py) for (int px=coarseHalo;px<coarseHalo+width;++px)
                    values.push_back(band.at<float>(py,px));
                measurements[scale][direction][i]=mad(std::move(values));
            }
        }
    },4);
    for (int scale=0;scale<extraLevels;++scale) for (int direction=0;direction<3;++direction) {
        const float anchor=model.sigma[0][0][direction];
        const float decay=std::clamp(anchor/model.sigma[0][1][direction],.5f,1.f);
        // 归一化白噪声每层约减半；沿细层实测衰减外推上界，避免真实缓变明暗抬高粗层 MAD。
        const float limit=anchor*std::pow(decay,static_cast<float>(extraLevels-scale));
        model.lumaCoarseSigma[scale][direction]=std::max(1e-6f,
            std::min(limit,quantile(std::move(measurements[scale][direction]))));
    }
}

float bandSigma(const NoiseModel& model,int channel,int level,int direction) {
    if (level<=levels) return model.sigma[channel][levels-level][direction];
    return channel==0 ? model.lumaCoarseSigma[coarseLevels-level][direction] :
        model.coarseSigma[channel-1][coarseLevels-level][direction];
}

cv::Mat filterPlane(const cv::Mat& plane,const NoiseModel& model,const sony2fuji::WaveletDenoiseOptions& options,int channel,
                    sony2fuji::GpuMode gpuMode,std::atomic<bool>& gpuUsed) {
    const float strength=channel==0 ? options.luma*.02f : options.chroma*.025f;
    if (strength==0) return plane.clone();
    const bool legacy=options.processingVersion==sony2fuji::ProcessingVersion::Legacy;
    const int depth=(channel==0 ? !legacy : options.coarse>0) ? coarseLevels : levels;
    auto thresholdScale=[&](int level) {
        if (legacy) return strength*(level>=levels ? (channel==0 ? .5f : options.coarse*.01f) : 1.f);
        // 只加强中间尺度，避免靠压低最细颗粒或缓变明暗来掩盖结块。
        if (channel==0) return strength*(level==3 || level==4 ? 2.f : 1.f);
        return strength*(level>=levels ? options.coarse*.01f : 1.f);
    };
    if (gpuMode != sony2fuji::GpuMode::Off) {
        sony2fuji::WaveletFilterSettings settings;
        settings.depth = depth;
        settings.luminance = channel == 0;
        settings.processingVersion = options.processingVersion;
        for (int scale = 0; scale < depth; ++scale) {
            const int sourceLevel = depth - scale;
            settings.thresholdScale[scale] = thresholdScale(sourceLevel);
            for (int direction = 0; direction < 3; ++direction)
                settings.sigma[scale * 3 + direction] = bandSigma(model, channel, sourceLevel, direction);
        }
        cv::Mat result(plane.size(), CV_32F);
        sony2fuji::lastGpuFilterOutcome() = {};
        if (sony2fuji::gpuWaveletFilter(plane.ptr<float>(), plane.cols, plane.rows, settings, result.ptr<float>())) {
            gpuUsed.store(true, std::memory_order_relaxed);
            return result;
        }
        if (gpuMode == sony2fuji::GpuMode::Force) {
            const auto outcome = sony2fuji::lastGpuFilterOutcome();
            throw WaveletGpuFailure{
                outcome.failure != sony2fuji::GpuFailureKind::None
                    ? outcome.failure
                    : sony2fuji::GpuFailureKind::ProcessingError,
                outcome.fault != sony2fuji::GpuBackendFault::None
                    ? outcome.fault
                    : sony2fuji::GpuBackendFault::FilterError,
                outcome.message
            };
        }
    }
    StationaryWavelet transform(plane,depth);
    for (int scale=0;scale<depth;++scale) {
        const int sourceLevel=depth-scale;
        const float scaleStrength=thresholdScale(sourceLevel);
        const bool firm=sony2fuji::waveletUsesFirmThreshold(sourceLevel,channel==0,options.processingVersion);
        for (int direction=0;direction<3;++direction) {
            cv::Mat band=transform.band(scale,direction),power;
            const int window=sony2fuji::waveletEnergyWindow(sourceLevel,channel==0,options.processingVersion);
            cv::boxFilter(band.mul(band),power,-1,{window,window});
            const float sigma=bandSigma(model,channel,sourceLevel,direction);
            const float variance=sigma*sigma;
            for (int y=0;y<band.rows;++y) {
                auto* values=band.ptr<float>(y);
                const auto* energy=power.ptr<float>(y);
                for (int x=0;x<band.cols;++x) {
                    const float threshold=scaleStrength*variance/std::sqrt(std::max(energy[x]-variance,.05f*variance));
                    const float magnitude=std::abs(values[x]);
                    const float soft=std::max(magnitude-threshold,0.f);
                    // 中尺度色度采用 T 到 2T 的连续过渡，强颜色系数不再持续被软阈值削弱。
                    values[x]=std::copysign(firm ? std::min(magnitude,2*soft) : soft,values[x]);
                }
            }
            transform.setBand(scale,direction,band);
        }
    }
    return transform.reconstruct();
}

cv::Mat filter(const cv::Mat& transformed,const NoiseModel& model,const sony2fuji::WaveletDenoiseOptions& options,
                sony2fuji::GpuMode gpuMode,std::atomic<bool>& gpuUsed) {
    const int height=transformed.rows,width=transformed.cols;
    const bool coarseChroma=options.chroma>0 && options.coarse>0;
    const bool coarseLuma=options.processingVersion!=sony2fuji::ProcessingVersion::Legacy && options.luma>0;
    const bool coarse=coarseLuma || coarseChroma;
    const int centerSize=coarse ? 1024 : tileSize;
    cv::Mat output(transformed.size(),CV_32FC3);
    const int columns=(width+centerSize-1)/centerSize, rows=(height+centerSize-1)/centerSize;
    int stripes=coarse ? 4 : 8;
#if defined(SONY2FUJI_PLATFORM_ANDROID)
    // 大图的六层 SWT 每个 tile 需要约 400 MiB；移动端避免并发叠加。
    if (coarse && transformed.total()>4*1024*1024) stripes=1;
#endif
    runParallelTiles(columns*rows, stripes, [&](int index) {
        const int x=index%columns*centerSize,y=index/columns*centerSize;
        const int w=std::min(centerSize,width-x),h=std::min(centerSize,height-y);
        for (int c=0;c<3;++c) {
            const bool extended=c==0 ? coarseLuma : coarseChroma;
            const int radius=extended ? coarseHalo : halo, divisor=extended ? 1<<coarseLevels : 1<<levels;
            const auto plane=sony2fuji::waveletTilePlane(transformed,{x,y,w,h},radius,divisor,c);
            const auto filtered=filterPlane(plane,model,options,c,gpuMode,gpuUsed);
            for (int py=0;py<h;++py) for (int px=0;px<w;++px)
                output.at<cv::Vec3f>(y+py,x+px)[c]=filtered.at<float>(radius+py,radius+px);
        }
    });
    return output;
}

void filterWorking(cv::Mat& transformed,const sony2fuji::ImageData& source,sony2fuji::ColorSpace space,
                   const NoiseModel& model,const sony2fuji::WaveletDenoiseOptions& options,
                   sony2fuji::GpuMode gpuMode,std::atomic<bool>& gpuUsed) {
    const bool coarseChroma=options.chroma>0 && options.coarse>0;
    const bool coarseLuma=options.processingVersion!=sony2fuji::ProcessingVersion::Legacy && options.luma>0;
    const bool coarse=coarseLuma || coarseChroma;
    const int centerSize=coarse ? 1024 : tileSize;
    const int margin=coarse ? coarseHalo : halo,alignment=1<<(coarse ? coarseLevels : levels);
    const int columns=(transformed.cols+centerSize-1)/centerSize;
    const int rows=(transformed.rows+centerSize-1)/centerSize;
#if defined(SONY2FUJI_PLATFORM_ANDROID) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    const int stripes = coarse ? 1 : 4;
#else
    const int stripes = coarse ? (transformed.total() > 16 * 1024 * 1024 ? 1 : 2) : 8;
#endif
    runParallelTiles(columns*rows, stripes, [&](int index) {
        const int x=(index%columns)*centerSize, y=(index/columns)*centerSize;
        const int w=std::min(centerSize,transformed.cols-x),h=std::min(centerSize,transformed.rows-y);
        // 从不可变 RAW 重建当前 tile，避免保留跨越整图宽度的原始行带。
        // 反射与对齐均按整张源图计算，与 waveletTilePlane 的边界完全一致。
        sony2fuji::ImageData original((w+alignment-1)/alignment*alignment+2*margin,
            (h+alignment-1)/alignment*alignment+2*margin);
        for (int py=0;py<original.height;++py) {
            const int sy=cv::borderInterpolate(y-margin+py,source.height,cv::BORDER_REFLECT_101);
            const sony2fuji::RGB* srcRow=source.pixels.data()+static_cast<size_t>(sy)*source.width;
            sony2fuji::RGB* dstRow=original.pixels.data()+static_cast<size_t>(py)*original.width;
            for (int px=0;px<original.width;++px) {
                const int sx=cv::borderInterpolate(x-margin+px,source.width,cv::BORDER_REFLECT_101);
                dstRow[px]=srcRow[sx];
            }
        }
        if (sony2fuji::ColorConverter().convertImage(original,space,sony2fuji::ColorSpace::sRGB)!=sony2fuji::ErrorCode::Success)
            throw std::runtime_error("Cannot reload wavelet source color space");
        cv::Mat tile(original.height,original.width,CV_32FC3,original.pixels.data());
        {
            cv::Mat normalized;
            normalizeInto(tile,model,normalized,false);
            transformOpponent(normalized,tile,opponent());
        }
        for (int c=0;c<3;++c) {
            const bool extended=c==0 ? coarseLuma : coarseChroma;
            const int radius=extended ? coarseHalo : halo,divisor=extended ? 1<<coarseLevels : 1<<levels;
            const auto plane=sony2fuji::waveletTilePlane(tile,{margin,margin,w,h},radius,divisor,c);
            const auto filtered=filterPlane(plane,model,options,c,gpuMode,gpuUsed);
            for (int py=0;py<h;++py) {
                const float* srcRow=filtered.ptr<float>(radius+py)+radius;
                auto* dstRow=transformed.ptr<cv::Vec3f>(y+py)+x;
                for (int px=0;px<w;++px) dstRow[px][c]=srcRow[px];
            }
        }
    });
}

void restore(cv::Mat& rgb,cv::Mat filtered,const NoiseModel& model,
             sony2fuji::ProcessingVersion version = sony2fuji::ProcessingVersion::C5V2) {
    cv::Mat normalized;
    transformOpponent(filtered,normalized,opponent().t());
    filtered.release();
    cv::Mat difference;
    normalizeInto(rgb, model, difference, !sony2fuji::CpuExecutor::inWorker());
    cv::subtract(difference,normalized,difference);
    cv::multiply(difference,difference,difference);
    cv::GaussianBlur(difference,difference,{},3);
    const float a0=std::max(model.a[0],1e-12f), b0=std::max(model.b[0],1e-12f)+.375f*a0*a0;
    const float a1=std::max(model.a[1],1e-12f), b1=std::max(model.b[1],1e-12f)+.375f*a1*a1;
    const float a2=std::max(model.a[2],1e-12f), b2=std::max(model.b[2],1e-12f)+.375f*a2*a2;
    const float aArr[3]={a0,a1,a2};
    const float sqrtBArr[3]={std::sqrt(b0),std::sqrt(b1),std::sqrt(b2)};
    sony2fuji::parallelRowRanges(rgb.rows, rgb.cols, [&](int firstRow, int lastRow) {
        for (int y=firstRow;y<lastRow;++y) {
            const auto* normRow=normalized.ptr<cv::Vec3f>(y);
            const auto* diffRow=difference.ptr<cv::Vec3f>(y);
            auto* dstRow=rgb.ptr<cv::Vec3f>(y);
            for (int x=0;x<rgb.cols;++x) for (int c=0;c<3;++c) {
                const float a=aArr[c], sqrtB=sqrtBArr[c];
                const float value=normRow[x][c];
                if (version==sony2fuji::ProcessingVersion::Legacy) {
                    const float positive=std::max(value,0.f);
                    dstRow[x][c]=sqrtB*value+.25f*a*positive*positive+
                        (value>0 ? .25f*a*diffRow[x][c] : 0.f);
                    continue;
                }
                const float variance=std::max(diffRow[x][c],0.f), radius=std::sqrt(variance);
                const float linear=sqrtB*value;
                // 对称扰动的逆变换均值在零点附近连续，避免舍入误差触发整项方差补偿。
                if (value>=radius) dstRow[x][c]=linear+.25f*a*value*value+.25f*a*variance;
                else if (value<=-radius) dstRow[x][c]=linear;
                else {
                    const float positive=value+radius;
                    dstRow[x][c]=linear+.125f*a*positive*positive;
                }
            }
        }
    });
}

void restoreWorking(cv::Mat& filtered,const sony2fuji::ImageData& source,sony2fuji::ColorSpace space,
                    const NoiseModel& model,sony2fuji::ProcessingVersion version) {
    constexpr int rowsPerBand=128,margin=12;
    cv::Mat previous;
    int previousFirst=0,previousEnd=0;
    for (int y=0;y<filtered.rows;y+=rowsPerBand) {
        const int end=std::min(filtered.rows,y+rowsPerBand);
        const int top=std::max(0,y-margin),bottom=std::min(filtered.rows,end+margin);
        cv::Mat band=filtered.rowRange(top,bottom).clone();
        if (top<previousEnd)
            previous.rowRange(top-previousFirst,previousEnd-previousFirst).copyTo(band.rowRange(0,previousEnd-top));
        previousEnd=end;previousFirst=std::max(0,end-margin);
        previous=band.rowRange(previousFirst-top,previousEnd-top).clone();
        sony2fuji::ImageData original(source.width,bottom-top);
        std::copy_n(source.pixels.data()+size_t(top)*source.width,original.pixels.size(),original.pixels.data());
        if (sony2fuji::ColorConverter().convertImage(original,space,sony2fuji::ColorSpace::sRGB)!=sony2fuji::ErrorCode::Success)
            throw std::runtime_error("Cannot restore wavelet source color space");
        cv::Mat rgb(original.height,original.width,CV_32FC3,original.pixels.data());
        restore(rgb,std::move(band),model,version);
        rgb.rowRange(y-top,end-top).copyTo(filtered.rowRange(y,end));
    }
}

#include "eaw_denoise_impl.h"
} // namespace
#endif

namespace sony2fuji {
struct WaveletDenoiseAnalysisCache::Impl {
    std::string key;
    ProcessingVersion processingVersion = ProcessingVersion::C5V2;
    int width = 0, height = 0;
    bool ready = false, coarseReady = false, lumaCoarseReady = false;
    WaveletNoiseEstimateDiagnostics estimate;
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    NoiseModel model{};
    eaw::Analysis eawAnalysis{};
    bool eawReady = false;
    int fitSampleCount = 0;
    std::vector<Sample> samples;
#endif
};

WaveletDenoiseAnalysisCache::WaveletDenoiseAnalysisCache() = default;
WaveletDenoiseAnalysisCache::~WaveletDenoiseAnalysisCache() = default;
WaveletDenoiseAnalysisCache::WaveletDenoiseAnalysisCache(WaveletDenoiseAnalysisCache&&) noexcept = default;
WaveletDenoiseAnalysisCache& WaveletDenoiseAnalysisCache::operator=(WaveletDenoiseAnalysisCache&&) noexcept = default;
void WaveletDenoiseAnalysisCache::clear() { state.reset(); }

const char* waveletDenoiseOutcomeName(WaveletDenoiseOutcome outcome) {
    switch (outcome) {
    case WaveletDenoiseOutcome::NotRun: return "not_run";
    case WaveletDenoiseOutcome::Disabled: return "disabled";
    case WaveletDenoiseOutcome::ZeroStrength: return "zero_strength";
    case WaveletDenoiseOutcome::InvalidOptions: return "invalid_options";
    case WaveletDenoiseOutcome::InvalidImage: return "invalid_image";
    case WaveletDenoiseOutcome::UnsupportedBuild: return "unsupported_build";
    case WaveletDenoiseOutcome::SmallImage: return "small_image";
    case WaveletDenoiseOutcome::LowNoise: return "low_noise";
    case WaveletDenoiseOutcome::InsufficientSamples: return "insufficient_samples";
    case WaveletDenoiseOutcome::Applied: return "applied";
    case WaveletDenoiseOutcome::GpuFailure: return "gpu_failure";
    case WaveletDenoiseOutcome::ProcessingFailure: return "processing_failure";
    }
    return "unknown";
}

bool waveletDenoiseAvailable() {
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    return true;
#else
    return false;
#endif
}
bool validWaveletDenoiseOptions(const WaveletDenoiseOptions& options) {
    if (!validProcessingVersion(options.processingVersion)) return false;
    for (float value : {options.luma, options.chroma, options.coarse})
        if (!std::isfinite(value) || value < 0 || value > 100) return false;
    return true;
}
ErrorCode applyWaveletDenoise(ImageData& image, const WaveletDenoiseOptions& options, WaveletDenoiseDiagnostics* diagnostics,
    GpuMode gpuMode, WaveletDenoiseAnalysisCache* analysis, const std::string& sourceKey,
    const ImageData* immutableSource, ColorSpace sourceSpace, const ImageData* noiseSource) {
    if (diagnostics) *diagnostics = {};
    auto finish = [&](WaveletDenoiseOutcome outcome, ErrorCode code) {
        if (diagnostics) diagnostics->outcome=outcome;
        return code;
    };
    if (!validWaveletDenoiseOptions(options)) return finish(WaveletDenoiseOutcome::InvalidOptions, ErrorCode::InvalidFormat);
    if (!options.active()) return finish(options.enabled ? WaveletDenoiseOutcome::ZeroStrength :
        WaveletDenoiseOutcome::Disabled, ErrorCode::Success);
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    try {
        const bool reloadable = immutableSource && immutableSource != &image;
        if (reloadable && (immutableSource->width <= 0 || immutableSource->height <= 0 ||
            immutableSource->pixels.size() != static_cast<size_t>(immutableSource->width) * immutableSource->height))
            return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        auto reload = [&]() {
            image = *immutableSource;
            return ColorConverter().convertImage(image, sourceSpace, ColorSpace::sRGB);
        };
        // Auto 在 GPU 失败后重试时，工作副本可能已释放；原始输入仍由 session 持有。
        if (reloadable && image.pixels.empty()) {
            const auto result = reload();
            if (result != ErrorCode::Success) return finish(WaveletDenoiseOutcome::ProcessingFailure, result);
        }
        if (image.width<=0 || image.height<=0 || image.pixels.size()!=static_cast<size_t>(image.width)*image.height)
            return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        if (reloadable && (immutableSource->width != image.width || immutableSource->height != image.height))
            return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        static_assert(sizeof(RGB)==sizeof(float)*3);
        cv::Mat rgb(image.height,image.width,CV_32FC3,image.pixels.data());
        if (!cv::checkRange(rgb)) return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        WaveletDenoiseAnalysisCache::Impl local;
        auto* state = &local;
        bool reused = false;
        // sourceKey 由调用方标识不可变输入；只保留小型分析模型，不缓存整图系数。
        if (analysis && !sourceKey.empty()) {
            reused = analysis->state && analysis->state->ready && analysis->state->key == sourceKey &&
                analysis->state->processingVersion == options.processingVersion &&
                analysis->state->width == image.width && analysis->state->height == image.height;
            if (!reused) {
                analysis->state = std::make_unique<WaveletDenoiseAnalysisCache::Impl>();
                analysis->state->key = sourceKey;
                analysis->state->processingVersion = options.processingVersion;
                analysis->state->width = image.width; analysis->state->height = image.height;
            }
            state = analysis->state.get();
        }
        if (!reused) {
            state->samples=flatSamples(rgb,state->estimate,options.processingVersion);
            std::vector<Sample> sourceSamples;
            const auto* noiseSamples=&state->samples;
            if (noiseSource && usesC5Denoise(options.processingVersion)) {
                // 原生样块拟合噪声；小图的平坦样块只负责 guide/band MAD，不承担拟合的 8 块门槛。
                // 最多读取 12x12 个 64x64 样块，不复制或滤波完整源图。
                cv::Mat source(noiseSource->height,noiseSource->width,CV_32FC3,
                    const_cast<RGB*>(noiseSource->pixels.data()));
                state->estimate={};
                sourceSamples=flatSamples(source,state->estimate,options.processingVersion,sourceSpace);
                noiseSamples=&sourceSamples;
            }
            state->fitSampleCount=static_cast<int>(noiseSamples->size());
            if (state->fitSampleCount>=8) {
                state->model=fitNoise(*noiseSamples);
                describeFit(*noiseSamples,state->model,state->estimate);
            }
        }
        const auto& samples = state->samples;
        if (diagnostics) {
            diagnostics->flatTiles=state->fitSampleCount;
            diagnostics->analysisReused=reused;
            diagnostics->estimate=state->estimate;
        }
        if (state->fitSampleCount<8 || samples.empty()) {
            state->ready=true;
            const auto& estimate=state->estimate;
            const auto outcome=estimate.rejectedSmall==estimate.candidateTiles ? WaveletDenoiseOutcome::SmallImage :
                estimate.rejectedLowNoise==estimate.candidateTiles ? WaveletDenoiseOutcome::LowNoise :
                WaveletDenoiseOutcome::InsufficientSamples;
            return finish(outcome, ErrorCode::Success);
        }
        auto& model = state->model;
        if (diagnostics) {
            diagnostics->estimate=state->estimate;
            for (int c=0;c<3;++c) { diagnostics->a[c]=model.a[c]; diagnostics->b[c]=model.b[c]; }
        }
        if (usesC5Denoise(options.processingVersion)) {
            const float strengthScale=eaw::noiseScale(model);
            if (strengthScale==0) {
                state->ready=true;
                return finish(WaveletDenoiseOutcome::LowNoise, ErrorCode::Success);
            }
            if (gpuMode != GpuMode::Off) {
                eaw::Analysis gpuAnalysis;
                bool analysisOk = state->eawReady;
                if (analysisOk) {
                    gpuAnalysis = state->eawAnalysis;
                } else {
                    analysisOk = eaw::analyzeGpu(rgb, model, samples, gpuAnalysis);
                }
                if (analysisOk) {
                    cv::Mat gpuFiltered;
                    if (eaw::filterGpu(rgb, model, gpuAnalysis, options, strengthScale, gpuFiltered)) {
                        if (!state->eawReady) {
                            state->eawAnalysis = gpuAnalysis;
                            state->eawReady = true;
                        }
                        if (diagnostics) diagnostics->coarseAnalysisReused = reused;
                        state->ready = true;
                        gpuFiltered.copyTo(rgb);
                        if (diagnostics) {
                            diagnostics->applied = true;
                            diagnostics->gpuUsed = true;
                        }
                        return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
                    }
                }
                if (gpuMode == GpuMode::Force) {
                    const auto outcome = lastGpuFilterOutcome();
                    const auto failure = outcome.failure != GpuFailureKind::None
                        ? outcome.failure
                        : GpuFailureKind::ProcessingError;
                    const auto fault = outcome.fault != GpuBackendFault::None
                        ? outcome.fault
                        : GpuBackendFault::FilterError;
                    lastGpuFilterOutcome() = {failure, fault, outcome.message};
                    const ErrorCode code = failure == GpuFailureKind::Unsupported
                        ? ErrorCode::Unsupported
                        : failure == GpuFailureKind::OutOfMemory
                            ? ErrorCode::OutOfMemory
                            : ErrorCode::ProcessingError;
                    return finish(WaveletDenoiseOutcome::GpuFailure, code);
                }
            }
            eaw::RetainedPyramid retained;
            if (!state->eawReady) {
                if (eaw::RetainedPyramid::fitsBudget(rgb.size())) {
                    retained.allocate(rgb.size());
                }
                state->eawAnalysis=eaw::analyze(rgb,model,samples,eaw::centerSize,retained.active ? &retained : nullptr);
                state->eawReady=true;
            }
            if (diagnostics) diagnostics->coarseAnalysisReused=reused;
            state->ready=true;
            const auto filtered=eaw::filter(rgb,model,state->eawAnalysis,options,strengthScale,eaw::centerSize,retained.active ? &retained : nullptr);
            // 输出完整生成后才替换输入，失败不留下部分接缝或丢失工作副本。
            filtered.copyTo(rgb);
            if (diagnostics) diagnostics->applied=true;
            return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
        }
        // OpenCV 4.12 在 ARM64 上关闭手写 SIMD 分支；逐位回归覆盖这两个 opponent 变换。
        // x86/ARM32 保留整图调度，避免移动向量主段与标量尾部造成 Legacy 舍入变化。
#if defined(__aarch64__) || defined(_M_ARM64) || defined(_M_ARM64EC)
        const bool tiledLegacy = reloadable;
#else
        constexpr bool tiledLegacy = false;
#endif
        cv::Mat transformed;
        if (tiledLegacy) {
            transformed=rgb;
            for (int y=0;y<rgb.rows;y+=64) {
                auto band=rgb.rowRange(y,std::min(rgb.rows,y+64));
                const auto normalized=normalize(band,model);
                transformOpponent(normalized,band,opponent());
            }
        } else {
            const cv::Mat normalized=normalize(rgb,model);
            transformOpponent(normalized,transformed,opponent());
        }
        if (!reused) calibrateBands(model,transformed,samples);
        state->ready=true;
        const bool needLumaCoarse=options.processingVersion!=ProcessingVersion::Legacy && options.luma>0;
        const bool needChromaCoarse=options.chroma>0 && options.coarse>0;
        if (diagnostics && (needLumaCoarse || needChromaCoarse))
            diagnostics->coarseAnalysisReused=(!needLumaCoarse || state->lumaCoarseReady) &&
                (!needChromaCoarse || state->coarseReady);
        if (needLumaCoarse && !state->lumaCoarseReady) {
            calibrateLumaCoarseBands(model,transformed,samples);
            state->lumaCoarseReady=true;
        }
        if (needChromaCoarse) {
            if (!state->coarseReady) {
                calibrateCoarseBands(model,transformed,samples);
                state->coarseReady=true;
            }
        }
        std::atomic<bool> gpuUsed{false};
        try {
            if (tiledLegacy) {
                filterWorking(transformed,*immutableSource,sourceSpace,model,options,gpuMode,gpuUsed);
                restoreWorking(transformed,*immutableSource,sourceSpace,model,options.processingVersion);
            } else {
                auto filtered=filter(transformed,model,options,gpuMode,gpuUsed);
                transformed.release();
                restore(rgb,std::move(filtered),model,options.processingVersion);
            }
        } catch (const WaveletGpuFailure& failure) {
            if (reloadable) { transformed.release(); rgb.release(); image={}; }
            lastGpuFilterOutcome() = {failure.failure, failure.fault, failure.message};
            const ErrorCode code = failure.failure == GpuFailureKind::Unsupported
                ? ErrorCode::Unsupported
                : failure.failure == GpuFailureKind::OutOfMemory
                    ? ErrorCode::OutOfMemory
                    : ErrorCode::ProcessingError;
            return finish(WaveletDenoiseOutcome::GpuFailure, code);
        }
        if (diagnostics) {
            diagnostics->applied=true;
            diagnostics->gpuUsed=gpuUsed.load(std::memory_order_relaxed);
        }
        return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
    } catch (const ProcessingCancelled&) {
        // 取消不是处理失败：在 bad_alloc/cv/std::exception 通用捕获之前单独放行，
        // 让上层的 ProcessingCancelled→CANCELLED 链路原样生效（含 Legacy 之外的所有版本）。
        throw;
    } catch (const std::bad_alloc&) {
        if (options.processingVersion==ProcessingVersion::Legacy) throw;
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::OutOfMemory);
    } catch (const cv::Exception& error) {
        if (options.processingVersion==ProcessingVersion::Legacy) throw;
        return finish(WaveletDenoiseOutcome::ProcessingFailure,
            error.code==cv::Error::StsNoMem ? ErrorCode::OutOfMemory : ErrorCode::ProcessingError);
    } catch (const std::exception&) {
        if (options.processingVersion==ProcessingVersion::Legacy) throw;
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::ProcessingError);
    }
#else
    (void)image;
    (void)gpuMode;
    (void)analysis;
    (void)noiseSource;
    (void)sourceKey;
    (void)immutableSource;
    (void)sourceSpace;
    return finish(WaveletDenoiseOutcome::UnsupportedBuild, ErrorCode::InvalidFormat);
#endif
}

ErrorCode prepareWaveletRoiAnalysis(
    int canvasWidth,
    int canvasHeight,
    double workScale,
    const WaveletDenoiseOptions& options,
    const std::string& analysisKey,
    const WaveletLinearSrgbRectLoader& loadNativeLinearSrgbRect,
    WaveletDenoiseAnalysisCache& analysis,
    WaveletDenoiseDiagnostics* diagnostics) {
    if (diagnostics) *diagnostics = {};
    auto finish = [&](WaveletDenoiseOutcome outcome, ErrorCode code) {
        if (diagnostics) diagnostics->outcome = outcome;
        return code;
    };
    if (!validWaveletDenoiseOptions(options)) {
        return finish(WaveletDenoiseOutcome::InvalidOptions, ErrorCode::InvalidFormat);
    }
    if (!options.active()) {
        return finish(options.enabled ? WaveletDenoiseOutcome::ZeroStrength : WaveletDenoiseOutcome::Disabled,
            ErrorCode::Success);
    }
    if (canvasWidth <= 0 || canvasHeight <= 0 || !std::isfinite(workScale) || workScale <= 0.0 || workScale > 1.0 ||
        !loadNativeLinearSrgbRect) {
        return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
    }
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    try {
        const bool scaled = workScale < 0.999;
        const int workWidth = scaled
            ? std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasWidth) * workScale)))
            : canvasWidth;
        const int workHeight = scaled
            ? std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasHeight) * workScale)))
            : canvasHeight;
        const bool c5 = usesC5Denoise(options.processingVersion);
        const bool needChromaCoarse = !c5 && options.chroma > 0.0f && options.coarse > 0.0f;
        const bool baseMatches = analysis.state && analysis.state->ready && !analysisKey.empty() &&
            analysis.state->key == analysisKey &&
            analysis.state->processingVersion == options.processingVersion &&
            analysis.state->width == workWidth && analysis.state->height == workHeight;
        const bool reused = baseMatches &&
            (c5 ? (analysis.state->fitSampleCount < 8 || analysis.state->samples.empty() ||
                   eaw::noiseScale(analysis.state->model) == 0.0f || analysis.state->eawReady)
                : (analysis.state->fitSampleCount < 8 || analysis.state->samples.empty() ||
                   !needChromaCoarse || analysis.state->coarseReady));
        if (reused) {
            if (diagnostics) {
                diagnostics->flatTiles = analysis.state->fitSampleCount;
                diagnostics->analysisReused = true;
                diagnostics->coarseAnalysisReused = c5 || !needChromaCoarse || analysis.state->coarseReady;
                diagnostics->estimate = analysis.state->estimate;
                for (int c = 0; c < 3; ++c) {
                    diagnostics->a[c] = analysis.state->model.a[c];
                    diagnostics->b[c] = analysis.state->model.b[c];
                }
            }
            return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
        }

        auto next = std::make_unique<WaveletDenoiseAnalysisCache::Impl>();
        next->key = analysisKey;
        next->processingVersion = options.processingVersion;
        next->width = workWidth;
        next->height = workHeight;

        std::vector<Sample> nativeSamples;
        for (int y : positions(canvasHeight)) {
            for (int x : positions(canvasWidth)) {
                checkProcessingCancellation();
                ++next->estimate.candidateTiles;
                const int pw = std::min(64, canvasWidth - x);
                const int ph = std::min(64, canvasHeight - y);
                if (pw < 64 || ph < 64) {
                    ++next->estimate.rejectedSmall;
                    continue;
                }
                ImageData patchImg;
                const ErrorCode ec = loadNativeLinearSrgbRect(x, y, x + 64, y + 64, patchImg);
                if (ec != ErrorCode::Success) {
                    return finish(WaveletDenoiseOutcome::ProcessingFailure, ec);
                }
                if (patchImg.width != 64 || patchImg.height != 64 || patchImg.pixels.size() != 4096u) {
                    return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
                }
                cv::Mat patchMat(64, 64, CV_32FC3, patchImg.pixels.data());
                if (!cv::checkRange(patchMat)) {
                    return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
                }
                Sample sample{};
                if (evaluateFlatPatch64(patchMat, x, y, next->estimate, sample)) {
                    nativeSamples.push_back(sample);
                }
            }
        }
        finalizeFlatSamples(nativeSamples, next->estimate, options.processingVersion);
        next->fitSampleCount = static_cast<int>(nativeSamples.size());

        if (next->fitSampleCount >= 8) {
            next->model = fitNoise(nativeSamples);
            describeFit(nativeSamples, next->model, next->estimate);
        }

        if (next->fitSampleCount < 8 || nativeSamples.empty() || workWidth < 64 || workHeight < 64) {
            if (workWidth < 64 || workHeight < 64) {
                next->samples.clear();
            } else {
                next->samples = std::move(nativeSamples);
            }
            next->ready = true;
            const auto& est = next->estimate;
            const auto outcome = (workWidth < 64 || workHeight < 64 || est.rejectedSmall == est.candidateTiles)
                ? WaveletDenoiseOutcome::SmallImage
                : (est.rejectedLowNoise == est.candidateTiles
                    ? WaveletDenoiseOutcome::LowNoise
                    : WaveletDenoiseOutcome::InsufficientSamples);
            if (diagnostics) {
                diagnostics->flatTiles = next->fitSampleCount;
                diagnostics->estimate = next->estimate;
            }
            analysis.state = std::move(next);
            return finish(outcome, ErrorCode::Success);
        }

        std::vector<Sample> workSamples;
        workSamples.reserve(nativeSamples.size());
        for (const auto& s : nativeSamples) {
            Sample ws = s;
            if (scaled) {
                ws.x = std::clamp(static_cast<int>(std::lround((s.x + 32.0) * workScale)) - 32, 0, workWidth - 64);
                ws.y = std::clamp(static_cast<int>(std::lround((s.y + 32.0) * workScale)) - 32, 0, workHeight - 64);
            }
            workSamples.push_back(ws);
        }
        next->samples = std::move(workSamples);

        auto loadWorkLinearSrgbRect = [&](int wx0, int wy0, int wx1, int wy1, ImageData& outImg) -> ErrorCode {
            if (!scaled) {
                return loadNativeLinearSrgbRect(wx0, wy0, wx1, wy1, outImg);
            }
            const int nx0 = std::clamp(static_cast<int>(std::floor(static_cast<double>(wx0) / workScale)), 0, canvasWidth - 1);
            const int ny0 = std::clamp(static_cast<int>(std::floor(static_cast<double>(wy0) / workScale)), 0, canvasHeight - 1);
            const int nx1 = std::clamp(static_cast<int>(std::ceil(static_cast<double>(wx1) / workScale)), nx0 + 1, canvasWidth);
            const int ny1 = std::clamp(static_cast<int>(std::ceil(static_cast<double>(wy1) / workScale)), ny0 + 1, canvasHeight);
            ImageData nativeSub;
            const ErrorCode ec = loadNativeLinearSrgbRect(nx0, ny0, nx1, ny1, nativeSub);
            if (ec != ErrorCode::Success) return ec;
            const int dstW = wx1 - wx0;
            const int dstH = wy1 - wy0;
            if (nativeSub.width <= 0 || nativeSub.height <= 0 || dstW <= 0 || dstH <= 0) {
                return ErrorCode::ProcessingError;
            }
            outImg = ImageData(dstW, dstH);
            cv::Mat srcMat(nativeSub.height, nativeSub.width, CV_32FC3, nativeSub.pixels.data());
            cv::Mat dstMat(dstH, dstW, CV_32FC3, outImg.pixels.data());
            cv::resize(srcMat, dstMat, dstMat.size(), 0.0, 0.0, cv::INTER_LINEAR);
            return ErrorCode::Success;
        };

        if (c5) {
            const float strengthScale = eaw::noiseScale(next->model);
            if (strengthScale == 0.0f) {
                next->ready = true;
                if (diagnostics) {
                    diagnostics->flatTiles = next->fitSampleCount;
                    diagnostics->estimate = next->estimate;
                    for (int c = 0; c < 3; ++c) {
                        diagnostics->a[c] = next->model.a[c];
                        diagnostics->b[c] = next->model.b[c];
                    }
                }
                analysis.state = std::move(next);
                return finish(WaveletDenoiseOutcome::LowNoise, ErrorCode::Success);
            }

            const cv::Size workSize(workWidth, workHeight);
            const auto patches = eaw::selectedPatchRects(next->samples);
            const int patchCount = static_cast<int>(patches.size());
            std::vector<cv::Rect> patchRegions(patches.size());
            std::vector<ImageData> patchWindows(patches.size());
            std::vector<cv::Vec3f> guides;
            guides.reserve(patches.size());
            for (int i = 0; i < patchCount; ++i) {
                checkProcessingCancellation();
                patchRegions[static_cast<size_t>(i)] = eaw::expanded(patches[static_cast<size_t>(i)], eaw::support, workSize);
                const auto& reg = patchRegions[static_cast<size_t>(i)];
                auto& win = patchWindows[static_cast<size_t>(i)];
                const ErrorCode ec = loadWorkLinearSrgbRect(reg.x, reg.y, reg.x + reg.width, reg.y + reg.height, win);
                if (ec != ErrorCode::Success) {
                    return finish(WaveletDenoiseOutcome::ProcessingFailure, ec);
                }
                cv::Mat winMat(win.height, win.width, CV_32FC3, win.pixels.data());
                if (!cv::checkRange(winMat)) {
                    return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
                }
                const cv::Rect localPatch = eaw::localRect(patches[static_cast<size_t>(i)], reg);
                cv::Mat oppPatch, smooth;
                cv::transform(normalize(winMat(localPatch), next->model), oppPatch, opponent());
                cv::GaussianBlur(oppPatch, smooth, {}, 3);
                guides.push_back(eaw::patchSigma(oppPatch - smooth));
            }
            next->eawAnalysis.guideSigma = eaw::medianSigma(guides);

            std::array<std::vector<cv::Vec3f>, eaw::depth> patchSigmas;
            for (auto& band : patchSigmas) band.resize(patches.size());
            runParallelTiles(patchCount, 8, [&](int idx) {
                const size_t i = static_cast<size_t>(idx);
                auto& win = patchWindows[i];
                cv::Mat winMat(win.height, win.width, CV_32FC3, win.pixels.data());
                const cv::Rect localWanted = eaw::localRect(patches[i], patchRegions[i]);
                eaw::StagesScratch scratch;
                (void)eaw::stages(winMat, next->model, next->eawAnalysis.guideSigma, localWanted,
                    [&](int scale, const cv::Mat& detail) {
                        patchSigmas[static_cast<size_t>(scale)][i] = eaw::patchSigma(detail);
                    }, /*innerParallel=*/false, &scratch);
            });
            patchWindows.clear();
            patchWindows.shrink_to_fit();
            for (int scale = 0; scale < eaw::depth; ++scale) {
                next->eawAnalysis.sigma[static_cast<size_t>(scale)] =
                    eaw::medianSigma(patchSigmas[static_cast<size_t>(scale)]);
            }

            std::vector<cv::Rect> energyRects;
            const uint64_t totalWorkPixels = static_cast<uint64_t>(workWidth) * static_cast<uint64_t>(workHeight);
            if (totalWorkPixels <= 4ULL * 1024ULL * 1024ULL) {
                energyRects = eaw::centers(workSize, eaw::centerSize);
            } else {
                const int tileW = std::min(384, workWidth);
                const int tileH = std::min(384, workHeight);
                const int gridCols = std::min(4, std::max(1, (workWidth + tileW - 1) / tileW));
                const int gridRows = std::min(4, std::max(1, (workHeight + tileH - 1) / tileH));
                for (int ry = 0; ry < gridRows; ++ry) {
                    const int ey = gridRows == 1 ? 0
                        : static_cast<int>(std::lround(double(ry) * double(workHeight - tileH) / double(gridRows - 1)));
                    for (int rx = 0; rx < gridCols; ++rx) {
                        const int ex = gridCols == 1 ? 0
                            : static_cast<int>(std::lround(double(rx) * double(workWidth - tileW) / double(gridCols - 1)));
                        energyRects.emplace_back(ex, ey, tileW, tileH);
                    }
                }
            }

            std::vector<cv::Rect> energyRegions(energyRects.size());
            std::vector<ImageData> energyWindows(energyRects.size());
            uint64_t sampledPixels = 0;
            for (size_t t = 0; t < energyRects.size(); ++t) {
                checkProcessingCancellation();
                sampledPixels += static_cast<uint64_t>(energyRects[t].width) * static_cast<uint64_t>(energyRects[t].height);
                energyRegions[t] = eaw::expanded(energyRects[t], eaw::support, workSize);
                const auto& reg = energyRegions[t];
                const ErrorCode ec = loadWorkLinearSrgbRect(reg.x, reg.y, reg.x + reg.width, reg.y + reg.height, energyWindows[t]);
                if (ec != ErrorCode::Success) {
                    return finish(WaveletDenoiseOutcome::ProcessingFailure, ec);
                }
                cv::Mat winMat(energyWindows[t].height, energyWindows[t].width, CV_32FC3, energyWindows[t].pixels.data());
                if (!cv::checkRange(winMat)) {
                    return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
                }
            }

            std::vector<std::array<cv::Vec3d, eaw::depth>> tileEnergies(energyRects.size());
            runParallelTiles(static_cast<int>(energyRects.size()), 8, [&](int tileIdx) {
                const size_t t = static_cast<size_t>(tileIdx);
                cv::Mat winMat(energyWindows[t].height, energyWindows[t].width, CV_32FC3, energyWindows[t].pixels.data());
                const cv::Rect localCenter = eaw::localRect(energyRects[t], energyRegions[t]);
                eaw::StagesScratch scratch;
                (void)eaw::stages(winMat, next->model, next->eawAnalysis.guideSigma, localCenter,
                    [&](int scale, const cv::Mat& detail) {
                        double energySum[3]{0.0, 0.0, 0.0};
                        for (int y = 0; y < detail.rows; ++y) {
                            double rowE[3]{};
                            sony2fuji::eaw_hwy::sumEnergy(detail.ptr<float>(y), static_cast<size_t>(detail.cols), rowE);
                            energySum[0] += rowE[0];
                            energySum[1] += rowE[1];
                            energySum[2] += rowE[2];
                        }
                        for (int c = 0; c < 3; ++c) {
                            tileEnergies[t][static_cast<size_t>(scale)][c] = energySum[c];
                        }
                    }, /*innerParallel=*/false, &scratch);
            });
            for (size_t t = 0; t < energyRects.size(); ++t) {
                for (int scale = 0; scale < eaw::depth; ++scale) {
                    next->eawAnalysis.energy[static_cast<size_t>(scale)] += tileEnergies[t][static_cast<size_t>(scale)];
                }
            }
            const double normDenom = static_cast<double>(std::max<uint64_t>(1, sampledPixels));
            for (int scale = 0; scale < eaw::depth; ++scale) {
                next->eawAnalysis.energy[static_cast<size_t>(scale)] /= normDenom;
            }
            next->eawReady = true;
        } else {
            const int fineCount = std::min(24, static_cast<int>(next->samples.size()));
            std::vector<ImageData> finePatches(static_cast<size_t>(fineCount));
            for (int i = 0; i < fineCount; ++i) {
                checkProcessingCancellation();
                const auto& sample = next->samples[fineCount == 1 ? 0
                    : static_cast<size_t>(double(i) * (next->samples.size() - 1) / (fineCount - 1))];
                const ErrorCode ec = loadWorkLinearSrgbRect(sample.x, sample.y, sample.x + 64, sample.y + 64,
                    finePatches[static_cast<size_t>(i)]);
                if (ec != ErrorCode::Success) {
                    return finish(WaveletDenoiseOutcome::ProcessingFailure, ec);
                }
            }
            std::array<std::array<std::array<std::vector<float>, 3>, levels>, 3> measurements;
            for (auto& channel : measurements)
                for (auto& scale : channel)
                    for (auto& direction : scale)
                        direction.resize(static_cast<size_t>(fineCount));
            runParallelTiles(fineCount, 4, [&](int i) {
                auto& pImg = finePatches[static_cast<size_t>(i)];
                cv::Mat pRgb(64, 64, CV_32FC3, pImg.pixels.data());
                cv::Mat pNorm, pOpp, patch;
                normalizeInto(pRgb, next->model, pNorm, false);
                transformOpponent(pNorm, pOpp, opponent());
                cv::copyMakeBorder(pOpp, patch, halo, halo, halo, halo, cv::BORDER_REFLECT_101);
                for (int c = 0; c < 3; ++c) {
                    cv::Mat plane;
                    cv::extractChannel(patch, plane, c);
                    StationaryWavelet transform(plane);
                    for (int scale = 0; scale < levels; ++scale) {
                        for (int direction = 0; direction < 3; ++direction) {
                            const auto band = transform.band(scale, direction);
                            std::vector<float> values;
                            values.reserve(4096);
                            for (int y = halo; y < halo + 64; ++y)
                                for (int x = halo; x < halo + 64; ++x)
                                    values.push_back(band.at<float>(y, x));
                            measurements[c][scale][direction][static_cast<size_t>(i)] = mad(std::move(values));
                        }
                    }
                }
            });
            for (int c = 0; c < 3; ++c)
                for (int scale = 0; scale < levels; ++scale)
                    for (int direction = 0; direction < 3; ++direction)
                        next->model.sigma[c][scale][direction] =
                            std::max(1e-6f, quantile(std::move(measurements[c][scale][direction])));
            finePatches.clear();

            if (needChromaCoarse) {
                constexpr int extraLevels = coarseLevels - levels;
                using CoarseCoefficients = std::array<std::array<std::array<std::vector<float>, 3>, extraLevels>, 2>;
                CoarseCoefficients coarseMeasurements;
                std::array<std::array<std::vector<float>, 3>, extraLevels> sharedNoise;
                const int coarseCount = std::min(16, static_cast<int>(next->samples.size()));
                for (auto& channel : coarseMeasurements)
                    for (auto& scale : channel)
                        for (auto& direction : scale)
                            direction.resize(static_cast<size_t>(coarseCount));
                for (auto& scale : sharedNoise)
                    for (auto& direction : scale)
                        direction.resize(static_cast<size_t>(coarseCount));
                const int cWidth = std::min(128, workWidth / 64 * 64);
                const int cHeight = std::min(128, workHeight / 64 * 64);
                struct CoarseWindow {
                    int bx0 = 0, by0 = 0, x = 0, y = 0;
                    ImageData img;
                };
                std::vector<CoarseWindow> coarseWindows(static_cast<size_t>(coarseCount));
                const int planeW = cWidth + 2 * coarseHalo;
                const int planeH = cHeight + 2 * coarseHalo;
                for (int i = 0; i < coarseCount; ++i) {
                    checkProcessingCancellation();
                    const auto& sample = next->samples[coarseCount == 1 ? 0
                        : static_cast<size_t>(double(i) * (next->samples.size() - 1) / (coarseCount - 1))];
                    const int x = std::clamp(sample.x + 32 - cWidth / 2, 0, workWidth - cWidth);
                    const int y = std::clamp(sample.y + 32 - cHeight / 2, 0, workHeight - cHeight);
                    int minX = workWidth - 1, maxX = 0, minY = workHeight - 1, maxY = 0;
                    for (int px = 0; px < planeW; ++px) {
                        const int sx = cv::borderInterpolate(x - coarseHalo + px, workWidth, cv::BORDER_REFLECT_101);
                        minX = std::min(minX, sx);
                        maxX = std::max(maxX, sx);
                    }
                    for (int py = 0; py < planeH; ++py) {
                        const int sy = cv::borderInterpolate(y - coarseHalo + py, workHeight, cv::BORDER_REFLECT_101);
                        minY = std::min(minY, sy);
                        maxY = std::max(maxY, sy);
                    }
                    auto& cw = coarseWindows[static_cast<size_t>(i)];
                    cw.bx0 = minX;
                    cw.by0 = minY;
                    cw.x = x;
                    cw.y = y;
                    const ErrorCode ec = loadWorkLinearSrgbRect(minX, minY, maxX + 1, maxY + 1, cw.img);
                    if (ec != ErrorCode::Success) {
                        return finish(WaveletDenoiseOutcome::ProcessingFailure, ec);
                    }
                }
                runParallelTiles(coarseCount, 4, [&](int i) {
                    auto& cw = coarseWindows[static_cast<size_t>(i)];
                    cv::Mat subRgb(cw.img.height, cw.img.width, CV_32FC3, cw.img.pixels.data());
                    cv::Mat subNorm, subOpp;
                    normalizeInto(subRgb, next->model, subNorm, false);
                    transformOpponent(subNorm, subOpp, opponent());
                    std::vector<int> cols(static_cast<size_t>(planeW));
                    for (int px = 0; px < planeW; ++px) {
                        cols[static_cast<size_t>(px)] =
                            cv::borderInterpolate(cw.x - coarseHalo + px, workWidth, cv::BORDER_REFLECT_101) - cw.bx0;
                    }
                    CoarseCoefficients coefficients;
                    for (int c = 1; c < 3; ++c) {
                        cv::Mat plane(planeH, planeW, CV_32F);
                        for (int py = 0; py < planeH; ++py) {
                            const int sy = cv::borderInterpolate(cw.y - coarseHalo + py, workHeight, cv::BORDER_REFLECT_101) - cw.by0;
                            const auto* srcRow = subOpp.ptr<cv::Vec3f>(sy);
                            auto* dstRow = plane.ptr<float>(py);
                            for (int px = 0; px < planeW; ++px) {
                                dstRow[px] = srcRow[cols[static_cast<size_t>(px)]][c];
                            }
                        }
                        StationaryWavelet transform(plane, coarseLevels);
                        for (int scale = 0; scale < extraLevels; ++scale) {
                            for (int direction = 0; direction < 3; ++direction) {
                                const auto band = transform.band(scale, direction);
                                std::vector<float> values;
                                values.reserve(static_cast<size_t>(cWidth) * static_cast<size_t>(cHeight));
                                for (int py = coarseHalo; py < coarseHalo + cHeight; ++py)
                                    for (int px = coarseHalo; px < coarseHalo + cWidth; ++px)
                                        values.push_back(band.at<float>(py, px));
                                coarseMeasurements[c - 1][scale][direction][static_cast<size_t>(i)] = mad(values);
                                coefficients[c - 1][scale][direction] = std::move(values);
                            }
                        }
                    }
                    for (int scale = 0; scale < extraLevels; ++scale) {
                        for (int direction = 0; direction < 3; ++direction) {
                            const auto& u = coefficients[0][scale][direction];
                            const auto& v = coefficients[1][scale][direction];
                            double su = 0, sv = 0, suu = 0, svv = 0, suv = 0;
                            for (size_t j = 0; j < u.size(); ++j) {
                                su += u[j]; sv += v[j]; suu += double(u[j]) * u[j];
                                svv += double(v[j]) * v[j]; suv += double(u[j]) * v[j];
                            }
                            const double n = static_cast<double>(u.size());
                            const double vu = (suu - su * su / n) / (n - 1.0);
                            const double vv = (svv - sv * sv / n) / (n - 1.0);
                            const double covariance = (suv - su * sv / n) / (n - 1.0);
                            const double variance = 0.5 * (vu + vv - std::hypot(vu - vv, 2.0 * covariance));
                            sharedNoise[scale][direction][static_cast<size_t>(i)] =
                                static_cast<float>(std::sqrt(std::max(0.0, variance)));
                        }
                    }
                });
                for (int c = 1; c < 3; ++c) {
                    for (int scale = 0; scale < extraLevels; ++scale) {
                        for (int direction = 0; direction < 3; ++direction) {
                            const float anchor = next->model.sigma[c][0][direction];
                            const float correlation = std::clamp(anchor / next->model.sigma[c][1][direction], 1.f, 2.f);
                            const float limit = std::max(
                                anchor * correlation / std::sqrt(static_cast<float>(1 << (extraLevels - scale))),
                                quantile(sharedNoise[scale][direction]));
                            next->model.coarseSigma[c - 1][scale][direction] = std::max(1e-6f,
                                std::min(limit, quantile(std::move(coarseMeasurements[c - 1][scale][direction]))));
                        }
                    }
                }
                next->coarseReady = true;
            }
        }

        next->ready = true;
        if (diagnostics) {
            diagnostics->flatTiles = next->fitSampleCount;
            diagnostics->estimate = next->estimate;
            for (int c = 0; c < 3; ++c) {
                diagnostics->a[c] = next->model.a[c];
                diagnostics->b[c] = next->model.b[c];
            }
        }
        analysis.state = std::move(next);
        return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::OutOfMemory);
    } catch (const cv::Exception& error) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure,
            error.code == cv::Error::StsNoMem ? ErrorCode::OutOfMemory : ErrorCode::ProcessingError);
    } catch (const std::exception&) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::ProcessingError);
    }
#else
    (void)analysisKey;
    (void)analysis;
    return finish(WaveletDenoiseOutcome::UnsupportedBuild, ErrorCode::InvalidFormat);
#endif
}

ErrorCode applyWaveletDenoiseRoi(
    ImageData& image,
    const WaveletDenoiseOptions& options,
    const WaveletDenoiseAnalysisCache& analysis,
    WaveletDenoiseDiagnostics* diagnostics,
    GpuMode gpuMode) {
    if (diagnostics) *diagnostics = {};
    auto finish = [&](WaveletDenoiseOutcome outcome, ErrorCode code) {
        if (diagnostics) diagnostics->outcome = outcome;
        return code;
    };
    if (!validWaveletDenoiseOptions(options)) {
        return finish(WaveletDenoiseOutcome::InvalidOptions, ErrorCode::InvalidFormat);
    }
    if (!options.active()) {
        return finish(options.enabled ? WaveletDenoiseOutcome::ZeroStrength : WaveletDenoiseOutcome::Disabled,
            ErrorCode::Success);
    }
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    try {
        if (image.width <= 0 || image.height <= 0 ||
            image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height) ||
            !analysis.state || !analysis.state->ready ||
            analysis.state->processingVersion != options.processingVersion) {
            return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        }
        const auto& state = *analysis.state;
        cv::Mat rgb(image.height, image.width, CV_32FC3, image.pixels.data());
        if (!cv::checkRange(rgb)) {
            return finish(WaveletDenoiseOutcome::InvalidImage, ErrorCode::InvalidFormat);
        }
        if (diagnostics) {
            diagnostics->flatTiles = state.fitSampleCount;
            diagnostics->analysisReused = true;
            diagnostics->coarseAnalysisReused = true;
            diagnostics->estimate = state.estimate;
            for (int c = 0; c < 3; ++c) {
                diagnostics->a[c] = state.model.a[c];
                diagnostics->b[c] = state.model.b[c];
            }
        }
        if (state.fitSampleCount < 8 || state.samples.empty()) {
            const auto& est = state.estimate;
            const auto outcome = (state.samples.empty() && state.fitSampleCount >= 8) || est.rejectedSmall == est.candidateTiles
                ? WaveletDenoiseOutcome::SmallImage
                : (est.rejectedLowNoise == est.candidateTiles
                    ? WaveletDenoiseOutcome::LowNoise
                    : WaveletDenoiseOutcome::InsufficientSamples);
            return finish(outcome, ErrorCode::Success);
        }

        if (usesC5Denoise(options.processingVersion)) {
            const float strengthScale = eaw::noiseScale(state.model);
            if (strengthScale == 0.0f) {
                return finish(WaveletDenoiseOutcome::LowNoise, ErrorCode::Success);
            }
            if (!state.eawReady) {
                return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::ProcessingError);
            }
            if (gpuMode != GpuMode::Off) {
                cv::Mat gpuFiltered;
                if (eaw::filterGpu(rgb, state.model, state.eawAnalysis, options, strengthScale, gpuFiltered)) {
                    gpuFiltered.copyTo(rgb);
                    if (diagnostics) {
                        diagnostics->applied = true;
                        diagnostics->gpuUsed = true;
                    }
                    return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
                }
                if (gpuMode == GpuMode::Force) {
                    const auto outcome = lastGpuFilterOutcome();
                    const auto failure = outcome.failure != GpuFailureKind::None
                        ? outcome.failure
                        : GpuFailureKind::ProcessingError;
                    const auto fault = outcome.fault != GpuBackendFault::None
                        ? outcome.fault
                        : GpuBackendFault::FilterError;
                    lastGpuFilterOutcome() = {failure, fault, outcome.message};
                    const ErrorCode code = failure == GpuFailureKind::Unsupported
                        ? ErrorCode::Unsupported
                        : failure == GpuFailureKind::OutOfMemory
                            ? ErrorCode::OutOfMemory
                            : ErrorCode::ProcessingError;
                    return finish(WaveletDenoiseOutcome::GpuFailure, code);
                }
            }
            const auto filtered = eaw::filter(rgb, state.model, state.eawAnalysis, options, strengthScale,
                eaw::centerSize, nullptr);
            filtered.copyTo(rgb);
            if (diagnostics) diagnostics->applied = true;
            return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
        }

        if (options.chroma > 0.0f && options.coarse > 0.0f && !state.coarseReady) {
            return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::ProcessingError);
        }
        cv::Mat transformed;
        const cv::Mat normalized = normalize(rgb, state.model);
        transformOpponent(normalized, transformed, opponent());
        std::atomic<bool> gpuUsed{false};
        try {
            auto filtered = filter(transformed, state.model, options, gpuMode, gpuUsed);
            transformed.release();
            restore(rgb, std::move(filtered), state.model, options.processingVersion);
        } catch (const WaveletGpuFailure& failure) {
            lastGpuFilterOutcome() = {failure.failure, failure.fault, failure.message};
            const ErrorCode code = failure.failure == GpuFailureKind::Unsupported
                ? ErrorCode::Unsupported
                : failure.failure == GpuFailureKind::OutOfMemory
                    ? ErrorCode::OutOfMemory
                    : ErrorCode::ProcessingError;
            return finish(WaveletDenoiseOutcome::GpuFailure, code);
        }
        if (diagnostics) {
            diagnostics->applied = true;
            diagnostics->gpuUsed = gpuUsed.load(std::memory_order_relaxed);
        }
        return finish(WaveletDenoiseOutcome::Applied, ErrorCode::Success);
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::OutOfMemory);
    } catch (const cv::Exception& error) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure,
            error.code == cv::Error::StsNoMem ? ErrorCode::OutOfMemory : ErrorCode::ProcessingError);
    } catch (const std::exception&) {
        return finish(WaveletDenoiseOutcome::ProcessingFailure, ErrorCode::ProcessingError);
    }
#else
    (void)image;
    (void)analysis;
    (void)gpuMode;
    return finish(WaveletDenoiseOutcome::UnsupportedBuild, ErrorCode::InvalidFormat);
#endif
}
}
