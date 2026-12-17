#include "sony2fuji/raw_processor.h"
#include "raw_processor_roi.h"
#include "raw_demosaic_quality.h"
#include "raw_processor_dual.h"
#include "capture_sharpening.h"
#include "dual_demosaic_weight.h"
#include "raw_focal_length.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/dcp_compiler.h"
#include "preview_exposure.h"
#include "photo_rendering.h"
#include "quantize_dither.h"
#include "white_balance.h"
#include "file_path.h"
#include "atomic_output_transaction.h"
#include "parallel_pixels.h"
#include "cpu_executor.h"
#include <libraw/libraw.h>
#include "x3f_processor.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <csetjmp>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <cstring>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <array>
#include <limits>
#include <new>
#include <optional>
#include <system_error>
#include <unordered_map>
#include <spng.h>
#include <jpeglib.h>
#include <jerror.h>
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#else
#include <lcms2.h>
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOGDI
#define NOGDI
#endif
#include <windows.h>
#undef RGB
#undef near
#undef far
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef SONY2FUJI_ENABLE_DNGSDK
#include <dng_host.h>
#endif

#include "rendered_dng.h"

namespace sony2fuji {

namespace {
// Private LibRaw option used by the Sony DefaultCrop backport in patch-libraw.cmake.
constexpr unsigned kLegacySonyCrop = 1u << 31;

bool validBayerDemosaic(BayerDemosaicMethod method) {
    return method == BayerDemosaicMethod::Legacy || method == BayerDemosaicMethod::VNG ||
        method == BayerDemosaicMethod::DHT || method == BayerDemosaicMethod::AAHD ||
        method == BayerDemosaicMethod::DualAAHDVNG;
}

ErrorCode decodeError(int ret) {
    if (ret == LIBRAW_FILE_UNSUPPORTED) return ErrorCode::InvalidFormat;
    if (ret == LIBRAW_IO_ERROR) return ErrorCode::FileNotFound;
    if (ret == LIBRAW_UNSUFFICIENT_MEMORY || ret == LIBRAW_MEMPOOL_OVERFLOW) return ErrorCode::OutOfMemory;
    return ErrorCode::ProcessingError;
}

class RawCancellationScope {
    LibRaw& raw_;
    ProcessingCancellation cancellation_ = processingCancellation;
    static int progress(void* context, LibRaw_progress, int, int) {
        return static_cast<ProcessingCancellation*>(context)->cancelled() ? 1 : 0;
    }
public:
    explicit RawCancellationScope(LibRaw& raw) : raw_(raw) {
        cancellation_.check();
        raw_.set_progress_handler(progress, &cancellation_);
    }
    ~RawCancellationScope() { raw_.set_progress_handler(nullptr, nullptr); }
};

float sampleCameraCorrection(const std::vector<RGB>& pixels, int width, int height, int channel, float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || x < -1e-4f || y < -1e-4f ||
        x > width - 1 + 1e-4f || y > height - 1 + 1e-4f) return 0;
    x = std::clamp(x, 0.f, float(width - 1)); y = std::clamp(y, 0.f, float(height - 1));
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
    auto at = [&](int col, int row) {
        const auto& value = pixels[size_t(row) * width + col];
        return channel == 0 ? value.r : channel == 1 ? value.g : value.b;
    };
    const float dx = x - x0, dy = y - y0;
    return ((1-dx)*at(x0,y0) + dx*at(x1,y0))*(1-dy) + ((1-dx)*at(x0,y1) + dx*at(x1,y1))*dy;
}

class BayerOverrideScope {
public:
    BayerOverrideScope(LibRaw& raw, const RAWBayerSource& source, const RAWBayerOverride* replacement)
        : raw_(raw) {
        if (!replacement) return;
        const float blend = std::clamp(replacement->blend, 0.0f, 1.0f);
        if (blend <= 0.0f) return;
        original_ = raw.imgdata.rawdata.raw_image;
        pitch_ = raw.imgdata.sizes.raw_pitch / sizeof(uint16_t);
        left_ = raw.imgdata.sizes.left_margin; top_ = raw.imgdata.sizes.top_margin;
        width_ = source.width; height_ = source.height;
        backup_.resize(size_t(width_) * height_);
        for (int y = 0; y < height_; ++y)
            std::copy_n(original_ + (size_t(y) + top_) * pitch_ + left_, width_, backup_.data() + size_t(y) * width_);
        for (int y = 0; y < height_; ++y) for (int x = 0; x < width_; ++x) {
            const int ch = source.isXTrans()
                ? int(source.xtransPattern[(y % 6) * 6 + (x % 6)])
                : source.pattern[(y % 2) * 2 + (x % 2)];
            const float black = source.black[ch];
            const float range = source.white - black;
            auto& pixel = original_[(size_t(y) + top_) * pitch_ + left_ + x];
            float value = std::clamp(replacement->normalizedMosaic[size_t(y) * width_ + x], 0.f, 1.f);
            if (blend < 1.0f) {
                const float signal = (pixel - black) / range;
                if (replacement->protectSensorHighlights) {
                    if (signal >= .9f) continue;
                    const float t = std::clamp((signal - .6f) / .3f, 0.f, 1.f);
                    value += t * t * (3.f - 2.f * t) * (signal - value);
                }
                value = signal + blend * (value - signal);
            } else if (replacement->protectSensorHighlights) {
                // 在白平衡和 LibRaw 高光混合前渐退，保留接近饱和的原始传感器值。
                const float signal = (pixel - black) / range;
                if (signal >= .9f) continue;
                const float t = std::clamp((signal - .6f) / .3f, 0.f, 1.f);
                value += t * t * (3.f - 2.f * t) * (signal - value);
            }
            pixel = uint16_t(std::lround(value * range + black));
        }
    }
    ~BayerOverrideScope() {
        // LibRaw 的致命错误可能自行 recycle，此时原地址已失效。
        if (!original_ || raw_.imgdata.rawdata.raw_image != original_) return;
        for (int y = 0; y < height_; ++y)
            std::copy_n(backup_.data() + size_t(y) * width_, width_, original_ + (size_t(y) + top_) * pitch_ + left_);
    }
private:
    LibRaw& raw_;
    uint16_t* original_ = nullptr;
    size_t pitch_ = 0;
    int left_ = 0, top_ = 0, width_ = 0, height_ = 0;
    std::vector<uint16_t> backup_;
};

thread_local detail::DualDemosaicTrace* tlsDualTrace = nullptr;

// 一次 dcraw_process 的 v4 双去马赛克任务（RAWProcessor 填输入，插值回调填输出）。
struct DualDemosaicRun {
    // ROI 解码前的整幅参数预估：跑完 VNG、估计参数就返回，图像留着 VNG 结果（调用方丢弃）。
    bool paramsOnly = false;
    // params 已给定：同一照片、同一白平衡请求先前在整幅 VNG 结果上估计的参数。
    bool haveParams = false;
    // 解码覆盖整幅有效区域；只有整幅解码可以自己估计参数。
    bool fullFrame = true;
    dual_demosaic::NoiseParams params;
    bool ran = false, estimated = false, blended = false;
    dual_demosaic::BlendStats stats;
};

void copyPixels(uint16_t (*target)[4], const uint16_t (*source)[4], size_t pixels) {
    CpuExecutor::parallelForRanges(pixels, size_t(1) << 18, [&](size_t first, size_t last) {
        std::memcpy(target + first, source + first, (last - first) * sizeof(*source));
    });
}

void swapPixels(uint16_t (*a)[4], uint16_t (*b)[4], size_t pixels) {
    CpuExecutor::parallelForRanges(pixels, size_t(1) << 18, [&](size_t first, size_t last) {
        uint16_t* left = a[0] + first * 4;
        std::swap_ranges(left, left + (last - first) * 4, b[0] + first * 4);
    });
}

// LibRaw 0.22 的 interpolate_bayer_cb 接管 dcraw_process 的 Bayer 插值；双去马赛克装在这里，不改 LibRaw 源码。
// VNG、AAHD 仍是打过 RawLab 并行补丁的 LibRaw 实现；本类只负责保存插值前数据、跑两次插值、按权重混合。
// 高光混合、色彩矩阵、镜头校正与捕获锐化都在之后对混合结果照常进行。
class RawLabLibRaw final : public LibRaw {
public:
    // 只在这次 dcraw_process 期间装上；nullptr 恢复 LibRaw 自己的分派。
    void setDualDemosaic(DualDemosaicRun* run) {
        dual_ = run;
        callbacks.interpolate_bayer_cb = run ? &RawLabLibRaw::interpolateBayer : nullptr;
    }

private:
    static void interpolateBayer(void* context) {
        auto* self = static_cast<RawLabLibRaw*>(static_cast<LibRaw*>(context));
        // dcraw_process 只把 LibRaw 异常与 bad_alloc 当作可恢复的失败（释放图像并返回错误码），
        // 其余异常在这里换成对应的 LibRaw 异常，取消后不会留下半混合的图像。
        try {
            self->dualInterpolate();
        } catch (const ProcessingCancelled&) {
            throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const LibRaw_exceptions&) {
            throw;
        } catch (...) {
            throw LIBRAW_EXCEPTION_DECODE_RAW;
        }
    }

    void reportProgress(int step, int steps) {
        if (callbacks.progress_cb &&
            callbacks.progress_cb(callbacks.progresscb_data, LIBRAW_PROGRESS_INTERPOLATE, step, steps) != 0)
            throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
    }

    void dualInterpolate() {
        auto& run = *dual_;
        const auto& idata = imgdata.idata;
        // 与 dcraw_process 给 user_qual 12 的分派一致：多于三色或排列异常的 Bayer 在那里走 VNG，这里也一样。
        int realColors = idata.colors, badBayer = 0;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 8; ++c) {
                realColors = std::max(COLOR(r, c) + 1, realColors);
                badBayer += FC(r, c) == FC(r + 1, c);
                badBayer += FC(r, c) == FC(r, c + 1);
            }
        if (idata.colors > 3 || realColors > 3 || badBayer) {
            vng_interpolate();
            return;
        }
        run.ran = true;
        const int width = imgdata.sizes.width, height = imgdata.sizes.height;
        const size_t pixels = size_t(width) * size_t(height);
        // 权重用的亮度与 process() 相同的单位：rgb_cam × 1/(65535·绿通道白平衡)。
        dual_demosaic::CameraView view;
        view.width = width;
        view.height = height;
        const float green = imgdata.color.pre_mul[1];
        const bool validUnits = std::isfinite(green) && green > 0;
        for (int d = 0; d < 3; ++d)
            for (int c = 0; c < 3; ++c)
                view.toRgb[d][c] = validUnits ? imgdata.color.rgb_cam[d][c] / (65535.f * green) : 0.f;
        auto* trace = tlsDualTrace;
        const auto phase = [&](detail::DualDemosaicTrace::Phase step) {
            if (trace && trace->beforePhase) trace->beforePhase(step);
        };
        detail::DualDemosaicTrace::Decode record;
        if (trace) {
            const auto& crop = imgdata.params.cropbox;
            const bool cropped = (~crop[2]) && (~crop[3]);
            record.left = cropped ? int(crop[0]) : 0;
            record.top = cropped ? int(crop[1]) : 0;
            record.width = width;
            record.height = height;
            record.fullFrame = run.fullFrame;
            record.paramsOnly = run.paramsOnly;
        }
        const auto estimate = [&]() {
            run.params = validUnits ? dual_demosaic::estimateNoiseParams(view) : dual_demosaic::NoiseParams{};
            run.estimated = true;
        };

        if (run.paramsOnly) {
            phase(detail::DualDemosaicTrace::Phase::Vng);
            vng_interpolate();
            view.pixels = imgdata.image;
            estimate();
            if (trace) {
                record.estimated = true;
                record.params = run.params;
                trace->decodes.push_back(std::move(record));
            }
            return;
        }
        // 额外内存：一份插值前图像（8 字节/像素），之后存 VNG 结果；混合只多用一个条带的浮点平面。
        std::unique_ptr<uint16_t[][4]> other(new uint16_t[pixels][4]);
        copyPixels(other.get(), imgdata.image, pixels);
        phase(detail::DualDemosaicTrace::Phase::Vng);
        vng_interpolate();
        view.pixels = imgdata.image;
        if (!run.haveParams) {
            // ROI 窗口不能自己估计：整幅参数必须由调用方先求好（applyCameraAIHighlightProtectionROI 的预估）。
            if (!run.fullFrame) throw LIBRAW_EXCEPTION_DECODE_RAW;
            estimate();
        }
        swapPixels(imgdata.image, other.get(), pixels);
        phase(detail::DualDemosaicTrace::Phase::Aahd);
        aahd_interpolate();
        view.pixels = other.get();
        phase(detail::DualDemosaicTrace::Phase::Blend);
        dual_demosaic::WeightRowSink sink;
        if (trace && trace->keepPixels) {
            record.weights.resize(pixels);
            sink = [&](int y, const float* weights) {
                std::copy(weights, weights + width, record.weights.begin() + ptrdiff_t(size_t(y) * size_t(width)));
            };
        }
        dual_demosaic::blend(view, imgdata.image, run.params, dual_demosaic::kDefaultBandRows,
            [this](int band, int bands) { reportProgress(band, bands); }, &run.stats, sink);
        run.blended = true;
        if (trace) {
            record.estimated = run.estimated;
            record.blended = true;
            record.params = run.params;
            if (trace->keepPixels) {
                record.camera.resize(pixels * 3);
                for (size_t i = 0; i < pixels; ++i)
                    for (int c = 0; c < 3; ++c) record.camera[i * 3 + size_t(c)] = imgdata.image[i][c];
            }
            trace->decodes.push_back(std::move(record));
        }
    }

    DualDemosaicRun* dual_ = nullptr;
};

class DualDemosaicScope {
public:
    DualDemosaicScope(RawLabLibRaw& raw, DualDemosaicRun* run) : raw_(raw) { raw_.setDualDemosaic(run); }
    ~DualDemosaicScope() { raw_.setDualDemosaic(nullptr); }
    DualDemosaicScope(const DualDemosaicScope&) = delete;
    DualDemosaicScope& operator=(const DualDemosaicScope&) = delete;

private:
    RawLabLibRaw& raw_;
};

// 双去马赛克噪声参数的缓存键：同一照片里决定插值前数据的 dcraw 请求（白平衡方式、手动倍率、FBDD 档位）。
struct DualNoiseKey {
    int cameraWb = 0, autoWb = 0, fbdd = 0;
    std::array<float, 4> userMul{};
    bool operator==(const DualNoiseKey& other) const {
        return cameraWb == other.cameraWb && autoWb == other.autoWb && fbdd == other.fbdd &&
            std::memcmp(userMul.data(), other.userMul.data(), sizeof(userMul)) == 0;
    }
};

// 捕获锐化的过曝保护按传感器真实饱和判定：rawdata 中未减黑电平、未乘白平衡的 CFA 样本
// 达到 maximum − 0.5% ×（maximum − 该样本的黑电平）即视为饱和。maximum 是 LibRaw 映射到满幅的白电平
// rawdata.color.maximum（adjust_maximum_thr = 0，不按数据下调）。CFA 只有这一个白电平：DNG 的 WhiteLevel 已并入
// maximum，各通道的 dng_whitelevel 只用于 LinearRaw；linear_max 是“高光线性上限”（Sony 为 15360；Nikon 由 LibRaw
// 按 maximum/1.07 估出），不是饱和点。0.5% 的余量覆盖饱和样本落在 maximum 之下的格式：索尼有损压缩 ARW 把
// 饱和解成曲线码 16372（14 位、黑电平 512 时阈值约 16304）；饱和点比余量更低的机型不在此列（本地样本 Canon R7
// ISO 100 红通道停在 16283），留给按文件检测饱和平台的后续工作。黑电平与 LibRaw 减黑时一致：black + cblack[颜色]
// + cblack[6 + (row % cblack[4]) * cblack[5] + col % cblack[5]]（有图案时），颜色按 unpack 时的 CFA 排列
// （rawdata.iparams；dcraw_process 之后 idata.filters 已被改写）。
// 像素与原始样本按 raw2image 的映射对应：(row + top_margin, col + left_margin)。一个像素的 3×3 邻域内
// 任一样本饱和就记为过曝：Bayer 与 X-Trans 的任意 3×3 窗口都包含三种颜色，去马赛克重建该像素至少用到这些样本；
// 之后在锐化阶段再外扩 3 像素。亮但未饱和的颜色（LibRaw 高光混合门槛以上）照常锐化。
class SensorSaturation {
public:
    explicit SensorSaturation(const libraw_data_t& data)
        : color_(data.rawdata.color), cfa_(data.rawdata.iparams), white_(data.rawdata.color.maximum),
          patternRows_(color_.cblack[4]), patternCols_(color_.cblack[5]) {
        if (!patternRows_ || !patternCols_) patternRows_ = patternCols_ = 0;
        if (uint64_t(patternRows_) * patternCols_ > LIBRAW_CBLACK_SIZE - 6) return;
        int64_t minBlack = *std::min_element(color_.cblack, color_.cblack + 4);
        if (patternRows_)
            minBlack += *std::min_element(color_.cblack + 6, color_.cblack + 6 + patternRows_ * patternCols_);
        minBlack += color_.black;
        valid_ = white_ > 0 && (cfa_.filters > 1000 || cfa_.filters == 9);
        // 黑电平最低时阈值最低：低于它的样本直接跳过。
        lowest_ = (199 * white_ + minBlack + 199) / 200;
    }
    bool valid() const { return valid_; }
    // sample ≥ maximum − (maximum − black) / 200，整数比较避免舍入。
    bool operator()(uint16_t sample, int row, int col) const {
        if (sample < lowest_) return false;
        const int color = cfa_.filters == 9 ? cfa_.xtrans[row % 6][col % 6]
                                            : int(cfa_.filters >> ((((row << 1) & 14) | (col & 1)) << 1) & 3);
        int64_t black = int64_t(color_.black) + color_.cblack[color];
        if (patternRows_) black += color_.cblack[6 + (row % patternRows_) * patternCols_ + col % patternCols_];
        return 200 * int64_t(sample) + white_ - black >= 200 * white_;
    }
private:
    const libraw_colordata_t& color_;
    const libraw_iparams_t& cfa_;
    int64_t white_;
    unsigned patternRows_, patternCols_;
    int64_t lowest_ = 0;
    bool valid_ = false;
};

bool buildSensorClipMask(const libraw_data_t& data, int width, int height, CaptureClipMask& mask) {
    const auto& sizes = data.sizes;
    const uint16_t* raw = data.rawdata.raw_image;
    const SensorSaturation saturated(data);
    if (!raw || !saturated.valid() || width <= 0 || height <= 0 || sizes.raw_pitch % sizeof(uint16_t) ||
        sizes.raw_pitch / sizeof(uint16_t) < sizes.raw_width ||
        uint64_t(sizes.left_margin) + uint64_t(width) > sizes.raw_width ||
        uint64_t(sizes.top_margin) + uint64_t(height) > sizes.raw_height)
        return false;
    const size_t pitch = sizes.raw_pitch / sizeof(uint16_t);
    mask.reset(width, height);
    auto* target = &mask;
    CpuExecutor::parallelForRanges(size_t(height), 16, [&](size_t first, size_t last) {
        for (size_t y = first; y < last; ++y) {
            for (int dy = -1; dy <= 1; ++dy) {
                const long row = long(y) + dy;
                if (row < 0 || row >= height) continue;
                const uint16_t* samples = raw + (size_t(row) + sizes.top_margin) * pitch + sizes.left_margin;
                for (int x = 0; x < width; ++x) {
                    if (!saturated(samples[x], int(row), x)) continue;
                    for (int xx = std::max(0, x - 1); xx <= std::min(width - 1, x + 1); ++xx) target->set(xx, int(y));
                }
            }
        }
    });
    return true;
}

LensMetadata lensMetadata(const LibRaw& processor, bool sdkStage3 = false) {
    const auto& data = processor.imgdata;
    LensMetadata metadata;
    metadata.cameraMake = data.idata.make;
    metadata.cameraModel = data.idata.model;
    metadata.lensMake = data.lens.LensMake;
    metadata.lensModel = data.lens.Lens[0] ? data.lens.Lens : data.lens.makernotes.Lens;
    metadata.focalLength = data.other.focal_len;
    metadata.aperture = data.other.aperture;
    if (metadata.focalLength > 0 && data.lens.FocalLengthIn35mmFormat > 0)
        metadata.cropFactor = data.lens.FocalLengthIn35mmFormat / metadata.focalLength;
    // SDK Stage3 may contain a spatial correction; conservatively avoid stacking a profile.
    metadata.embeddedGeometry = sdkStage3;
    return metadata;
}

// 全画幅对角线 / 传感器对角线。只收尺寸明确的画幅；LIBRAW_FORMAT_MF、645、66 等
// 一类涵盖多种尺寸，按未知处理。
float libRawFormatCropFactor(unsigned format, unsigned makerIndex) noexcept {
    switch (format) {
    case LIBRAW_FORMAT_FF: return 1.0f;
    case LIBRAW_FORMAT_APSC: return makerIndex == LIBRAW_CAMERAMAKER_Canon ? 1.6f : 1.5f;
    case LIBRAW_FORMAT_APSH: return 1.3f;
    case LIBRAW_FORMAT_1INCH: return 2.7f;
    case LIBRAW_FORMAT_1div2p3INCH: return 5.6f;
    case LIBRAW_FORMAT_1div1p7INCH: return 4.6f;
    case LIBRAW_FORMAT_FT: return 2.0f;
    case LIBRAW_FORMAT_CROP645: return 0.79f;     // 44x33mm
    case LIBRAW_FORMAT_LeicaS: return 0.8f;       // 45x30mm
    case LIBRAW_FORMAT_SigmaAPSC: return 1.7f;    // 20.7x13.8mm
    case LIBRAW_FORMAT_SigmaMerrill: return 1.5f; // 24x16mm
    case LIBRAW_FORMAT_SigmaAPSH: return 1.35f;   // 26.7x17.9mm
    default: return 0.0f;
    }
}
}

float resolveRawFocalLength35mm(const libraw_data_t& data) noexcept {
    const auto usable = [](float v) { return std::isfinite(v) && v > 0.0f; };
    const float exif35mm = static_cast<float>(data.lens.FocalLengthIn35mmFormat);
    if (usable(exif35mm)) return exif35mm;
    if (usable(data.lens.makernotes.FocalLengthIn35mmFormat)) return data.lens.makernotes.FocalLengthIn35mmFormat;
    if (!usable(data.other.focal_len)) return 0.0f;
    const float crop = libRawFormatCropFactor(data.lens.makernotes.CameraFormat, data.idata.maker_index);
    return crop > 0.0f ? data.other.focal_len * crop : 0.0f;
}

#ifdef SONY2FUJI_ENABLE_DNGSDK
class BoundedDngHost final : public dng_host {
public:
    uint32 PerformAreaTaskThreads() override {
        return static_cast<uint32>(CpuExecutor::subBudget());
    }
};
#endif

void configureLibRawConcurrency() {
    static std::once_flag hookOnce;
    std::call_once(hookOnce, []() {
        rawlab_libraw_set_parallel_for(&CpuExecutor::parallelForC);
    });
    rawlab_libraw_set_max_threads(CpuExecutor::budget());
}

// ============================================================================
// RAWProcessor::Impl - pImpl pattern
// ============================================================================

class RAWProcessor::Impl {
public:
    explicit Impl(bool legacySonyCrop) : rawProcessor_(std::make_unique<RawLabLibRaw>()) {
        configureLibRawConcurrency();
        if (legacySonyCrop) rawProcessor_->imgdata.rawparams.options |= kLegacySonyCrop;
    }

    ErrorCode loadFile(const std::string& filepath, X3fMode mode = X3fMode::Legacy, bool inspectOnly = false) {
        RawCancellationScope cancellation(*rawProcessor_);
        invalidateState();
        if (filepath.empty()) return ErrorCode::FileNotFound;
        if (mode != X3fMode::Legacy && mode != X3fMode::Normal) return ErrorCode::InvalidFormat;

        filepath_ = filepath;
        auto& params = rawProcessor_->imgdata.params;
        params.use_camera_matrix = 3;
        params.use_camera_wb = 1;
        params.use_auto_wb = 0;
        params.half_size = 0;
        const bool metadataOnly = inspectOnly || (mode == X3fMode::Normal && hasX3fSignature(filepath));
        const int ret = openAndUnpack(true, false, !metadataOnly);
        if (ret != LIBRAW_SUCCESS) {
            std::cerr << "无法打开 RAW 文件: " << libraw_strerror(ret) << std::endl;
            invalidateState();
            if (ret == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
            return decodeError(ret);
        }

        sourceReady_ = true;
        identificationCameraWB_ = true;
        identificationAutoWB_ = false;
        snapshotCalibration();
        return ErrorCode::Success;
    }

    ErrorCode inspectFile(const std::string& filepath) {
        const auto status = loadFile(filepath, X3fMode::Legacy, true);
        if (status != ErrorCode::Success) return status;
        // Align getWidth/getHeight with unpacked active inset crop without decoding mosaic pixels.
        rawProcessor_->adjust_to_raw_inset_crop(3);
        snapshotCalibration();
        return ErrorCode::Success;
    }

    ErrorCode inspectCameraHDR(const std::string& filepath, int& width, int& height, uint64_t& sensorPixels) {
        const auto status = loadFile(filepath, X3fMode::Legacy, true);
        if (status != ErrorCode::Success) return status;
        auto& data = rawProcessor_->imgdata;
        const auto headerSizes = data.sizes;
        const auto rawSizes = data.rawdata.sizes;
        rawProcessor_->adjust_to_raw_inset_crop(3);
        const auto cropped = data.sizes;
        data.sizes = headerSizes;
        data.rawdata.sizes = rawSizes;
        const bool xTrans = data.idata.colors == 3 && data.idata.filters == 9;
        const auto* decoder = rawProcessor_->unpack_function_name();
        sensorPixels = uint64_t(data.sizes.raw_width) * data.sizes.raw_height;
        if ((!bayerSource_ && !xTrans) || !decoder ||
            std::strcmp(decoder, "jxl_dng_load_raw_placeholder()") == 0 ||
            fujiRotate_ || !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
            cropped.width < 2 || cropped.height < 2 || !sensorPixels || sensorPixels > 128000000 ||
            uint64_t(cropped.width) * cropped.height > sensorPixels)
            return ErrorCode::InvalidFormat;
        const bool transpose = (data.sizes.flip & 4) != 0;
        width = transpose ? cropped.height : cropped.width;
        height = transpose ? cropped.width : cropped.height;
        cameraHDRInspected_ = true;
        return ErrorCode::Success;
    }

    struct ProfileCompatibilitySnapshot {
        bool valid = false;
        CameraInputProfileError sourceError = CameraInputProfileError::UnsupportedSource;
        std::string canonicalModel;
    };

    static ProfileCompatibilitySnapshot buildProfileCompatibilitySnapshot(const libraw_data_t& data) {
        ProfileCompatibilitySnapshot snap;
        snap.valid = true;
        if (data.idata.colors != 3 || data.idata.filters == 0 || data.idata.is_foveon) {
            snap.sourceError = CameraInputProfileError::UnsupportedSource;
            return snap;
        }
        if (data.idata.dng_version) {
            // LibRaw exposes two individual calibrations. DNG 1.6 can carry a third.
            if (data.idata.dng_version >= 0x01060000) {
                snap.sourceError = CameraInputProfileError::DngVersionTooNew;
                return snap;
            }
            const auto& levels = data.color.dng_levels;
            // LibRaw copies these values from the IFD without its parsedfields bits.
            if (!std::all_of(levels.analogbalance, levels.analogbalance + 3, [](float value) { return value == 1; })) {
                snap.sourceError = CameraInputProfileError::NonIdentityDngCalibration;
                return snap;
            }
            for (const auto& color : data.color.dng_color) {
                bool empty = true, identity = true;
                for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
                    const float coefficient = color.calibration[row][col];
                    empty &= coefficient == 0;
                    identity &= coefficient == (row == col ? 1 : 0);
                }
                if (!empty && !identity) {
                    snap.sourceError = CameraInputProfileError::NonIdentityDngCalibration;
                    return snap;
                }
            }
        }
        snap.sourceError = CameraInputProfileError::None;
        snap.canonicalModel = data.idata.dng_version ? data.color.UniqueCameraModel
            : std::string(data.idata.normalized_make) + ' ' + data.idata.normalized_model;
        return snap;
    }

    static bool checkCameraProfileCompatibility(
        const ProfileCompatibilitySnapshot& snap,
        std::string_view profileModel,
        CameraInputProfileError& reason
    ) {
        if (!snap.valid) {
            reason = CameraInputProfileError::UnsupportedSource;
            return false;
        }
        if (snap.sourceError != CameraInputProfileError::None) {
            reason = snap.sourceError;
            return false;
        }
        if (!cameraProfileMatchesModel(snap.canonicalModel, profileModel)) {
            reason = CameraInputProfileError::CameraModelMismatch;
            return false;
        }
        reason = CameraInputProfileError::None;
        return true;
    }

    bool supportsHDRCameraProfile(const HDRCameraProfile& profile) const {
        if (!cameraHDRInspected_) return false;
        CameraInputProfileError unused = CameraInputProfileError::None;
        return checkCameraProfileCompatibility(profileSourceSnapshot_, profile.cameraModel, unused);
    }

    bool supportsCameraInputProfile(
        const CameraInputProfile& profile,
        CameraInputProfileError* reason
    ) const {
        CameraInputProfileError localReason = CameraInputProfileError::None;
        if (!sourceReady_ || sdkStage3_ || profile.calibrations.empty()) {
            localReason = CameraInputProfileError::UnsupportedSource;
            if (reason) *reason = localReason;
            return false;
        }
        const bool ok = checkCameraProfileCompatibility(
            profileSourceSnapshot_, profile.uniqueCameraModel, localReason);
        if (reason) *reason = localReason;
        return ok;
    }

    ErrorCode unpackInspectedCameraHDR() {
        if (!cameraHDRInspected_ || sourceUnpacked_) return ErrorCode::InvalidFormat;
        RawCancellationScope cancellation(*rawProcessor_);
        const int result = unpackPixels();
        if (result != LIBRAW_SUCCESS) {
            invalidateState();
            if (result == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
            return decodeError(result);
        }
        snapshotCalibration();
        return ErrorCode::Success;
    }

    ErrorCode process(const RAWProcessOptions& options, ImageData& output) {
        RawCancellationScope cancellationScope(*rawProcessor_);
        output = {};
        lastCaptureSharpening_ = {};
        lastCaptureSharpening_.requested = options.captureSharpening;
        lastDualDemosaic_ = {};
        lastDualDemosaic_.requested = options.bayerDemosaic == BayerDemosaicMethod::DualAAHDVNG;
        lastInputProfile_ = {};
        lastInputProfile_.requested = options.inputProfile != nullptr;
        if (filepath_.empty() || !sourceReady_) return ErrorCode::FileNotFound;
        if (options.rawNoiseReduction < 0 || options.rawNoiseReduction > 2 ||
            (options.rawNoiseReduction > 0 && !supportsNoiseReduction()))
            return ErrorCode::InvalidFormat;
        if (!validBayerDemosaic(options.bayerDemosaic)) return ErrorCode::InvalidFormat;
        if (options.outputBitsPerSample != 8 && options.outputBitsPerSample != 16)
            return ErrorCode::InvalidFormat;
        if (!std::isfinite(options.exposure) || !std::isfinite(options.brightness) ||
            options.brightness <= 0 || std::abs(options.exposure) > 20) return ErrorCode::InvalidFormat;
        if (options.x3fMode != X3fMode::Legacy && options.x3fMode != X3fMode::Normal) return ErrorCode::InvalidFormat;
        const auto* cameraProfile = options.hdrCameraProfile;
        if (cameraProfile && (!options.outputLinear || !supportsHDRCameraProfile(*cameraProfile)))
            return ErrorCode::InvalidFormat;
        const auto* inputProfile = options.inputProfile;
        if (inputProfile) {
            if (cameraProfile || options.processingVersion < 4 || !supportsCameraInputProfile(*inputProfile, nullptr))
                return ErrorCode::InvalidFormat;
        }
        displayReferred_ = false;
        lastError_.clear();
        const bool x3fSignature = options.x3fMode == X3fMode::Normal && hasX3fSignature(filepath_);
        if (inputProfile && x3fSignature) return ErrorCode::InvalidFormat;
        if (options.x3fMode == X3fMode::Normal && !x3fSignature &&
            (rawProcessor_->imgdata.idata.is_foveon || hasX3fExtension(filepath_))) {
            lastError_ = "The X3F source does not contain a valid FOVb header";
            return ErrorCode::InvalidFormat;
        }
        if (x3fSignature) {
            if (!x3fProcessor_) x3fProcessor_ = std::make_unique<X3fProcessor>();
            const auto result = x3fProcessor_->process(filepath_, cameraModel_, rawProcessor_->imgdata.sizes.flip, options, output);
            lastError_ = x3fProcessor_->error();
            if (result != ErrorCode::Success) return result;
            displayReferred_ = true;
            lastAppliedWbValid_ = false;
            baselineExposureEV_ = previewExposureEV_ = 0;
            outputSpace_ = options.outputLinear && options.outputAdobe ? ColorSpace::AdobeRGB :
                (options.outputLinear && options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
            lensReport_ = {};
            return ErrorCode::Success;
        }
        const bool customWB = options.useCustomWhiteBalance || options.useTemperatureWhiteBalance;
        const bool cameraWB = options.useCameraWhiteBalance && !customWB && !options.useAutoWhiteBalance;
        const bool autoWB = options.useAutoWhiteBalance && !customWB;
        float multipliers[4];
        std::copy_n(options.customWhiteBalance, 4, multipliers);
        if (options.useTemperatureWhiteBalance) {
            if (inputProfile) {
                if (!computeInputProfileWhiteBalance(*inputProfile, options.temperature, options.tint, multipliers))
                    return ErrorCode::InvalidFormat;
            } else if (rawProcessor_->imgdata.idata.colors == 1) {
                multipliers[0] = multipliers[1] = multipliers[2] = multipliers[3] = 1.0f;
            } else if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, multipliers,
                cameraProfile ? &cameraProfile->xyzToCamera : nullptr)) {
                return ErrorCode::InvalidFormat;
            }
        }
        const auto* replacement = options.bayerOverride;
        const bool overrideMetadataReady = bayerMetadataReady_ || cfaMetadataReady_;
        const auto& overrideMetadata = bayerMetadataReady_ ? bayerMetadata_ : cfaMetadata_;
        if (replacement && (!overrideMetadataReady || options.halfSize || options.rawNoiseReduction != 0 || autoWB ||
            !std::isfinite(replacement->blend) || replacement->blend < 0.0f || replacement->blend > 1.0f ||
            replacement->width != overrideMetadata.width || replacement->height != overrideMetadata.height ||
            replacement->normalizedMosaic.size() != size_t(overrideMetadata.width) * overrideMetadata.height ||
            (!replacement->cameraCorrection.empty() && replacement->cameraCorrection.size() != replacement->normalizedMosaic.size()) ||
            !std::all_of(replacement->normalizedMosaic.begin(), replacement->normalizedMosaic.end(), [](float x) { return std::isfinite(x); }) ||
            !std::all_of(replacement->cameraCorrection.begin(), replacement->cameraCorrection.end(), [](const RGB& p) {
                return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
            }))) return ErrorCode::InvalidFormat;

        // 捕获锐化（v4）：有 AI Bayer 替换（任何强度，包括 0）时 AI 输出就是细节阶段，不锐化；半尺寸代理只在
        // 白平衡拖动期间存在，松手后的整幅解码会锐化。LibRaw 只在没有 FBDD 降噪时真正走半尺寸，判定与之相同。
        const bool effectiveHalfSize = options.halfSize && options.rawNoiseReduction == 0;
        const bool sharpenSource = options.captureSharpening && !effectiveHalfSize && !replacement &&
            detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_);

        int width = 0, height = 0, channels = 0;
        float green = 0.0f;
        const ErrorCode runResult = runDcrawProcess(options, cameraWB, autoWB, customWB, multipliers,
            options.halfSize, options.rawNoiseReduction, replacement, cameraProfile,
            width, height, channels, green);
        if (runResult != ErrorCode::Success) return runResult;

        struct ImageGuard {
            LibRaw* raw;
            ~ImageGuard() { raw->free_image(); }
        } imageGuard{rawProcessor_.get()};
        reportDualDemosaic();
        // 非方形像素会在 LibRaw 末尾被拉伸，图像与原始样本不再一一对应，按范围外处理。
        CaptureClipMask clipMask;
        const bool sharpen = sharpenSource && channels == 3 &&
            width == rawProcessor_->imgdata.sizes.iwidth && height == rawProcessor_->imgdata.sizes.iheight &&
            buildSensorClipMask(rawProcessor_->imgdata, width, height, clipMask);
        lastCaptureSharpening_.eligible = sharpen;
        auto& data = rawProcessor_->imgdata;
        const float scale = 1.0f / (65535.0f * green);
        lastDemosaicMatrixValid_ = (channels == 3);
        if (lastDemosaicMatrixValid_) {
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    lastDemosaicRgbCam_[r][c] = data.color.rgb_cam[r][c];
                }
                lastDemosaicWbUsed_[r] = data.color.pre_mul[r] / green;
            }
        }
        lastCalibrationValid_ = lastDemosaicMatrixValid_ && whiteBalance_ && whiteBalance_->available();
        if (lastCalibrationValid_) {
            lastRgbCam_ = lastDemosaicRgbCam_;
            lastWbUsed_ = lastDemosaicWbUsed_;
        }

        float profileMatrix[3][4]{};
        const float (*cameraMatrix)[4] = data.color.rgb_cam;
        std::optional<ResolvedInputTransform> resolvedInput;
        if (cameraProfile) {
            for (int row = 0; row < 3; ++row)
                std::copy(cameraProfile->balancedToSrgb[row].begin(), cameraProfile->balancedToSrgb[row].end(), profileMatrix[row]);
            cameraMatrix = profileMatrix;
        } else if (inputProfile) {
            if (channels != 3 || !std::isfinite(data.color.pre_mul[0]) || !std::isfinite(data.color.pre_mul[2]) ||
                data.color.pre_mul[0] <= 0.0f || data.color.pre_mul[2] <= 0.0f) {
                return ErrorCode::InvalidFormat;
            }
            const std::array<double, 3> cameraNeutral{
                static_cast<double>(green) / static_cast<double>(data.color.pre_mul[0]),
                1.0,
                static_cast<double>(green) / static_cast<double>(data.color.pre_mul[2])};
            resolvedInput = resolveInputTransform(*inputProfile, cameraNeutral, options.inputProfileOptions);
            if (!resolvedInput) return ErrorCode::InvalidFormat;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 3; ++col) {
                    profileMatrix[row][col] = static_cast<float>(resolvedInput->cameraBalancedToLinearSrgb[row * 3 + col]);
                }
            }
            cameraMatrix = profileMatrix;
            lastInputProfile_.applied = true;
            lastInputProfile_.usedForwardMatrix = resolvedInput->usedForwardMatrix;
            lastInputProfile_.appliedHueSatMap = !resolvedInput->hueSatMap.entries.empty();
            lastInputProfile_.appliedLookTable = !resolvedInput->lookTable.entries.empty();
            lastInputProfile_.appliedToneCurve = resolvedInput->applyToneCurve;
            lastInputProfile_.resolvedTemperatureK = resolvedInput->temperatureK;
            lastInputProfile_.weight1 = resolvedInput->weight1;
        }
        snapshotLastAppliedColor(data, channels, green,
            cameraProfile != nullptr || resolvedInput.has_value() || replacement != nullptr);
        LensCorrectionTransform correction(options.lensDatabase, lensMetadata(*rawProcessor_, sdkStage3_),
            options.lensCorrection, width, height, channels);
        lensReport_ = correction.report();
        previewExposureEV_ = 0;
        baselineExposureEV_ = measureBaselineEV(width, height, channels, cameraMatrix, scale,
            correction, replacement, options, &previewExposureEV_);
        // User EV remains relative to a fixed per-file baseline, before the LUT.
        const float gain=std::exp2(baselineExposureEV_+options.exposure)*options.brightness;
        if (!std::isfinite(gain) || gain<=0) return ErrorCode::InvalidFormat;
        // 曝光锚点已在未锐化的数据上测得，开关不影响预览曝光；锐化在镜头几何与矩阵采样之前、传感器坐标上进行。
        if (sharpen) {
            float cameraToRgb[3][4]{};
            for (int dst = 0; dst < 3; ++dst)
                for (int c = 0; c < 3; ++c) cameraToRgb[dst][c] = cameraMatrix[dst][c] * scale;
            CaptureSharpeningStats stats;
            const ErrorCode sharpened = applyCaptureSharpening(data.image, width, height, channels, cameraToRgb,
                &clipMask, CaptureSharpeningParams{}, &stats);
            if (sharpened != ErrorCode::Success) return sharpened;
            lastCaptureSharpening_.applied = stats.applied;
            lastCaptureSharpening_.noiseTiles = stats.noiseTiles;
            lastCaptureSharpening_.clippedPixels = stats.clippedPixels;
            lastCaptureSharpening_.meanMask = stats.meanMask;
            clipMask = {};
        }

        const int flip = data.sizes.flip;
        output.width = (flip & 4) ? height : width;
        output.height = (flip & 4) ? width : height;
        output.pixels.resize(static_cast<size_t>(output.width)*output.height);
        ColorSpace target = options.outputAdobe ? ColorSpace::AdobeRGB :
            (options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
        const auto matrix = ColorConverter::getConversionMatrix(ColorSpace::sRGB, target);
        outputSpace_ = options.outputLinear ? target : ColorSpace::sRGB;
        const bool useNonLinearInput = resolvedInput.has_value() && resolvedInput->hasNonLinearStages();
        std::atomic<uint64_t> outOfProPhotoTotal{0};
        parallelRowRanges(output.height, output.width, [&](int firstRow, int lastRow) {
            std::vector<float> coordinates;
            if (correction.hasGeometry()) {
                coordinates.resize(static_cast<size_t>(output.width)*6);
            }
            uint64_t localOutOfProPhoto = 0;
            for (int y = firstRow; y < lastRow; ++y) {
                if (correction.hasGeometry()) {
                    if (flip & 4) correction.map((flip & 1) ? width-1-y : y, 0, 1, height, coordinates.data());
                    else correction.map(0, (flip & 2) ? height-1-y : y, width, 1, coordinates.data());
                }
                for (int x=0;x<output.width;++x) {
                    int row=y, col=x;
                    if (flip & 4) std::swap(row,col);
                    if (flip & 2) row=height-1-row;
                    if (flip & 1) col=width-1-col;
                    const int mappedIndex = (flip & 4) ? row : col;
                    const float* coordPtr = coordinates.empty() ? nullptr : coordinates.data() + mappedIndex * 6;
                    RGB rgb{};
                    if (useNonLinearInput) {
                        const RGB balancedCam = sampleBalancedCameraRGB(data, width, height, channels, scale,
                            correction, replacement, row, col, coordPtr);
                        rgb = resolvedInput->applyPixel(balancedCam, &localOutOfProPhoto);
                    } else {
                        rgb = sampleProcessedRGB(data, width, height, channels, cameraMatrix, scale,
                            correction, replacement, row, col, coordPtr);
                    }
                    rgb=RGB(rgb.r*gain,rgb.g*gain,rgb.b*gain);
                    RGB pixel = ColorConverter::applyMatrix(rgb,matrix);
                    if (!options.outputLinear) {
                        pixel = RGB(neutralDisplay(rgb.r),neutralDisplay(rgb.g),neutralDisplay(rgb.b));
                        if (options.outputBitsPerSample == 8) {
                            pixel.r=std::round(pixel.r*255)/255;
                            pixel.g=std::round(pixel.g*255)/255;
                            pixel.b=std::round(pixel.b*255)/255;
                        }
                    }
                    output.at(x,y)=pixel;
                }
            }
            if (localOutOfProPhoto > 0) {
                outOfProPhotoTotal.fetch_add(localOutOfProPhoto, std::memory_order_relaxed);
            }
        });
        lastInputProfile_.outOfProPhotoPixels = outOfProPhotoTotal.load(std::memory_order_relaxed);
        return ErrorCode::Success;
    }

    ErrorCode estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV) {
        RawCancellationScope cancellationScope(*rawProcessor_);
        outBaselineEV = 0.0f;
        if (filepath_.empty() || !sourceReady_) return ErrorCode::FileNotFound;
        if (options.rawNoiseReduction < 0 || options.rawNoiseReduction > 2 ||
            (options.rawNoiseReduction > 0 && !supportsNoiseReduction()))
            return ErrorCode::InvalidFormat;
        if (!validBayerDemosaic(options.bayerDemosaic)) return ErrorCode::InvalidFormat;
        if (options.x3fMode != X3fMode::Legacy && options.x3fMode != X3fMode::Normal) return ErrorCode::InvalidFormat;
        const bool x3fSignature = options.x3fMode == X3fMode::Normal && hasX3fSignature(filepath_);
        if (options.x3fMode == X3fMode::Normal && !x3fSignature &&
            (rawProcessor_->imgdata.idata.is_foveon || hasX3fExtension(filepath_))) {
            lastError_ = "The X3F source does not contain a valid FOVb header";
            return ErrorCode::InvalidFormat;
        }
        if (x3fSignature) {
            outBaselineEV = 0.0f;
            return ErrorCode::Success;
        }

        int width = 0, height = 0, channels = 0;
        float green = 0.0f;
        const float unusedMul[4]{};
        const ErrorCode runResult = runDcrawProcess(options, /*cameraWB=*/true, /*autoWB=*/false, /*customWB=*/false,
            unusedMul, /*halfSize=*/options.halfSize && bayerSource_ && options.rawNoiseReduction == 0, options.rawNoiseReduction,
            nullptr, nullptr, width, height, channels, green);
        if (runResult != ErrorCode::Success) return runResult;

        struct ImageGuard {
            LibRaw* raw;
            ~ImageGuard() { raw->free_image(); }
        } imageGuard{rawProcessor_.get()};
        const auto& data = rawProcessor_->imgdata;
        const float scale = 1.0f / (65535.0f * green);
        float profileMatrix[3][4]{};
        const float (*cameraMatrix)[4] = data.color.rgb_cam;
        if (options.inputProfile) {
            if (options.processingVersion < 4 || !supportsCameraInputProfile(*options.inputProfile, nullptr) ||
                channels != 3 || !std::isfinite(data.color.pre_mul[0]) || !std::isfinite(data.color.pre_mul[2]) ||
                data.color.pre_mul[0] <= 0.0f || data.color.pre_mul[2] <= 0.0f) {
                return ErrorCode::InvalidFormat;
            }
            const std::array<double, 3> cameraNeutral{
                static_cast<double>(green) / static_cast<double>(data.color.pre_mul[0]),
                1.0,
                static_cast<double>(green) / static_cast<double>(data.color.pre_mul[2])};
            const auto resolved = resolveInputTransform(*options.inputProfile, cameraNeutral, options.inputProfileOptions);
            if (!resolved) return ErrorCode::InvalidFormat;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 3; ++col) {
                    profileMatrix[row][col] = static_cast<float>(resolved->cameraBalancedToLinearSrgb[row * 3 + col]);
                }
            }
            cameraMatrix = profileMatrix;
        }
        LensCorrectionTransform correction(options.lensDatabase, lensMetadata(*rawProcessor_, sdkStage3_),
            options.lensCorrection, width, height, channels);
        float previewEV = 0.0f;
        outBaselineEV = measureBaselineEV(width, height, channels, cameraMatrix, scale,
            correction, nullptr, options, &previewEV);
        return ErrorCode::Success;
    }

    ErrorCode readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output) {
        output = {};
        if (!sourceReady_ || !bayerMetadataReady_ || options.useAutoWhiteBalance ||
            !rawProcessor_->imgdata.rawdata.raw_image) return ErrorCode::InvalidFormat;
        output = bayerMetadata_;
        if (options.useTemperatureWhiteBalance) {
            if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, output.whiteBalance.data())) {
                output = {}; return ErrorCode::InvalidFormat;
            }
        } else if (options.useCustomWhiteBalance) {
            std::copy_n(options.customWhiteBalance, 4, output.whiteBalance.begin());
        } else if (!options.useCameraWhiteBalance) {
            output.whiteBalance = bayerDaylightWB_;
        }
        if (output.whiteBalance[3] == 0) output.whiteBalance[3] = output.whiteBalance[1];
        if (!std::all_of(output.whiteBalance.begin(), output.whiteBalance.end(), [](float x) { return std::isfinite(x) && x > 0; })) {
            output = {}; return ErrorCode::InvalidFormat;
        }
        output.pixels.resize(size_t(output.width) * output.height);
        const auto& data = rawProcessor_->imgdata;
        const size_t pitch = data.sizes.raw_pitch / sizeof(uint16_t);
        for (int y = 0; y < output.height; ++y)
            std::copy_n(data.rawdata.raw_image + (size_t(y) + data.sizes.top_margin) * pitch + data.sizes.left_margin,
                        output.width, output.pixels.data() + size_t(y) * output.width);
        return ErrorCode::Success;
    }

    bool getBayerMetadata(RAWBayerSource& output) const {
        output = sourceReady_ && bayerMetadataReady_ ? bayerMetadata_ : RAWBayerSource{};
        return sourceReady_ && bayerMetadataReady_;
    }

    ErrorCode readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output) {
        if (bayerMetadataReady_) return readBayerSource(options, output);
        output = {};
        if (!sourceReady_ || !cfaMetadataReady_ || options.useAutoWhiteBalance ||
            !rawProcessor_->imgdata.rawdata.raw_image) return ErrorCode::InvalidFormat;
        output = cfaMetadata_;
        if (options.useTemperatureWhiteBalance) {
            if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, output.whiteBalance.data())) {
                output = {}; return ErrorCode::InvalidFormat;
            }
        } else if (options.useCustomWhiteBalance) {
            std::copy_n(options.customWhiteBalance, 4, output.whiteBalance.begin());
        } else if (!options.useCameraWhiteBalance) {
            output.whiteBalance = cfaDaylightWB_;
        }
        if (output.whiteBalance[3] == 0) output.whiteBalance[3] = output.whiteBalance[1];
        if (!std::all_of(output.whiteBalance.begin(), output.whiteBalance.end(), [](float x) { return std::isfinite(x) && x > 0; })) {
            output = {}; return ErrorCode::InvalidFormat;
        }
        output.pixels.resize(size_t(output.width) * output.height);
        const auto& data = rawProcessor_->imgdata;
        const size_t pitch = data.sizes.raw_pitch / sizeof(uint16_t);
        for (int y = 0; y < output.height; ++y)
            std::copy_n(data.rawdata.raw_image + (size_t(y) + data.sizes.top_margin) * pitch + data.sizes.left_margin,
                        output.width, output.pixels.data() + size_t(y) * output.width);
        return ErrorCode::Success;
    }

    bool getCfaMetadata(RAWBayerSource& output) const {
        if (sourceReady_ && bayerMetadataReady_) { output = bayerMetadata_; return true; }
        output = sourceReady_ && cfaMetadataReady_ ? cfaMetadata_ : RAWBayerSource{};
        return sourceReady_ && cfaMetadataReady_;
    }

    int getWidth() const {
        return sourceReady_ ? width_ : 0;
    }

    int getHeight() const {
        return sourceReady_ ? height_ : 0;
    }

    std::pair<int, int> getNativeOutputSize() const { return nativeOutputSize_; }

    std::string getCameraMake() const {
        return sourceReady_ ? cameraMake_ : std::string();
    }

    std::string getCameraModel() const {
        return sourceReady_ ? cameraModel_ : std::string();
    }

    ColorSpace getNativeColorSpace() const {
        return outputSpace_;
    }

    float getPreviewExposureEV() const { return previewExposureEV_; }
    float getBaselineExposureEV() const { return baselineExposureEV_; }
    float getMetadataExposureEV() const { return metadataExposureEV_; }
    float getFocalLength35mm() const {
        if (!sourceReady_ || !rawProcessor_) return 0.0f;
        return resolveRawFocalLength35mm(rawProcessor_->imgdata);
    }
    bool getAsShotWhiteBalance(float& temperature, float& tint) const {
        if (displayReferred_) return false;
        if (!whiteBalance_ || !whiteBalance_->available()) return false;
        temperature=whiteBalance_->asShot().temperature;
        tint=whiteBalance_->asShot().tint;
        return true;
    }

    bool getAsShotWhiteBalanceMultipliers(float multipliers[3]) const {
        if (displayReferred_ || !asShotWbValid_) return false;
        std::copy_n(asShotWbMul_.data(), 3, multipliers);
        return true;
    }

    bool computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3]) const {
        if (displayReferred_ || !whiteBalance_) return false;
        float mul[4]{};
        if (!whiteBalance_->multipliers(temperature, tint, mul)) return false;
        std::copy_n(mul, 3, multipliers);
        return true;
    }

    bool getLastAppliedWhiteBalanceMultipliers(float multipliers[3]) const {
        if (displayReferred_ || !lastAppliedWbValid_) return false;
        std::copy_n(lastAppliedWbMul_.data(), 3, multipliers);
        return true;
    }

    bool getCameraToSrgbMatrix(float matrix[3][3]) const {
        if (displayReferred_ || !cameraToSrgbValid_) return false;
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                matrix[row][col] = cameraToSrgb_[row][col];
        return true;
    }

    bool supportsNoiseReduction() const { return sourceReady_ && bayerSource_; }
    RawCfaKind getCfaKind() const { return sourceReady_ ? cfaKind_ : RawCfaKind::Unknown; }
    bool supportsCaptureSharpeningSource() const { return sourceReady_ && supportsCaptureSharpeningSource_; }
    bool supportsCameraHDRCaptureSharpening() const {
        return cameraHDRInspected_ && !sdkStage3_ &&
            detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_) &&
            rawProcessor_ && !rawProcessor_->is_floating_point();
    }
    bool supportsDualDemosaicSource() const { return sourceReady_ && supportsDualDemosaicSource_; }
    bool isDisplayReferred() const { return displayReferred_; }
    const std::string& getLastError() const { return lastError_; }
    LensCorrectionReport getLensCorrectionReport() const { return lensReport_; }
    RAWCaptureSharpeningReport getCaptureSharpeningReport() const { return lastCaptureSharpening_; }
    RAWDualDemosaicReport getDualDemosaicReport() const { return lastDualDemosaic_; }
    RAWInputProfileReport getInputProfileReport() const { return lastInputProfile_; }

    bool getCameraColorMatrix(float matrix[3][3]) const {
        if (!cameraColorMatrixValid_) return false;
        for (int row=0; row<3; ++row) for (int col=0; col<3; ++col)
            matrix[row][col] = cameraColorMatrix_[row][col];
        return true;
    }

    bool getLastRgbCam(float matrix[3][3]) const {
        if (!lastCalibrationValid_) return false;
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                matrix[row][col] = lastRgbCam_[row][col];
            }
        }
        return true;
    }

    bool getLastWbUsed(float multipliers[3]) const {
        if (!lastCalibrationValid_) return false;
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(lastWbUsed_[c]) || lastWbUsed_[c] <= 0.0f) return false;
            multipliers[c] = lastWbUsed_[c];
        }
        return true;
    }

    bool getWhiteBalanceCalibration(
        double first[3][3],
        double second[3][3],
        double& firstTemperature,
        double& secondTemperature
    ) const {
        if (!whiteBalance_ || !whiteBalance_->available()) return false;
        std::array<std::array<double, 3>, 3> f{}, s{};
        whiteBalance_->calibrationData(f, s, firstTemperature, secondTemperature);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                first[r][c] = f[r][c];
                second[r][c] = s[r][c];
            }
        }
        return true;
    }

    ErrorCode applyCameraAIHighlightProtectionROI(
        const RAWProcessOptions& options,
        ImageData& hdrOutput,
        const std::function<void(uint64_t)>& admitBytes,
        detail::BayerHighlightProtectionStats& outStats
    ) {
        outStats = {};
        if (!sourceReady_ || !sourceUnpacked_ || !bayerMetadataReady_ || fujiRotate_) {
            return ErrorCode::InvalidFormat;
        }
        const auto& rawData = rawProcessor_->imgdata;
        const uint16_t* rawImage = rawData.rawdata.raw_image;
        if (!rawImage) {
            return ErrorCode::InvalidFormat;
        }
        const int sensorW = width_;
        const int sensorH = height_;
        const int flip = rawData.sizes.flip;
        const int expectedOutW = (flip & 4) ? sensorH : sensorW;
        const int expectedOutH = (flip & 4) ? sensorW : sensorH;
        if (hdrOutput.width != expectedOutW || hdrOutput.height != expectedOutH ||
            hdrOutput.pixels.size() != size_t(expectedOutW) * size_t(expectedOutH)) {
            return ErrorCode::InvalidFormat;
        }

        const auto* cameraProfile = options.hdrCameraProfile;
        if (cameraProfile && (!options.outputLinear || !supportsHDRCameraProfile(*cameraProfile))) {
            return ErrorCode::InvalidFormat;
        }
        float profileMatrix[3][4]{};
        float rgbCamMatrix[3][4]{};
        const float (*cameraMatrix)[4] = nullptr;
        if (cameraProfile) {
            for (int r = 0; r < 3; ++r) {
                std::copy(cameraProfile->balancedToSrgb[r].begin(),
                          cameraProfile->balancedToSrgb[r].end(),
                          profileMatrix[r]);
            }
            cameraMatrix = profileMatrix;
        } else {
            if (!lastDemosaicMatrixValid_) return ErrorCode::InvalidFormat;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    rgbCamMatrix[r][c] = lastDemosaicRgbCam_[r][c];
                }
            }
            cameraMatrix = rgbCamMatrix;
        }
        const ColorSpace targetSpace = options.outputAdobe ? ColorSpace::AdobeRGB :
            (options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
        const auto targetMatrix = ColorConverter::getConversionMatrix(ColorSpace::sRGB, targetSpace);

        float matrixMaxRowSum = 0.0f;
        for (int r = 0; r < 3; ++r) {
            const float rowSum = std::abs(cameraMatrix[r][0]) + std::abs(cameraMatrix[r][1]) + std::abs(cameraMatrix[r][2]);
            matrixMaxRowSum = std::max(matrixMaxRowSum, rowSum);
        }

        const float gain = std::exp2(baselineExposureEV_ + options.exposure) * options.brightness;
        if (!std::isfinite(gain) || gain <= 0.0f) {
            return ErrorCode::InvalidFormat;
        }

        const float minBlack = *std::min_element(bayerMetadata_.black.begin(), bayerMetadata_.black.end());
        const float denom = std::max(1.0f, bayerMetadata_.white - minBlack);
        const float vigBound = (options.lensCorrection.active() && lensReport_.appliedVignetting) ? 4.0f : 1.0f;
        const float safetyScale = matrixMaxRowSum * 1.35f * vigBound * gain / denom;

        const size_t pitch = rawData.sizes.raw_pitch / sizeof(uint16_t);
        const int leftMargin = rawData.sizes.left_margin;
        const int topMargin = rawData.sizes.top_margin;

        constexpr int kBlock = 128;
        const int blockCols = (sensorW + kBlock - 1) / kBlock;
        const int blockRows = (sensorH + kBlock - 1) / kBlock;
        outStats.totalBlocks = size_t(blockCols) * size_t(blockRows);
        std::vector<uint8_t> active(outStats.totalBlocks, 0);

        auto mapOriented = [&](int sy, int sx, int& ox, int& oy) {
            oy = (flip & 2) ? (sensorH - 1 - sy) : sy;
            ox = (flip & 1) ? (sensorW - 1 - sx) : sx;
            if (flip & 4) std::swap(oy, ox);
        };

        CpuExecutor::parallelForRanges(static_cast<size_t>(blockRows), 1, [&](size_t firstBy, size_t lastBy) {
            for (size_t by = firstBy; by < lastBy; ++by) {
                const int y0 = int(by) * kBlock;
                const int y1 = std::min(sensorH, y0 + kBlock);
                const int scanY0 = std::max(0, y0 - 8);
                const int scanY1 = std::min(sensorH, y1 + 8);
                for (int bx = 0; bx < blockCols; ++bx) {
                    const int x0 = bx * kBlock;
                    const int x1 = std::min(sensorW, x0 + kBlock);
                    const int scanX0 = std::max(0, x0 - 8);
                    const int scanX1 = std::min(sensorW, x1 + 8);
                    bool hit = false;
                    for (int sy = scanY0; sy < scanY1 && !hit; ++sy) {
                        const uint16_t* rawRow = rawImage + (size_t(sy) + topMargin) * pitch + leftMargin;
                        const int rowPatBase = (sy % 2) * 2;
                        for (int sx = scanX0; sx < scanX1; ++sx) {
                            const int pat = bayerMetadata_.pattern[rowPatBase + (sx % 2)];
                            const int ch3 = (pat == 3) ? 1 : pat;
                            const float bound = std::max(0.0f, float(rawRow[sx]) - bayerMetadata_.black[pat]) *
                                lastDemosaicWbUsed_[ch3] * safetyScale;
                            if (bound > 0.5f) {
                                hit = true;
                                break;
                            }
                        }
                    }
                    if (!hit) {
                        for (int sy = y0; sy < y1 && !hit; ++sy) {
                            for (int sx = x0; sx < x1; ++sx) {
                                int ox = 0, oy = 0;
                                mapOriented(sy, sx, ox, oy);
                                const auto& px = hdrOutput.at(ox, oy);
                                if (std::max({px.r, px.g, px.b}) > 1.0f) {
                                    hit = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (hit) {
                        active[by * size_t(blockCols) + size_t(bx)] = 1;
                    }
                }
            }
        });

        struct BlockRect {
            int bx0, by0, bx1, by1;
            int area() const { return (bx1 - bx0) * (by1 - by0); }
        };
        std::vector<BlockRect> rois;
        for (int by = 0; by < blockRows; ++by) {
            for (int bx = 0; bx < blockCols; ++bx) {
                if (active[size_t(by) * size_t(blockCols) + size_t(bx)]) {
                    ++outStats.activeBlocks;
                    rois.push_back({bx, by, bx + 1, by + 1});
                }
            }
        }
        if (rois.empty()) {
            return ErrorCode::Success;
        }

        // Coalesce adjacent/nearby active blocks without over-expanding across distant corners.
        bool merged = true;
        while (merged && rois.size() > 1) {
            merged = false;
            for (size_t i = 0; i < rois.size() && !merged; ++i) {
                for (size_t j = i + 1; j < rois.size(); ++j) {
                    const BlockRect u{
                        std::min(rois[i].bx0, rois[j].bx0),
                        std::min(rois[i].by0, rois[j].by0),
                        std::max(rois[i].bx1, rois[j].bx1),
                        std::max(rois[i].by1, rois[j].by1)
                    };
                    if (u.area() <= rois[i].area() + rois[j].area() + 2) {
                        rois[i] = u;
                        rois.erase(rois.begin() + ptrdiff_t(j));
                        merged = true;
                        break;
                    }
                }
            }
        }

        struct PixelROI {
            int coreLeft, coreTop, coreRight, coreBottom;
            int roiLeft, roiTop, roiW, roiH;
            bool fullFrame;
        };
        std::vector<PixelROI> pixelRois;
        uint64_t totalRoiPixels = 0;
        const uint64_t fullPixels = uint64_t(sensorW) * uint64_t(sensorH);
        const bool forceFullFrame = (sensorW < 32 || sensorH < 32 ||
            (options.lensCorrection.active() && (options.lensCorrection.distortion || options.lensCorrection.tca)));

        if (!forceFullFrame) {
            for (const auto& br : rois) {
                const int coreLeft = br.bx0 * kBlock;
                const int coreTop = br.by0 * kBlock;
                const int coreRight = std::min(sensorW, br.bx1 * kBlock);
                const int coreBottom = std::min(sensorH, br.by1 * kBlock);
                int roiLeft = std::max(0, (coreLeft - 32) & ~1);
                int roiTop = std::max(0, (coreTop - 32) & ~1);
                int roiRight = std::min(sensorW, (coreRight + 32 + 1) & ~1);
                int roiBottom = std::min(sensorH, (coreBottom + 32 + 1) & ~1);
                if (roiRight - roiLeft < 16) {
                    roiRight = std::min(sensorW, roiLeft + 16);
                    if (roiRight - roiLeft < 16) roiLeft = std::max(0, (roiRight - 16) & ~1);
                }
                if (roiBottom - roiTop < 16) {
                    roiBottom = std::min(sensorH, roiTop + 16);
                    if (roiBottom - roiTop < 16) roiTop = std::max(0, (roiBottom - 16) & ~1);
                }
                const int roiW = roiRight - roiLeft;
                const int roiH = roiBottom - roiTop;
                const bool isFull = (roiLeft == 0 && roiTop == 0 && roiW == sensorW && roiH == sensorH);
                totalRoiPixels += uint64_t(roiW) * uint64_t(roiH);
                pixelRois.push_back({coreLeft, coreTop, coreRight, coreBottom, roiLeft, roiTop, roiW, roiH, isFull});
            }
        }
        if (forceFullFrame || (totalRoiPixels * 100 >= fullPixels * 65 && pixelRois.size() > 1) ||
            totalRoiPixels >= fullPixels) {
            pixelRois.clear();
            pixelRois.push_back({0, 0, sensorW, sensorH, 0, 0, sensorW, sensorH, true});
            totalRoiPixels = fullPixels;
        }

        const bool customWB = options.useCustomWhiteBalance || options.useTemperatureWhiteBalance;
        const bool cameraWB = options.useCameraWhiteBalance && !customWB && !options.useAutoWhiteBalance;
        float multipliers[4];
        std::copy_n(options.customWhiteBalance, 4, multipliers);
        if (options.useTemperatureWhiteBalance &&
            (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, multipliers,
                cameraProfile ? &cameraProfile->xyzToCamera : nullptr))) {
            return ErrorCode::InvalidFormat;
        }

        RawCancellationScope cancellationScope(*rawProcessor_);
        auto& params = rawProcessor_->imgdata.params;
        const std::array<unsigned, 4> savedCropbox{params.cropbox[0], params.cropbox[1], params.cropbox[2], params.cropbox[3]};
        const std::array<float, 4> savedUserMul{params.user_mul[0], params.user_mul[1], params.user_mul[2], params.user_mul[3]};
        const unsigned savedHalfSize = params.half_size;
        const int savedFbdd = params.fbdd_noiserd;
        const int savedUserQual = params.user_qual;
        const int savedUseCameraWb = params.use_camera_wb;
        const int savedUseAutoWb = params.use_auto_wb;

        struct RoiParamsGuard {
            LibRaw& raw;
            std::array<unsigned, 4> cropbox;
            std::array<float, 4> userMul;
            unsigned halfSize;
            int fbdd;
            int userQual;
            int useCameraWb;
            int useAutoWb;
            ~RoiParamsGuard() {
                raw.free_image();
                auto& p = raw.imgdata.params;
                std::copy_n(cropbox.data(), 4, p.cropbox);
                std::copy_n(userMul.data(), 4, p.user_mul);
                p.half_size = halfSize;
                p.fbdd_noiserd = fbdd;
                p.user_qual = userQual;
                p.use_camera_wb = useCameraWb;
                p.use_auto_wb = useAutoWb;
            }
        } roiGuard{*rawProcessor_, savedCropbox, savedUserMul, savedHalfSize, savedFbdd, savedUserQual, savedUseCameraWb, savedUseAutoWb};

        const ErrorCode idResult = ensureIdentificationMode(cameraWB, false);
        if (idResult != ErrorCode::Success) return idResult;

        std::optional<LensCorrectionTransform> lensTransform;
        if (options.lensCorrection.active()) {
            lensTransform.emplace(options.lensDatabase, lensMetadata(*rawProcessor_, sdkStage3_),
                options.lensCorrection, sensorW, sensorH, 3);
        }

        outStats.ranReference = true;
        outStats.roiPixels = totalRoiPixels;

        // 一个窗口的 dcraw 参数；双去马赛克的整幅参数预估用同一组参数、整幅裁切框。
        const auto configure = [&](const PixelROI& roi) -> ErrorCode {
            if (roi.fullFrame) {
                params.cropbox[0] = 0;
                params.cropbox[1] = 0;
                params.cropbox[2] = std::numeric_limits<unsigned>::max();
                params.cropbox[3] = std::numeric_limits<unsigned>::max();
            } else {
                params.cropbox[0] = static_cast<unsigned>(roi.roiLeft);
                params.cropbox[1] = static_cast<unsigned>(roi.roiTop);
                params.cropbox[2] = static_cast<unsigned>(roi.roiW);
                params.cropbox[3] = static_cast<unsigned>(roi.roiH);
            }
            params.half_size = 0;
            params.fbdd_noiserd = 0;
            params.user_qual = detail::libRawBayerQuality(bayerSource_, fujiRotate_, options.bayerDemosaic);
            params.use_camera_matrix = 3;
            params.output_color = 0;
            params.output_bps = 16;
            params.no_auto_bright = 1;
            params.no_auto_scale = 0;
            params.adjust_maximum_thr = 0;
            params.highlight = 2;
            params.gamm[0] = params.gamm[1] = 1;
            params.bright = 1;
            params.exp_correc = 0;
            // If camera WB is active without metadata cam_mul, preserve the exact auto-WB multipliers
            // measured during the full-frame pass rather than re-averaging a small ROI.
            const bool preserveMeasuredWb = cameraWB && rawData.rawdata.color.cam_mul[0] <= 0.00001f;
            params.use_camera_wb = (cameraWB && !preserveMeasuredWb) ? 1 : 0;
            params.use_auto_wb = 0;
            if (customWB) {
                for (int c = 0; c < 4; ++c) {
                    const float value = c == 3 && multipliers[c] == 0 ? multipliers[1] : multipliers[c];
                    if (!std::isfinite(value) || value <= 0) return ErrorCode::InvalidFormat;
                    params.user_mul[c] = value;
                }
            } else if (preserveMeasuredWb) {
                params.user_mul[0] = lastDemosaicWbUsed_[0];
                params.user_mul[1] = lastDemosaicWbUsed_[1];
                params.user_mul[2] = lastDemosaicWbUsed_[2];
                params.user_mul[3] = lastDemosaicWbUsed_[1];
            } else {
                std::fill_n(params.user_mul, 4, 0.0f);
            }
            return ErrorCode::Success;
        };
        const auto decode = [&](DualDemosaicRun* dualRun) -> ErrorCode {
            DualDemosaicScope dualScope(*rawProcessor_, dualRun);
            const int processed = rawProcessor_->dcraw_process();
            if (processed == LIBRAW_SUCCESS) return ErrorCode::Success;
            invalidateState();
            if (processed == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
            if (processed == LIBRAW_UNSUFFICIENT_MEMORY || processed == LIBRAW_MEMPOOL_OVERFLOW)
                return ErrorCode::OutOfMemory;
            return ErrorCode::ProcessingError;
        };

        // v4 双去马赛克的噪声参数属于整张照片：ROI 窗口复用整幅 VNG 结果上估计的参数，噪声参数与权重与整幅解码
        // 逐位一致；AAHD 本身按窗口取通道极值限幅（third_party/libraw/README.md 的 Parallel AAHD），这部分沿用已有的
        // 逐窗口行为。同一白平衡请求还没有参数时，先跑一次整幅 VNG（只估计参数，不跑 AAHD 与混合）。
        // 目前只有这里（applyCameraAIHighlightProtectionROI）会对 v4 做 ROI 解码；相机 HDR 用版本 1 的去马赛克，走不到。
        const bool dual = dualDemosaicApplies(options.bayerDemosaic);
        const PixelROI fullRoi{0, 0, sensorW, sensorH, 0, 0, sensorW, sensorH, true};
        DualNoiseKey dualKey;
        DualDemosaicRun dualTemplate;
        if (dual) {
            const ErrorCode configured = configure(fullRoi);
            if (configured != ErrorCode::Success) return configured;
            dualKey = dualNoiseKey();
            const bool needsWindowParams = std::any_of(pixelRois.begin(), pixelRois.end(),
                [](const PixelROI& roi) { return !roi.fullFrame; });
            if (!useCachedDualNoise(dualKey, dualTemplate) && needsWindowParams) {
                if (admitBytes) admitBytes(fullPixels * 16);
                DualDemosaicRun estimate;
                estimate.paramsOnly = true;
                const ErrorCode estimated = decode(&estimate);
                if (estimated != ErrorCode::Success) return estimated;
                rawProcessor_->free_image();
                // LibRaw 的分派把这张照片交给 VNG（多于三色或排列异常）时没有参数可估：记成不可用（权重 1），
                // 各窗口同样走 VNG，不当作错误。
                rememberDualNoise(dualKey, estimate.estimated ? estimate.params : dual_demosaic::NoiseParams{});
                useCachedDualNoise(dualKey, dualTemplate);
            }
        }

        for (const auto& roi : pixelRois) {
            if (admitBytes) {
                // 双去马赛克多存一份插值前图像（8 字节/像素）。
                admitBytes(uint64_t(roi.roiW) * uint64_t(roi.roiH) * (dual ? 24 : 16));
            }
            const ErrorCode configured = configure(roi);
            if (configured != ErrorCode::Success) return configured;
            DualDemosaicRun dualRun = dualTemplate;
            dualRun.fullFrame = roi.fullFrame;
            const ErrorCode decoded = decode(dual ? &dualRun : nullptr);
            if (decoded != ErrorCode::Success) return decoded;
            if (dualRun.estimated) rememberDualNoise(dualKey, dualRun.params);
            const auto& data = rawProcessor_->imgdata;
            if (data.idata.colors != 3 || !data.image || !data.color.maximum ||
                data.sizes.iwidth != roi.roiW || data.sizes.iheight != roi.roiH) {
                rawProcessor_->free_image();
                return ErrorCode::ProcessingError;
            }
            const float green = data.color.pre_mul[1];
            if (!std::isfinite(green) || green <= 0.0f) {
                rawProcessor_->free_image();
                return ErrorCode::ProcessingError;
            }
            const float scale = 1.0f / (65535.0f * green);
            const int coreW = roi.coreRight - roi.coreLeft;
            const int coreH = roi.coreBottom - roi.coreTop;
            const bool hasLensGeom = lensTransform && lensTransform->hasGeometry();
            const bool hasLensVig = lensTransform && lensTransform->report().appliedVignetting;

            parallelRowRanges(coreH, coreW, [&](int firstRelRow, int lastRelRow) {
                std::vector<float> coords;
                if (hasLensGeom) coords.resize(size_t(coreW) * 6);
                for (int relY = firstRelRow; relY < lastRelRow; ++relY) {
                    const int sy = roi.coreTop + relY;
                    if (hasLensGeom) {
                        lensTransform->map(roi.coreLeft, sy, coreW, 1, coords.data());
                    }
                    for (int relX = 0; relX < coreW; ++relX) {
                        const int sx = roi.coreLeft + relX;
                        float camera[3]{};
                        float lensGains[3] = {1.0f, 1.0f, 1.0f};
                        if (hasLensVig) {
                            const float* cPtr = hasLensGeom ? (coords.data() + size_t(relX) * 6) : nullptr;
                            lensGains[0] = lensTransform->gainAt(cPtr ? cPtr[0] : float(sx), cPtr ? cPtr[1] : float(sy));
                            lensGains[1] = lensTransform->report().appliedTCA ? lensTransform->gainAt(cPtr[2], cPtr[3]) : lensGains[0];
                            lensGains[2] = lensTransform->report().appliedTCA ? lensTransform->gainAt(cPtr[4], cPtr[5]) : lensGains[0];
                        }
                        if (hasLensGeom) {
                            const float* cPtr = coords.data() + size_t(relX) * 6;
                            for (int c = 0; c < 3; ++c) {
                                camera[c] = sampleCameraChannel(&data.image[0][0], roi.roiW, roi.roiH, c,
                                    cPtr[c * 2] - float(roi.roiLeft), cPtr[c * 2 + 1] - float(roi.roiTop)) * lensGains[c];
                            }
                        } else {
                            const auto& rawPx = data.image[size_t(sy - roi.roiTop) * size_t(roi.roiW) + size_t(sx - roi.roiLeft)];
                            for (int c = 0; c < 3; ++c) {
                                camera[c] = float(rawPx[c]) * lensGains[c];
                            }
                        }
                        float rgb[3]{};
                        for (int dst = 0; dst < 3; ++dst) {
                            for (int c = 0; c < 3; ++c) {
                                rgb[dst] += cameraMatrix[dst][c] * camera[c] * scale;
                            }
                        }
                        const RGB srgbOriginal(rgb[0] * gain, rgb[1] * gain, rgb[2] * gain);
                        const RGB original = ColorConverter::applyMatrix(srgbOriginal, targetMatrix);
                        int ox = 0, oy = 0;
                        mapOriented(sy, sx, ox, oy);
                        auto& pixel = hdrOutput.at(ox, oy);
                        const float peak = std::max({original.r, original.g, original.b});
                        if (peak >= 1.0f) {
                            pixel = original;
                            continue;
                        }
                        const float t = std::clamp((peak - 0.5f) * 2.0f, 0.0f, 1.0f);
                        float amount = 1.0f - t * t * (3.0f - 2.0f * t);
                        const float denoisedPeak = std::max({pixel.r, pixel.g, pixel.b});
                        if (denoisedPeak > 1.0f) {
                            amount = std::min(amount, (1.0f - peak) / (denoisedPeak - peak));
                        }
                        if (amount < 1.0f) {
                            pixel = {
                                original.r + (pixel.r - original.r) * amount,
                                original.g + (pixel.g - original.g) * amount,
                                original.b + (pixel.b - original.b) * amount,
                            };
                        }
                    }
                }
            });
            rawProcessor_->free_image();
        }
        return ErrorCode::Success;
    }

private:
    static bool validCameraToSrgb(const float matrix[3][3]) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                if (!std::isfinite(matrix[r][c])) return false;
        const float det = matrix[0][0] * (matrix[1][1] * matrix[2][2] - matrix[1][2] * matrix[2][1])
                        - matrix[0][1] * (matrix[1][0] * matrix[2][2] - matrix[1][2] * matrix[2][0])
                        + matrix[0][2] * (matrix[1][0] * matrix[2][1] - matrix[1][1] * matrix[2][0]);
        return std::isfinite(det) && std::abs(det) >= 1e-10f;
    }

    static RGB sampleBalancedCameraRGB(
        const libraw_data_t& data,
        int width,
        int height,
        int channels,
        float scale,
        const LensCorrectionTransform& correction,
        const RAWBayerOverride* replacement,
        int row,
        int col,
        const float* coordinates
    ) {
        const auto& raw = data.image[static_cast<size_t>(row) * width + col];
        float camera[3] = {};
        float lensGains[3] = {1, 1, 1};
        if (correction.report().appliedVignetting) {
            lensGains[0] = correction.gainAt(coordinates ? coordinates[0] : float(col), coordinates ? coordinates[1] : float(row));
            lensGains[1] = correction.report().appliedTCA ? correction.gainAt(coordinates[2], coordinates[3]) : lensGains[0];
            lensGains[2] = correction.report().appliedTCA ? correction.gainAt(coordinates[4], coordinates[5]) : lensGains[0];
        }
        const int count = std::min(channels, 3);
        for (int c = 0; c < count; ++c) {
            const float sample = coordinates ? sampleCameraChannel(&data.image[0][0], width, height, c,
                coordinates[c * 2], coordinates[c * 2 + 1]) : static_cast<float>(raw[c]);
            camera[c] = sample * lensGains[c] * scale;
        }
        const float bayerBlend = replacement ? std::clamp(replacement->blend, 0.0f, 1.0f) : 0.0f;
        if (replacement && !replacement->cameraCorrection.empty() && bayerBlend > 0.0f) {
            const auto& value = replacement->cameraCorrection[size_t(row) * width + col];
            for (int c = 0; c < 3; ++c) {
                float delta = coordinates ? sampleCameraCorrection(replacement->cameraCorrection, width, height, c,
                    coordinates[c * 2], coordinates[c * 2 + 1]) : (c == 0 ? value.r : (c == 1 ? value.g : value.b));
                if (bayerBlend < 1.0f) delta *= bayerBlend;
                camera[c] += delta * lensGains[c];
            }
        }
        return RGB(camera[0], camera[1], camera[2]);
    }

    static RGB sampleProcessedRGB(
        const libraw_data_t& data,
        int width,
        int height,
        int channels,
        const float (*cameraMatrix)[4],
        float scale,
        const LensCorrectionTransform& correction,
        const RAWBayerOverride* replacement,
        int row,
        int col,
        const float* coordinates
    ) {
        const auto& raw = data.image[static_cast<size_t>(row) * width + col];
        float rgb[3] = {};
        float camera[4];
        float lensGains[3] = {1, 1, 1};
        if (correction.report().appliedVignetting) {
            lensGains[0] = correction.gainAt(coordinates ? coordinates[0] : float(col), coordinates ? coordinates[1] : float(row));
            lensGains[1] = correction.report().appliedTCA ? correction.gainAt(coordinates[2], coordinates[3]) : lensGains[0];
            lensGains[2] = correction.report().appliedTCA ? correction.gainAt(coordinates[4], coordinates[5]) : lensGains[0];
        }
        if (channels == 1) {
            const float sample = coordinates
                ? sampleCameraChannel(&data.image[0][0], width, height, 0, coordinates[0], coordinates[1])
                : static_cast<float>(raw[0]);
            const float mono = sample * lensGains[0] * scale;
            return RGB(mono, mono, mono);
        }
        for (int c = 0; c < channels; ++c) {
            const int mapped = c == 3 ? 1 : c;
            camera[c] = coordinates ? sampleCameraChannel(&data.image[0][0], width, height, c,
                coordinates[mapped * 2], coordinates[mapped * 2 + 1]) : raw[c];
            camera[c] *= lensGains[mapped];
        }
        for (int dst = 0; dst < 3; ++dst)
            for (int c = 0; c < channels; ++c)
                rgb[dst] += cameraMatrix[dst][c] * camera[c] * scale;
        const float bayerBlend = replacement ? std::clamp(replacement->blend, 0.0f, 1.0f) : 0.0f;
        if (replacement && !replacement->cameraCorrection.empty() && bayerBlend > 0.0f) {
            const auto& value = replacement->cameraCorrection[size_t(row) * width + col];
            for (int c = 0; c < 3; ++c) {
                float delta = coordinates ? sampleCameraCorrection(replacement->cameraCorrection, width, height, c,
                    coordinates[c * 2], coordinates[c * 2 + 1]) : c == 0 ? value.r : c == 1 ? value.g : value.b;
                if (bayerBlend < 1.0f) delta *= bayerBlend;
                if (delta != 0)
                    for (int dst = 0; dst < 3; ++dst)
                        rgb[dst] += cameraMatrix[dst][c] * delta * lensGains[c];
            }
        }
        return RGB(rgb[0], rgb[1], rgb[2]);
    }

    float measureBaselineEV(
        int width,
        int height,
        int channels,
        const float (*cameraMatrix)[4],
        float scale,
        const LensCorrectionTransform& correction,
        const RAWBayerOverride* replacement,
        const RAWProcessOptions& options,
        float* outPreviewEV
    ) {
        const auto& data = rawProcessor_->imgdata;
        float baseline = options.applyBaselineExposure ? sceneExposureEV(metadataExposureEV_) : 0;
        if (outPreviewEV) *outPreviewEV = 0;
        if (options.matchEmbeddedPreviewExposure) {
            auto* previewCache = currentPreviewExposureCache();
            auto preview = previewCache ? previewCache->getOrLoad(filepath_) : localPreviewCache_.getOrLoad(filepath_);
            if (!preview.empty()) {
                std::vector<float> luminance;
                luminance.reserve(128 * 128);
                alignas(16) float coordinates[6];
                for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
                    const int row = (2 * y + 1) * height / 256;
                    const int col = (2 * x + 1) * width / 256;
                    if (correction.hasGeometry()) correction.map(col, row, 1, 1, coordinates);
                    const auto p = sampleProcessedRGB(data, width, height, channels, cameraMatrix, scale,
                        correction, replacement, row, col, correction.hasGeometry() ? coordinates : nullptr);
                    luminance.push_back(std::max(0.0f, .2126f * p.r + .7152f * p.g + .0722f * p.b));
                }
                bool matched = false;
                const float matchedEV = estimatePreviewExposureEV(std::move(luminance), std::move(preview), &matched);
                if (outPreviewEV) *outPreviewEV = matchedEV;
                if (matched) baseline = matchedEV;
            }
        }
        return baseline;
    }

    ErrorCode runDcrawProcess(
        const RAWProcessOptions& options,
        bool cameraWB,
        bool autoWB,
        bool customWB,
        const float multipliers[4],
        bool halfSize,
        int rawNoiseReduction,
        const RAWBayerOverride* replacement,
        const HDRCameraProfile* cameraProfile,
        int& outWidth,
        int& outHeight,
        int& outChannels,
        float& outGreen
    ) {
        auto& params = rawProcessor_->imgdata.params;
        // half_size skips the LibRaw interpolation stage that runs FBDD.
        params.half_size = halfSize && rawNoiseReduction == 0 ? 1 : 0;
        params.fbdd_noiserd = rawNoiseReduction;
        const ErrorCode identificationResult = ensureIdentificationMode(cameraWB, autoWB);
        if (identificationResult != ErrorCode::Success) return identificationResult;
        // 非 Bayer 必须重置，避免复用处理器时把 X-Trans 误送入 VNG。
        params.user_qual = detail::libRawBayerQuality(bayerSource_, fujiRotate_, options.bayerDemosaic);
        params.use_camera_matrix = 3;
        if (rawProcessor_->imgdata.idata.colors == 1) {
            params.use_camera_wb = 0;
            params.use_auto_wb = 0;
            params.user_mul[0] = params.user_mul[1] = params.user_mul[2] = params.user_mul[3] = 1.0f;
        } else {
            params.use_camera_wb = cameraWB ? 1 : 0;
            params.use_auto_wb = autoWB ? 1 : 0;
            for (int c = 0; c < 4; ++c) {
                const float value = c == 3 && multipliers[c] == 0 ? multipliers[1] : multipliers[c];
                if (customWB && (!std::isfinite(value) || value <= 0))
                    return ErrorCode::InvalidFormat;
                params.user_mul[c] = customWB ? value : 0;
            }
        }
        params.output_color = 0;
        params.output_bps = 16;
        params.no_auto_bright = 1;
        params.no_auto_scale = 0;
        params.adjust_maximum_thr = 0;
        // Blend clipped highlight chroma before the camera matrix and film LUT.
        params.highlight = 2;
        params.gamm[0] = params.gamm[1] = 1;
        params.bright = 1;
        params.exp_correc = 0;
        lastDualRun_ = {};
        const bool dual = dualDemosaicApplies(options.bayerDemosaic);
        // AI 替换的马赛克不是加载的原片，噪声参数只用于这一次解码，不进缓存。
        const bool originalMosaic = !(replacement && std::clamp(replacement->blend, 0.0f, 1.0f) > 0.0f);
        const DualNoiseKey dualKey = dualNoiseKey();
        DualDemosaicRun dualRun;
        if (dual && originalMosaic) useCachedDualNoise(dualKey, dualRun);
        BayerOverrideScope overrideScope(*rawProcessor_, bayerMetadataReady_ ? bayerMetadata_ : cfaMetadata_, replacement);
        DualDemosaicScope dualScope(*rawProcessor_, dual ? &dualRun : nullptr);
        const int processed = rawProcessor_->dcraw_process();
        lastDualRun_ = dualRun;
        if (processed == LIBRAW_SUCCESS && dualRun.estimated && originalMosaic) rememberDualNoise(dualKey, dualRun.params);
        if (processed != LIBRAW_SUCCESS) {
            // Fatal LibRaw processing errors may recycle unpacked data internally.
            // Require a fresh load rather than advertising a reusable source.
            invalidateState();
            if (processed == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
            if (processed == LIBRAW_UNSUFFICIENT_MEMORY || processed == LIBRAW_MEMPOOL_OVERFLOW)
                return ErrorCode::OutOfMemory;
            return ErrorCode::ProcessingError;
        }
        auto& data = rawProcessor_->imgdata;
        const int channels = data.idata.colors;
        if ((channels != 1 && channels != 3 && channels != 4) || (cameraProfile && channels != 3)) {
            rawProcessor_->free_image();
            return ErrorCode::InvalidFormat;
        }
        if (!data.image || !data.color.maximum) {
            rawProcessor_->free_image();
            return ErrorCode::ProcessingError;
        }
        // Bayer half-size keeps the active crop in width/height while image is
        // allocated with iwidth/iheight. Fuji rotation and pixel-aspect stretch
        // instead replace width/height with the postprocess geometry.
        const bool postprocessGeometry = fujiRotate_ ||
            (std::isfinite(data.sizes.pixel_aspect) && data.sizes.pixel_aspect > 0 &&
             std::abs(data.sizes.pixel_aspect - 1.0) > .005);
        const int width = postprocessGeometry ? data.sizes.width : data.sizes.iwidth;
        const int height = postprocessGeometry ? data.sizes.height : data.sizes.iheight;
        if (replacement && (width != replacement->width || height != replacement->height)) {
            rawProcessor_->free_image();
            return ErrorCode::InvalidFormat;
        }
        if (width <= 0 || height <= 0) {
            rawProcessor_->free_image();
            return ErrorCode::ProcessingError;
        }
        const float green = channels == 1
            ? ((std::isfinite(data.color.pre_mul[0]) && data.color.pre_mul[0] > 0.0f) ? data.color.pre_mul[0] : 1.0f)
            : data.color.pre_mul[1];
        if (!std::isfinite(green) || green <= 0) {
            rawProcessor_->free_image();
            return ErrorCode::ProcessingError;
        }
        outWidth = width;
        outHeight = height;
        outChannels = channels;
        outGreen = green;
        return ErrorCode::Success;
    }

    // v4 普通三色 Bayer（非 SuperCCD）才接管插值；半尺寸解码 LibRaw 不插值，回调不会触发。
    bool dualDemosaicApplies(BayerDemosaicMethod method) const {
        return method == BayerDemosaicMethod::DualAAHDVNG &&
            detail::libRawBayerQuality(bayerSource_, fujiRotate_, method) == 12;
    }

    DualNoiseKey dualNoiseKey() const {
        const auto& params = rawProcessor_->imgdata.params;
        DualNoiseKey key;
        key.cameraWb = params.use_camera_wb;
        key.autoWb = params.use_auto_wb;
        key.fbdd = params.fbdd_noiserd;
        std::copy_n(params.user_mul, 4, key.userMul.begin());
        return key;
    }

    bool useCachedDualNoise(const DualNoiseKey& key, DualDemosaicRun& run) const {
        for (const auto& entry : dualNoise_) {
            if (!(entry.first == key)) continue;
            run.params = entry.second;
            run.haveParams = true;
            return true;
        }
        return false;
    }

    // 色温拖动后每次松手都可能是新请求，只留最近 4 个。
    void rememberDualNoise(const DualNoiseKey& key, const dual_demosaic::NoiseParams& params) {
        dualNoise_.erase(std::remove_if(dualNoise_.begin(), dualNoise_.end(),
            [&](const auto& entry) { return entry.first == key; }), dualNoise_.end());
        dualNoise_.emplace_back(key, params);
        if (dualNoise_.size() > 4) dualNoise_.erase(dualNoise_.begin());
    }

    void reportDualDemosaic() {
        const auto& run = lastDualRun_;
        auto& report = lastDualDemosaic_;
        report.applied = run.blended;
        if (!run.ran) return;
        report.reusedNoise = run.haveParams;
        report.noiseA = run.params.a;
        report.noiseB = run.params.b;
        report.kPixel = run.params.kPixel;
        report.kWindow = run.params.kWindow;
        report.flatTiles = run.params.flatTiles;
        report.constantNoiseFallback = run.params.constantFallback;
        const double pixels = double(run.stats.pixels);
        report.meanWeight = run.stats.meanWeight;
        report.aahdShare = pixels > 0 ? run.stats.aahdPixels / pixels : 0;
        report.vngShare = pixels > 0 ? run.stats.vngPixels / pixels : 0;
    }

    void snapshotLastAppliedColor(const libraw_data_t& data, int channels, float green, bool customOverride) {
        lastAppliedWbValid_ = false;
        cameraToSrgbValid_ = false;
        if (channels != 3 || customOverride || displayReferred_ || data.color.as_shot_wb_applied) return;
        float m[3][3]{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                m[r][c] = data.color.rgb_cam[r][c];
        if (!validCameraToSrgb(m)) return;
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(data.color.pre_mul[c]) || data.color.pre_mul[c] <= 0) return;
        }
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                cameraToSrgb_[r][c] = m[r][c];
        cameraToSrgbValid_ = true;
        lastAppliedWbMul_ = {data.color.pre_mul[0] / green, 1.0f, data.color.pre_mul[2] / green};
        lastAppliedWbValid_ = true;
    }

    void invalidateState() {
        cameraHDRInspected_ = false;
        x3fProcessor_.reset();
        displayReferred_ = false;
        lastError_.clear();
        rawProcessor_->recycle();
        filepath_.clear();
        sourceReady_ = false;
        sourceUnpacked_ = false;
        profileSourceSnapshot_ = {};
        identificationCameraWB_ = false;
        identificationAutoWB_ = false;
        width_ = height_ = 0;
        nativeOutputSize_ = {};
        cameraMake_.clear();
        cameraModel_.clear();
        whiteBalance_.reset();
        cameraColorMatrixValid_ = false;
        lastCalibrationValid_ = false;
        lastRgbCam_ = {};
        lastWbUsed_ = {1.0f, 1.0f, 1.0f};
        cameraToSrgbValid_ = false;
        cameraToSrgb_ = {};
        lastAppliedWbValid_ = false;
        lastAppliedWbMul_ = {1.0f, 1.0f, 1.0f};
        asShotWbValid_ = false;
        asShotWbMul_ = {1.0f, 1.0f, 1.0f};
        bayerSource_ = false;
        xTransSource_ = false;
        cfaKind_ = RawCfaKind::Unknown;
        supportsCaptureSharpeningSource_ = false;
        supportsDualDemosaicSource_ = false;
        lastCaptureSharpening_ = {};
        lastDualDemosaic_ = {};
        lastDualRun_ = {};
        dualNoise_.clear();
        previewExposureEV_ = 0;
        baselineExposureEV_ = 0;
        metadataExposureEV_ = 0;
        fujiRotate_ = false;
        sdkStage3_ = false;
        usedDngSdk_ = false;
        lensReport_ = {};
        outputSpace_ = ColorSpace::sRGB;
        bayerMetadata_ = {}; bayerMetadataReady_ = false; bayerDaylightWB_ = {};
        cfaMetadata_ = {}; cfaMetadataReady_ = false; cfaDaylightWB_ = {};
    }

    int openAndUnpack(bool cameraWB, bool autoWB, bool unpack = true) {
        // open_file replaces LibRaw's datastream ownership flag before opening.
        // Explicitly close the previous stream first (Windows otherwise leaks a
        // file handle on camera/custom WB mode switches).
        rawProcessor_->recycle();
        sourceUnpacked_ = false;
        dualNoise_.clear();
        // recycle 不清警告位，Stage3 状态只能属于当前输入。
        rawProcessor_->imgdata.process_warnings &= ~LIBRAW_WARN_DNG_STAGE3_APPLIED;
#ifdef SONY2FUJI_ENABLE_DNGSDK
        constexpr unsigned dngOptions = LIBRAW_RAWOPTIONS_DNG_STAGE2 |
            LIBRAW_RAWOPTIONS_DNG_STAGE23_IFPRESENT_JPGJXL | LIBRAW_RAWOPTIONS_DNG_ALLOWSIZECHANGE;
        // recycle 不清 rawparams；普通 DNG 的识别不能继承上一张 SDK/JXL 的标志。
        rawProcessor_->imgdata.rawparams.options &= ~dngOptions;
        rawProcessor_->imgdata.rawparams.use_dngsdk = LIBRAW_DNG_DEFAULT;
        rawProcessor_->set_dng_host(nullptr);
#endif
        auto& params = rawProcessor_->imgdata.params;
        // 切换白平衡不能同时切换相机色矩阵，3 表示始终使用内嵌色彩数据。
        params.use_camera_matrix = 3;
        params.use_camera_wb = cameraWB ? 1 : 0;
        params.use_auto_wb = autoWB ? 1 : 0;
        const int openResult = openRawFile(*rawProcessor_, filepath_);
        sdkStage3_ = false;
        usedDngSdk_ = false;
#ifdef SONY2FUJI_ENABLE_DNGSDK
        auto retryWithDngSdk = [&]() -> int {
            rawProcessor_->recycle();
            rawProcessor_->imgdata.process_warnings &= ~LIBRAW_WARN_DNG_STAGE3_APPLIED;
            rawProcessor_->imgdata.rawparams.use_dngsdk = LIBRAW_DNG_ALL;
            rawProcessor_->imgdata.rawparams.options |= dngOptions;
            auto& retryParams = rawProcessor_->imgdata.params;
            retryParams.use_camera_matrix = 3;
            retryParams.use_camera_wb = cameraWB ? 1 : 0;
            retryParams.use_auto_wb = autoWB ? 1 : 0;
            if (!dngHost_) dngHost_ = std::make_unique<BoundedDngHost>();
            rawProcessor_->set_dng_host(dngHost_.get());
            usedDngSdk_ = true;
            const int sdkOpenResult = openRawFile(*rawProcessor_, filepath_);
            if (sdkOpenResult != LIBRAW_SUCCESS) return sdkOpenResult;
            return unpack ? unpackPixels() : LIBRAW_SUCCESS;
        };
        if (openResult == LIBRAW_FILE_UNSUPPORTED && rawProcessor_->imgdata.idata.dng_version != 0) {
            return retryWithDngSdk();
        }
#endif
        if (openResult != LIBRAW_SUCCESS) return openResult;
        if (!unpack) return LIBRAW_SUCCESS;
#ifdef SONY2FUJI_ENABLE_DNGSDK
        // JPEG XL 预先切到 SDK，其他 DNG 优先走 LibRaw 原生解包并在失败时自动回退到 Adobe DNG SDK。
        const char* decoder = rawProcessor_->unpack_function_name();
        if (decoder && std::strcmp(decoder, "jxl_dng_load_raw_placeholder()") == 0) {
            usedDngSdk_ = true;
            // LibRaw 在 open_file 内根据 Stage2 决定 WB 校正，必须带正确标志重新识别。
            rawProcessor_->recycle();
            rawProcessor_->imgdata.rawparams.options |= dngOptions;
            const int jxlOpenResult = openRawFile(*rawProcessor_, filepath_);
            if (jxlOpenResult != LIBRAW_SUCCESS) return jxlOpenResult;
            if (!dngHost_) dngHost_ = std::make_unique<BoundedDngHost>();
            rawProcessor_->set_dng_host(dngHost_.get());
        }
#endif
        int ret = unpackPixels();
#ifdef SONY2FUJI_ENABLE_DNGSDK
        if (ret != LIBRAW_SUCCESS &&
            rawProcessor_->imgdata.idata.dng_version != 0 &&
            !usedDngSdk_ &&
            ret != LIBRAW_CANCELLED_BY_CALLBACK &&
            ret != LIBRAW_IO_ERROR &&
            ret != LIBRAW_UNSUFFICIENT_MEMORY &&
            ret != LIBRAW_MEMPOOL_OVERFLOW) {
            ret = retryWithDngSdk();
        }
#endif
        return ret;
    }

    int unpackPixels() {
        const int unpackResult = rawProcessor_->unpack();
        if (unpackResult != LIBRAW_SUCCESS) return unpackResult;
        sdkStage3_ = (rawProcessor_->imgdata.process_warnings & LIBRAW_WARN_DNG_STAGE3_APPLIED) != 0;
        // 部分解码器只记录损坏计数却返回成功，不能继续导出损坏的像素。
        if (rawProcessor_->error_count()!=0) return LIBRAW_DATA_ERROR;
        rawProcessor_->adjust_to_raw_inset_crop(3);
        sourceUnpacked_ = true;
        return LIBRAW_SUCCESS;
    }

    void snapshotCalibration() {
        const auto& data = rawProcessor_->imgdata;
        profileSourceSnapshot_ = buildProfileCompatibilitySnapshot(data);
        bayerSource_ = data.idata.colors == 3 && data.idata.filters > 1000 && !data.idata.is_foveon;
        xTransSource_ = data.idata.colors == 3 && data.idata.filters == 9 && !data.idata.is_foveon;
        width_ = data.sizes.width;
        height_ = data.sizes.height;
        // Save the oriented canvas while LibRaw still has the full-resolution source geometry.
        int channels = 0, bits = 0;
        rawProcessor_->get_mem_image_format(&nativeOutputSize_.first, &nativeOutputSize_.second, &channels, &bits);
        cameraMake_ = data.idata.make;
        cameraModel_ = data.idata.model;
        const float dngExposure = data.color.dng_levels.baseline_exposure;
        metadataExposureEV_ = std::isfinite(dngExposure) && std::abs(dngExposure) <= 8 ? dngExposure : 0;
        fujiRotate_ = data.rawdata.ioparams.fuji_width != 0;
        const bool isFoveon = data.idata.is_foveon != 0 || hasX3fSignature(filepath_);
        if (isFoveon) {
            cfaKind_ = RawCfaKind::Foveon;
        } else if (fujiRotate_) {
            cfaKind_ = RawCfaKind::SuperCcd;
        } else if (data.idata.colors == 4) {
            cfaKind_ = RawCfaKind::FourColor;
        } else if (!sdkStage3_ && bayerSource_) {
            cfaKind_ = RawCfaKind::Bayer;
        } else if (!sdkStage3_ && xTransSource_) {
            cfaKind_ = RawCfaKind::XTrans;
        } else if (data.idata.colors == 3 && (data.idata.filters == 0 || sdkStage3_)) {
            cfaKind_ = RawCfaKind::LinearRaw;
        } else {
            cfaKind_ = RawCfaKind::Other;
        }
        supportsDualDemosaicSource_ = !isFoveon && !sdkStage3_ &&
            detail::libRawBayerQuality(bayerSource_, fujiRotate_, BayerDemosaicMethod::DualAAHDVNG) == 12;
        const auto& sizes = data.sizes;
        const bool nonSquarePixel = std::isfinite(sizes.pixel_aspect) &&
            sizes.pixel_aspect > 0.0 && std::abs(sizes.pixel_aspect - 1.0) > 0.005;
        const bool clipMaskPossible = sourceUnpacked_ &&
            data.rawdata.raw_image != nullptr &&
            SensorSaturation(data).valid() &&
            sizes.width > 0 && sizes.height > 0 &&
            sizes.raw_pitch % sizeof(uint16_t) == 0 &&
            sizes.raw_pitch / sizeof(uint16_t) >= sizes.raw_width &&
            uint64_t(sizes.left_margin) + uint64_t(sizes.width) <= sizes.raw_width &&
            uint64_t(sizes.top_margin) + uint64_t(sizes.height) <= sizes.raw_height;
        supportsCaptureSharpeningSource_ = !isFoveon && !sdkStage3_ &&
            detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_) &&
            !nonSquarePixel && clipMaskPossible;
        whiteBalance_ = std::make_unique<CameraWhiteBalance>(data);
        cameraColorMatrixValid_ = data.idata.colors == 3;
        const float xyz[3][3] = {
            {.4124564f,.3575761f,.1804375f},
            {.2126729f,.7151522f,.0721750f},
            {.0193339f,.1191920f,.9503041f}
        };
        for (int row=0; row<3; ++row) for (int col=0; col<3; ++col) {
            cameraColorMatrix_[row][col] = 0;
            for (int k=0; k<3; ++k)
                cameraColorMatrix_[row][col] += xyz[row][k] * data.color.rgb_cam[k][col];
        }
        float camSrgb[3][3]{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                camSrgb[r][c] = data.color.rgb_cam[r][c];
        cameraToSrgbValid_ = data.idata.colors == 3 && validCameraToSrgb(camSrgb);
        if (cameraToSrgbValid_) {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    cameraToSrgb_[r][c] = camSrgb[r][c];
        }
        asShotWbValid_ = data.idata.colors == 3 && !data.color.as_shot_wb_applied &&
            std::isfinite(data.color.cam_mul[0]) && data.color.cam_mul[0] > 0 &&
            std::isfinite(data.color.cam_mul[1]) && data.color.cam_mul[1] > 0 &&
            std::isfinite(data.color.cam_mul[2]) && data.color.cam_mul[2] > 0;
        if (asShotWbValid_) {
            const float g = data.color.cam_mul[1];
            asShotWbMul_ = {data.color.cam_mul[0] / g, 1.0f, data.color.cam_mul[2] / g};
        }
        snapshotBayerMetadata();
        snapshotCfaMetadata();
    }

    void snapshotBayerMetadata() {
        bayerMetadataReady_ = false; bayerMetadata_ = {};
        const auto& data = rawProcessor_->imgdata;
        if (!bayerSource_ || sdkStage3_ || fujiRotate_ || !data.rawdata.raw_image ||
            !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
            width_ < 2 || height_ < 2 || uint64_t(width_) * height_ > 128000000 ||
            data.sizes.raw_pitch % sizeof(uint16_t) || data.sizes.raw_pitch / sizeof(uint16_t) < data.sizes.raw_width ||
            uint64_t(data.sizes.left_margin) + width_ > data.sizes.raw_width ||
            uint64_t(data.sizes.top_margin) + height_ > data.sizes.raw_height) return;
        double spatialBlack = 0;
        if (data.color.cblack[4] || data.color.cblack[5]) {
            const uint64_t count = uint64_t(data.color.cblack[4]) * data.color.cblack[5];
            if (!count || count > 4096 || !std::all_of(data.color.cblack + 6, data.color.cblack + 6 + count,
                    [&](unsigned value) { return value == data.color.cblack[6]; })) return;
            spatialBlack = data.color.cblack[6];
        }
        auto& source = bayerMetadata_;
        source.width = width_; source.height = height_; source.flip = data.sizes.flip;
        source.white = data.color.maximum; source.iso = data.other.iso_speed; source.shutterSeconds = data.other.shutter;
        source.cameraModel = data.idata.model; source.rawBits = data.color.raw_bps;
        source.sonyRawType = data.makernotes.sony.SonyRawFileType;
        for (int c = 0; c < 4; ++c) {
            source.pattern[c] = rawProcessor_->COLOR(c / 2, c % 2);
            source.black[c] = float(double(data.color.black) + data.color.cblack[c] + spatialBlack);
            if (!std::isfinite(source.black[c]) || source.black[c] < 0 || source.white <= source.black[c] || source.white > 65535) return;
            source.whiteBalance[c] = data.color.cam_mul[0] == 0 ? data.color.pre_mul[c] : data.color.cam_mul[c];
            bayerDaylightWB_[c] = data.color.pre_mul[c];
        }
        if (source.whiteBalance[3] == 0) source.whiteBalance[3] = source.whiteBalance[1];
        auto pattern = source.pattern; std::sort(pattern.begin(), pattern.end());
        if (pattern != std::array<int, 4>{0, 1, 2, 3}) return;
        for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
            source.cameraCalibration[row][col] = data.color.cam_xyz[row][col];
            source.cameraToSrgb[row][col] = data.color.rgb_cam[row][col];
        }
        bayerMetadataReady_ = true;
    }

    void snapshotCfaMetadata() {
        cfaMetadataReady_ = false; cfaMetadata_ = {};
        if (bayerMetadataReady_) {
            cfaMetadata_ = bayerMetadata_;
            cfaDaylightWB_ = bayerDaylightWB_;
            cfaMetadataReady_ = true;
            return;
        }
        const auto& data = rawProcessor_->imgdata;
        if (!xTransSource_ || sdkStage3_ || fujiRotate_ || !data.rawdata.raw_image ||
            !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
            width_ < 6 || height_ < 6 || uint64_t(width_) * height_ > 128000000 ||
            data.sizes.raw_pitch % sizeof(uint16_t) || data.sizes.raw_pitch / sizeof(uint16_t) < data.sizes.raw_width ||
            uint64_t(data.sizes.left_margin) + width_ > data.sizes.raw_width ||
            uint64_t(data.sizes.top_margin) + height_ > data.sizes.raw_height) return;
        double spatialBlack = 0;
        if (data.color.cblack[4] || data.color.cblack[5]) {
            const uint64_t count = uint64_t(data.color.cblack[4]) * data.color.cblack[5];
            if (!count || count > 4096 || !std::all_of(data.color.cblack + 6, data.color.cblack + 6 + count,
                    [&](unsigned value) { return value == data.color.cblack[6]; })) return;
            spatialBlack = data.color.cblack[6];
        }
        auto& source = cfaMetadata_;
        source.width = width_; source.height = height_; source.flip = data.sizes.flip;
        source.cfaPeriod = 6;
        source.white = data.color.maximum; source.iso = data.other.iso_speed; source.shutterSeconds = data.other.shutter;
        source.cameraModel = data.idata.model; source.rawBits = data.color.raw_bps;
        source.sonyRawType = data.makernotes.sony.SonyRawFileType;
        std::array<int, 3> colorCounts{};
        for (int r = 0; r < 6; ++r) for (int c = 0; c < 6; ++c) {
            const int color = rawProcessor_->COLOR(r, c);
            if (color < 0 || color > 2) return;
            source.xtransPattern[r * 6 + c] = static_cast<uint8_t>(color);
            ++colorCounts[color];
        }
        if (colorCounts[0] == 0 || colorCounts[1] == 0 || colorCounts[2] == 0) return;
        for (int c = 0; c < 3; ++c) {
            source.black[c] = float(double(data.color.black) + data.color.cblack[c] + spatialBlack);
            if (!std::isfinite(source.black[c]) || source.black[c] < 0 || source.white <= source.black[c] || source.white > 65535) return;
            source.whiteBalance[c] = data.color.cam_mul[0] == 0 ? data.color.pre_mul[c] : data.color.cam_mul[c];
            cfaDaylightWB_[c] = data.color.pre_mul[c];
        }
        source.black[3] = source.black[1];
        source.whiteBalance[3] = source.whiteBalance[1];
        cfaDaylightWB_[3] = cfaDaylightWB_[1];
        for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
            source.cameraCalibration[row][col] = data.color.cam_xyz[row][col];
            source.cameraToSrgb[row][col] = data.color.rgb_cam[row][col];
        }
        cfaMetadataReady_ = true;
    }

    ErrorCode ensureIdentificationMode(bool cameraWB, bool autoWB) {
        // LibRaw only alters identification state on use_camera_wb for 4-color CatchLight metadata;
        // retain WB-mode re-identification for 4-color and JPEG XL SDK paths, while 3-color RAWs
        // reuse their unpacked mosaic directly across Camera/Auto/Custom/Temperature WB switches.
        const bool needsWbReidentify = (rawProcessor_->imgdata.idata.colors == 4 && cameraWB != identificationCameraWB_) ||
            (usedDngSdk_ && (cameraWB != identificationCameraWB_ || autoWB != identificationAutoWB_));
        if (sourceUnpacked_ && !needsWbReidentify)
            return ErrorCode::Success;
        const bool needsCalibration = !sourceUnpacked_;
        const int ret = openAndUnpack(cameraWB, autoWB);
        if (ret != LIBRAW_SUCCESS) {
            std::cerr << "无法重新加载 RAW 文件: " << libraw_strerror(ret) << std::endl;
            invalidateState();
            if (ret == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
            return decodeError(ret);
        }
        identificationCameraWB_ = cameraWB;
        identificationAutoWB_ = autoWB;
        sourceReady_ = true;
        if (needsCalibration) snapshotCalibration();
        return ErrorCode::Success;
    }

#ifdef SONY2FUJI_ENABLE_DNGSDK
    // LibRaw 的 SDK 图像释放依赖 host，host 必须比 LibRaw 活得更久。
    std::unique_ptr<dng_host> dngHost_;
#endif
    std::unique_ptr<RawLabLibRaw> rawProcessor_;
    std::unique_ptr<X3fProcessor> x3fProcessor_;
    PreviewExposureCache localPreviewCache_;
    bool displayReferred_ = false;
    std::string lastError_;
    std::string filepath_;
    std::string cameraMake_;
    std::string cameraModel_;
    std::unique_ptr<CameraWhiteBalance> whiteBalance_;
    std::array<std::array<float,3>,3> cameraColorMatrix_{};
    bool cameraColorMatrixValid_ = false;
    std::array<std::array<float,3>,3> lastRgbCam_{};
    std::array<float,3> lastWbUsed_{1.0f, 1.0f, 1.0f};
    bool lastCalibrationValid_ = false;
    std::array<std::array<float,3>,3> lastDemosaicRgbCam_{};
    std::array<float,3> lastDemosaicWbUsed_{1.0f, 1.0f, 1.0f};
    bool lastDemosaicMatrixValid_ = false;
    std::array<std::array<float,3>,3> cameraToSrgb_{};
    bool cameraToSrgbValid_ = false;
    std::array<float, 3> lastAppliedWbMul_{1.0f, 1.0f, 1.0f};
    bool lastAppliedWbValid_ = false;
    std::array<float, 3> asShotWbMul_{1.0f, 1.0f, 1.0f};
    bool asShotWbValid_ = false;
    bool bayerSource_ = false;
    bool xTransSource_ = false;
    RawCfaKind cfaKind_ = RawCfaKind::Unknown;
    bool supportsCaptureSharpeningSource_ = false;
    bool supportsDualDemosaicSource_ = false;
    RAWCaptureSharpeningReport lastCaptureSharpening_;
    RAWDualDemosaicReport lastDualDemosaic_;
    RAWInputProfileReport lastInputProfile_;
    ProfileCompatibilitySnapshot profileSourceSnapshot_;
    DualDemosaicRun lastDualRun_;
    // 每张照片的双去马赛克噪声参数，按 dcraw 请求区分；换照片或重新解包时清空。
    std::vector<std::pair<DualNoiseKey, dual_demosaic::NoiseParams>> dualNoise_;
    bool sourceReady_ = false;
    bool cameraHDRInspected_ = false;
    bool sourceUnpacked_ = false;
    bool identificationCameraWB_ = false;
    bool identificationAutoWB_ = false;
    bool fujiRotate_ = false;
    bool sdkStage3_ = false;
    bool usedDngSdk_ = false;
    LensCorrectionReport lensReport_;
    int width_ = 0;
    int height_ = 0;
    std::pair<int, int> nativeOutputSize_{};
    ColorSpace outputSpace_ = ColorSpace::sRGB;
    float previewExposureEV_ = 0;
    float baselineExposureEV_ = 0;
    float metadataExposureEV_ = 0;
    RAWBayerSource bayerMetadata_;
    std::array<float, 4> bayerDaylightWB_{};
    bool bayerMetadataReady_ = false;
    RAWBayerSource cfaMetadata_;
    std::array<float, 4> cfaDaylightWB_{};
    bool cfaMetadataReady_ = false;
};

// ============================================================================
// RAWProcessor Implementation
// ============================================================================

namespace {
using RoiHighlightFn = std::function<ErrorCode(
    const RAWProcessOptions&,
    ImageData&,
    const std::function<void(uint64_t)>&,
    detail::BayerHighlightProtectionStats&)>;

std::mutex& processorRegistryMutex() {
    static std::mutex mtx;
    return mtx;
}
std::unordered_map<const RAWProcessor*, RoiHighlightFn>& processorRegistry() {
    static std::unordered_map<const RAWProcessor*, RoiHighlightFn> map;
    return map;
}
} // namespace

RAWProcessor::RAWProcessor() : RAWProcessor(false) {}
RAWProcessor::RAWProcessor(bool legacySonyCrop) : pImpl_(std::make_unique<Impl>(legacySonyCrop)) {
    Impl* rawImpl = pImpl_.get();
    std::lock_guard<std::mutex> lock(processorRegistryMutex());
    processorRegistry().emplace(this, [rawImpl](
        const RAWProcessOptions& options,
        ImageData& hdrOutput,
        const std::function<void(uint64_t)>& admitBytes,
        detail::BayerHighlightProtectionStats& stats) {
        return rawImpl->applyCameraAIHighlightProtectionROI(options, hdrOutput, admitBytes, stats);
    });
}

RAWProcessor::~RAWProcessor() {
    std::lock_guard<std::mutex> lock(processorRegistryMutex());
    processorRegistry().erase(this);
}

ErrorCode RAWProcessor::loadFile(const std::string& filepath) {
    return pImpl_->loadFile(filepath);
}
ErrorCode RAWProcessor::loadFile(const std::string& filepath, X3fMode mode) {
    return pImpl_->loadFile(filepath, mode);
}

ErrorCode RAWProcessor::inspectFile(const std::string& filepath) {
    return pImpl_->inspectFile(filepath);
}

ProbeSizeResult RAWProcessor::probeOutputSize(const std::string& filepath, bool legacySonyCrop,
                                              uint32_t& width, uint32_t& height, X3fMode x3fMode) {
    width = 0;
    height = 0;
    if (filepath.empty() || filepath.find('\0') != std::string::npos) return ProbeSizeResult::OpenFailed;
    auto canOpenInput = [&]() -> bool {
#ifdef _WIN32
        std::ifstream testStream(std::filesystem::u8path(filepath), std::ios::binary);
#else
        std::ifstream testStream(filepath, std::ios::binary);
#endif
        return static_cast<bool>(testStream);
    };
    if (!canOpenInput()) return ProbeSizeResult::OpenFailed;
    // Normal X3F uses x3f-bridge CAMF KeepImageArea, which differs from LibRaw foveon_data.
    if (x3fMode == X3fMode::Normal && hasX3fSignature(filepath)) {
        return ProbeSizeResult::DeferredPostDecode;
    }
    auto raw = std::make_unique<LibRaw>();
    if (legacySonyCrop) raw->imgdata.rawparams.options |= kLegacySonyCrop;
    RawCancellationScope cancellation(*raw);
    const int status = openRawFile(*raw, filepath);
    if (status == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
    if (status != LIBRAW_SUCCESS) {
        return (status == LIBRAW_IO_ERROR && !canOpenInput())
            ? ProbeSizeResult::OpenFailed
            : ProbeSizeResult::Unsupported;
    }
    const char* decoder = raw->unpack_function_name();
    // JPEG XL DNG applies ActiveArea/DefaultUserCrop/Stage3 opcodes during DNG SDK unpack; verify post-decode.
    if (decoder && std::strcmp(decoder, "jxl_dng_load_raw_placeholder()") == 0) {
        return ProbeSizeResult::DeferredPostDecode;
    }
    raw->adjust_to_raw_inset_crop(3);
    int outWidth = 0, outHeight = 0, colors = 0, bps = 0;
    raw->get_mem_image_format(&outWidth, &outHeight, &colors, &bps);
    if (outWidth <= 0 || outHeight <= 0) return ProbeSizeResult::DeferredPostDecode;
    width = static_cast<uint32_t>(outWidth);
    height = static_cast<uint32_t>(outHeight);
    return ProbeSizeResult::Probed;
}

ErrorCode RAWProcessor::sonyFramingChanged(const std::string& filepath, bool& changed) {
    changed = false;
    auto raw = std::make_unique<LibRaw>();
    RawCancellationScope cancellation(*raw);
    auto open = [&] {
        const int status = openRawFile(*raw, filepath);
        if (status == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        return status;
    };
    auto status = open();
    if (status != LIBRAW_SUCCESS) return decodeError(status);
    if (raw->imgdata.idata.dng_version || raw->imgdata.idata.maker_index != LIBRAW_CAMERAMAKER_Sony)
        return ErrorCode::Success;
    auto inset = [&] {
        raw->adjust_to_raw_inset_crop(3);
        const auto& sizes = raw->imgdata.sizes;
        return std::array{sizes.left_margin, sizes.top_margin, sizes.width, sizes.height};
    };
    const auto full = inset();
    raw->recycle();
    raw->imgdata.rawparams.options |= kLegacySonyCrop;
    status = open();
    if (status != LIBRAW_SUCCESS) return decodeError(status);
    changed = full != inset();
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::inspectCameraHDR(const std::string& filepath, int& width, int& height, uint64_t& sensorPixels) {
    return pImpl_->inspectCameraHDR(filepath, width, height, sensorPixels);
}

bool RAWProcessor::supportsHDRCameraProfile(const HDRCameraProfile& profile) const {
    return pImpl_->supportsHDRCameraProfile(profile);
}

bool RAWProcessor::supportsCameraInputProfile(const CameraInputProfile& profile,
                                              CameraInputProfileError* reason) const {
    return pImpl_->supportsCameraInputProfile(profile, reason);
}

ErrorCode RAWProcessor::unpackInspectedCameraHDR() {
    return pImpl_->unpackInspectedCameraHDR();
}

ErrorCode RAWProcessor::process(const RAWProcessOptions& options, ImageData& output) {
    return pImpl_->process(options, output);
}

ErrorCode RAWProcessor::estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV) {
    return pImpl_->estimatePreviewExposure(options, outBaselineEV);
}

bool RAWProcessor::isDisplayReferred() const { return pImpl_->isDisplayReferred(); }
const std::string& RAWProcessor::getLastError() const { return pImpl_->getLastError(); }

ErrorCode RAWProcessor::readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    return pImpl_->readBayerSource(options, output);
}
bool RAWProcessor::getBayerMetadata(RAWBayerSource& output) const { return pImpl_->getBayerMetadata(output); }
ErrorCode RAWProcessor::readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    return pImpl_->readCfaSource(options, output);
}
bool RAWProcessor::getCfaMetadata(RAWBayerSource& output) const { return pImpl_->getCfaMetadata(output); }

int RAWProcessor::getWidth() const {
    return pImpl_->getWidth();
}

int RAWProcessor::getHeight() const {
    return pImpl_->getHeight();
}

std::pair<int, int> RAWProcessor::getNativeOutputSize() const { return pImpl_->getNativeOutputSize(); }

std::string RAWProcessor::getCameraMake() const {
    return pImpl_->getCameraMake();
}

std::string RAWProcessor::getCameraModel() const {
    return pImpl_->getCameraModel();
}

ColorSpace RAWProcessor::getNativeColorSpace() const {
    return pImpl_->getNativeColorSpace();
}

float RAWProcessor::getPreviewExposureEV() const {
    return pImpl_->getPreviewExposureEV();
}

float RAWProcessor::getBaselineExposureEV() const { return pImpl_->getBaselineExposureEV(); }
float RAWProcessor::getMetadataExposureEV() const { return pImpl_->getMetadataExposureEV(); }
float RAWProcessor::getFocalLength35mm() const { return pImpl_->getFocalLength35mm(); }
bool RAWProcessor::getAsShotWhiteBalance(float& temperature, float& tint) const {
    return pImpl_->getAsShotWhiteBalance(temperature,tint);
}

bool RAWProcessor::getAsShotWhiteBalanceMultipliers(float multipliers[3]) const {
    return pImpl_->getAsShotWhiteBalanceMultipliers(multipliers);
}

bool RAWProcessor::computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3]) const {
    return pImpl_->computeTemperatureWhiteBalanceMultipliers(temperature, tint, multipliers);
}

bool RAWProcessor::computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3],
                                                             const CameraInputProfile* inputProfile) const {
    if (!inputProfile) {
        return computeTemperatureWhiteBalanceMultipliers(temperature, tint, multipliers);
    }
    if (!multipliers) return false;
    float mul4[4]{};
    if (!computeInputProfileWhiteBalance(*inputProfile, temperature, tint, mul4)) return false;
    multipliers[0] = mul4[0];
    multipliers[1] = mul4[1];
    multipliers[2] = mul4[2];
    return true;
}

bool RAWProcessor::getLastAppliedWhiteBalanceMultipliers(float multipliers[3]) const {
    return pImpl_->getLastAppliedWhiteBalanceMultipliers(multipliers);
}

bool RAWProcessor::getCameraToSrgbMatrix(float matrix[3][3]) const {
    return pImpl_->getCameraToSrgbMatrix(matrix);
}

bool RAWProcessor::supportsNoiseReduction() const {
    return pImpl_->supportsNoiseReduction();
}

RawCfaKind RAWProcessor::getCfaKind() const {
    return pImpl_->getCfaKind();
}

bool RAWProcessor::supportsCaptureSharpeningSource() const {
    return pImpl_->supportsCaptureSharpeningSource();
}

bool RAWProcessor::supportsCameraHDRCaptureSharpening() const {
    return pImpl_->supportsCameraHDRCaptureSharpening();
}

bool RAWProcessor::supportsDualDemosaicSource() const {
    return pImpl_->supportsDualDemosaicSource();
}

ErrorCode RAWProcessor::readLensMetadata(const std::string& filepath, LensMetadata& metadata) {
    metadata = {};
    auto processor = std::make_unique<LibRaw>();
    const int result = openRawFile(*processor, filepath);
    if (result != LIBRAW_SUCCESS) return result == LIBRAW_IO_ERROR ? ErrorCode::FileNotFound : ErrorCode::InvalidFormat;
    metadata = lensMetadata(*processor);
    return ErrorCode::Success;
}

LensCorrectionReport RAWProcessor::getLensCorrectionReport() const { return pImpl_->getLensCorrectionReport(); }
RAWCaptureSharpeningReport RAWProcessor::getCaptureSharpeningReport() const { return pImpl_->getCaptureSharpeningReport(); }
RAWDualDemosaicReport RAWProcessor::getDualDemosaicReport() const { return pImpl_->getDualDemosaicReport(); }
RAWInputProfileReport RAWProcessor::getInputProfileReport() const { return pImpl_->getInputProfileReport(); }

bool RAWProcessor::getCameraColorMatrix(float matrix[3][3]) const {
    return pImpl_->getCameraColorMatrix(matrix);
}

bool RAWProcessor::getLastRgbCam(float matrix[3][3]) const {
    return pImpl_->getLastRgbCam(matrix);
}

bool RAWProcessor::getLastWbUsed(float multipliers[3]) const {
    return pImpl_->getLastWbUsed(multipliers);
}

bool RAWProcessor::getWhiteBalanceCalibration(
    double first[3][3],
    double second[3][3],
    double& firstTemperature,
    double& secondTemperature
) const {
    return pImpl_->getWhiteBalanceCalibration(first, second, firstTemperature, secondTemperature);
}

namespace detail {
namespace {
thread_local BayerHighlightProtectionStats tlsLastHighlightStats;
} // namespace

ErrorCode applyCameraAIHighlightProtectionROI(
    RAWProcessor& processor,
    const RAWProcessOptions& optionsWithOverride,
    ImageData& hdrOutput,
    const std::function<void(uint64_t)>& admitBytes,
    BayerHighlightProtectionStats* stats
) {
    RoiHighlightFn fn;
    {
        std::lock_guard<std::mutex> lock(processorRegistryMutex());
        const auto found = processorRegistry().find(&processor);
        if (found != processorRegistry().end()) fn = found->second;
    }
    if (!fn) return ErrorCode::InvalidFormat;
    BayerHighlightProtectionStats localStats;
    const ErrorCode status = fn(optionsWithOverride, hdrOutput, admitBytes, localStats);
    tlsLastHighlightStats = localStats;
    if (stats) *stats = localStats;
    return status;
}

BayerHighlightProtectionStats lastCameraAIHighlightProtectionStats() {
    return tlsLastHighlightStats;
}

void setDualDemosaicTrace(DualDemosaicTrace* trace) {
    tlsDualTrace = trace;
}
} // namespace detail

// ============================================================================
// ImageEncoder Implementation
// ============================================================================

} // namespace sony2fuji
#include "core/icc_profiles.h"
#include "core/tiff_encoder.h"
namespace sony2fuji {

uint8_t ImageEncoder::floatToUint8(float value) {
    value = std::max(0.0f, std::min(1.0f, value));
    return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

uint16_t ImageEncoder::floatToUint16(float value) {
    value = std::max(0.0f, std::min(1.0f, value));
    return static_cast<uint16_t>(value * 65535.0f + 0.5f);
}

ErrorCode ImageEncoder::saveImage(
    const ImageData& image,
    const std::string& filepath,
    OutputFormat format,
    int quality
) {
    return saveImage(image, filepath, format, quality, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::saveImage(
    const ImageData& image,
    const std::string& filepath,
    OutputFormat format,
    int quality,
    ExportColorSpace colorSpace
) {
    switch (format) {
        case OutputFormat::JPEG:
            return saveJPEG(image, filepath, quality, colorSpace);
        case OutputFormat::PNG:
            return savePNG(image, filepath, nullptr, colorSpace);
        case OutputFormat::DNG:
            if (colorSpace != ExportColorSpace::sRGB) return ErrorCode::Unsupported;
            return saveRenderedDNG(image, filepath);
        case OutputFormat::TIFF: {
            TiffWriteOptions tiffOpts;
            tiffOpts.compression = TiffCompression::Deflate;
            tiffOpts.colorSpace = colorSpace;
            const TiffWriteStatus st = writeTiff16FromImageData(
                std::filesystem::u8path(filepath), image, tiffOpts);
            switch (st) {
                case TiffWriteStatus::Ok: return ErrorCode::Success;
                case TiffWriteStatus::Cancelled: throw ProcessingCancelled();
                case TiffWriteStatus::InvalidArgument: return ErrorCode::InvalidFormat;
                case TiffWriteStatus::Unsupported: return ErrorCode::Unsupported;
                case TiffWriteStatus::OutOfMemory: return ErrorCode::OutOfMemory;
                case TiffWriteStatus::PreCommitRejected:
                case TiffWriteStatus::IoError:
                default: return ErrorCode::IOError;
            }
        }
        default:
            return ErrorCode::InvalidFormat;
    }
}

namespace {

const std::vector<uint8_t>& cachedIccProfileBytes(ExportColorSpace cs) {
    static const std::vector<uint8_t> kSrgb = iccProfileBytes(ExportColorSpace::sRGB);
    static const std::vector<uint8_t> kP3 = iccProfileBytes(ExportColorSpace::DisplayP3);
    static const std::vector<uint8_t> kAdobe = iccProfileBytes(ExportColorSpace::AdobeRGB);
    static const std::vector<uint8_t> kProPhoto = iccProfileBytes(ExportColorSpace::ProPhotoRGB);
    switch (cs) {
        case ExportColorSpace::DisplayP3: return kP3;
        case ExportColorSpace::AdobeRGB: return kAdobe;
        case ExportColorSpace::ProPhotoRGB: return kProPhoto;
        case ExportColorSpace::sRGB:
        default:
            return kSrgb;
    }
}

// libjpeg-turbo 扫描线编码器：写入 EncodedStagingFile 的暂存 FILE（stdio 目标管理器），
// 取消信号在扫描线边界即时中止（ProcessingCancelled 沿栈展开，析构删 .tmp），
// ERREXIT 经 setjmp 分类为 IO/内存/处理错误；流式写出，无整帧偏移量索引。
struct TurboJpegEncoder {
    jpeg_compress_struct codec{};
    jpeg_error_mgr manager{};
    std::jmp_buf jump{};
    std::FILE* file = nullptr;
    bool outOfMemory = false;

    explicit TurboJpegEncoder(std::FILE* destination) : file(destination) {}
    ~TurboJpegEncoder() { jpeg_destroy_compress(&codec); }

    static void fail(j_common_ptr codec) {
        auto* self = reinterpret_cast<TurboJpegEncoder*>(
            reinterpret_cast<char*>(codec->err) - offsetof(TurboJpegEncoder, manager));
        self->outOfMemory = codec->err->msg_code == JERR_OUT_OF_MEMORY;
        std::longjmp(self->jump, 1);
    }

    // 返回 false 表示 libjpeg 报错：按 outOfMemory 或 FILE 错误位分类。
    bool encode(int width, int height, const uint8_t* data, int quality, ExportColorSpace colorSpace) {
        const auto& icc = cachedIccProfileBytes(colorSpace);
        if (icc.empty()) return false;
        codec.err = jpeg_std_error(&manager);
        manager.error_exit = &TurboJpegEncoder::fail;
        if (setjmp(jump) != 0) return false;
        jpeg_create_compress(&codec);
        jpeg_stdio_dest(&codec, file);
        codec.image_width = static_cast<JDIMENSION>(width);
        codec.image_height = static_cast<JDIMENSION>(height);
        codec.input_components = 3;
        codec.in_color_space = JCS_RGB;
        jpeg_set_defaults(&codec);
        const int effectiveQuality = std::clamp(quality, 1, 100);
        // 基线表，与旧 stb 写出同语义。
        jpeg_set_quality(&codec, effectiveQuality, TRUE);
        // stb 参考语义：q<=90 用 4:2:0，q>90 用 4:4:4；对齐采样因子，
        // 避免高质量导出的色彩细节相对旧管线回退。
        const bool subsample = effectiveQuality <= 90;
        codec.comp_info[0].h_samp_factor = subsample ? 2 : 1;
        codec.comp_info[0].v_samp_factor = subsample ? 2 : 1;
        for (int component = 1; component < codec.num_components; ++component) {
            codec.comp_info[component].h_samp_factor = 1;
            codec.comp_info[component].v_samp_factor = 1;
        }
        jpeg_start_compress(&codec, TRUE);
        jpeg_write_icc_profile(&codec, icc.data(), static_cast<unsigned int>(icc.size()));
        // 行首指针用 size_t 步长：>2GiB 输入缓冲（约 715.8MP 上限 × 3B）无 int 溢出。
        const size_t rowBytes = static_cast<size_t>(width) * 3u;
        while (codec.next_scanline < static_cast<JDIMENSION>(height)) {
            checkProcessingCancellation();
            JSAMPROW row = const_cast<JSAMPLE*>(data) + static_cast<size_t>(codec.next_scanline) * rowBytes;
            jpeg_write_scanlines(&codec, &row, 1);
        }
        jpeg_finish_compress(&codec);
        return true;
    }
};

} // namespace
static_assert(JPEG_MAX_DIMENSION == 65500, "libjpeg-turbo dimension ceiling matches SDR JPEG contract");
ErrorCode ImageEncoder::saveJPEG(
    const ImageData& image,
    const std::string& filepath,
    int quality
) {
    return saveJPEG(image, filepath, quality, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::saveJPEG(
    const ImageData& image,
    const std::string& filepath,
    int quality,
    ExportColorSpace colorSpace
) {
    if (!validExportColorSpace(colorSpace)) {
        return ErrorCode::InvalidFormat;
    }
    if (filepath.empty() || filepath.find('\0') != std::string::npos ||
        image.width <= 0 || image.height <= 0 ||
        image.width > 65500 || image.height > 65500 ||
        image.pixels.empty() ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return ErrorCode::ProcessingError;
    }

    const uint64_t rgbBytes =
        static_cast<uint64_t>(image.width) * static_cast<uint64_t>(image.height) * 3u;
    if (rgbBytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return ErrorCode::ProcessingError;
    }

    std::filesystem::path destination;
    try {
#ifdef _WIN32
        destination = std::filesystem::u8path(filepath);
#else
        destination = std::filesystem::path(filepath);
#endif
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }

    std::error_code directoryError;
    if (!destination.has_filename() || std::filesystem::is_directory(destination, directoryError)) {
        std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
        return ErrorCode::IOError;
    }

    try {
        const size_t pixelCount =
            static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
        std::vector<uint8_t> data(pixelCount * 3);

        parallelRowRanges(image.height, image.width, [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(image.width);
                for (int x = 0; x < image.width; ++x) {
                    const size_t index = rowBase + static_cast<size_t>(x);
                    const auto& pixel = image.pixels[index];
                    data[index * 3 + 0] = quantizeFloatToUint8Dithered(pixel.r, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    data[index * 3 + 1] = quantizeFloatToUint8Dithered(pixel.g, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                    data[index * 3 + 2] = quantizeFloatToUint8Dithered(pixel.b, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                }
            }
        });

        AtomicOutputOptions txOptions;
        txOptions.stagingPrefix = ".rawlab-jpeg";
        txOptions.modePolicy = OutputModePolicy::PreserveDestinationOrUmask;
        txOptions.rejectSymlinkTarget = false;
        txOptions.syncFile = true;
        AtomicOutputTransaction staging(destination, txOptions);
        std::FILE* stagingFile = nullptr;
        if (staging.begin() != AtomicOutputStatus::Ok || !(stagingFile = staging.openStdioWrite())) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            return ErrorCode::IOError;
        }

        TurboJpegEncoder encoder(stagingFile);
        if (!encoder.encode(image.width, image.height, data.data(), quality, colorSpace)) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            if (encoder.outOfMemory) return ErrorCode::OutOfMemory;
            return std::ferror(stagingFile) != 0 ? ErrorCode::IOError : ErrorCode::ProcessingError;
        }
        // 提交点：编码完成后、替换目标文件之前再看一次取消。
        checkProcessingCancellation();
        if (staging.commit() != AtomicOutputStatus::Ok) {
            std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
            return ErrorCode::IOError;
        }
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        std::cerr << "保存 JPEG 失败: " << filepath << std::endl;
        return ErrorCode::IOError;
    }

    std::cout << "成功保存: " << filepath << std::endl;
    return ErrorCode::Success;
}

ErrorCode ImageEncoder::savePNG(
    const ImageData& image,
    const std::string& filepath,
    const PngMetadata* metadata
) {
    return savePNG(image, filepath, metadata, ExportColorSpace::sRGB);
}

ErrorCode ImageEncoder::savePNG(
    const ImageData& image,
    const std::string& filepath,
    const PngMetadata* metadata,
    ExportColorSpace colorSpace
) {
    if (!validExportColorSpace(colorSpace)) {
        return ErrorCode::InvalidFormat;
    }
    if (filepath.empty() || filepath.find('\0') != std::string::npos ||
        image.width <= 0 || image.height <= 0 ||
        image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return ErrorCode::ProcessingError;
    }

    const uint64_t rowBytes64 = static_cast<uint64_t>(image.width) * 3u * sizeof(uint16_t);
    if (rowBytes64 > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
        return ErrorCode::OutOfMemory;
    }

    std::filesystem::path destination;
    try {
#ifdef _WIN32
        destination = std::filesystem::u8path(filepath);
#else
        destination = std::filesystem::path(filepath);
#endif
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }
    std::error_code directoryError;
    if (!destination.has_filename() || std::filesystem::is_directory(destination, directoryError)) {
        return ErrorCode::IOError;
    }

    try {
        AtomicOutputOptions txOptions;
        txOptions.stagingPrefix = ".rawlab-png";
        txOptions.modePolicy = OutputModePolicy::PreserveDestinationOrUmask;
        txOptions.rejectSymlinkTarget = false;
        txOptions.syncFile = true;
        AtomicOutputTransaction staging(destination, txOptions);
        std::FILE* stagingFile = nullptr;
        if (staging.begin() != AtomicOutputStatus::Ok || !(stagingFile = staging.openStdioWrite())) {
            return ErrorCode::IOError;
        }

        struct SpngEncoderGuard {
            spng_ctx* ctx = nullptr;
            explicit SpngEncoderGuard(spng_ctx* c) : ctx(c) {}
            ~SpngEncoderGuard() {
                if (ctx) spng_ctx_free(ctx);
            }
        };
        spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
        if (!ctx) return ErrorCode::OutOfMemory;
        SpngEncoderGuard ctxGuard(ctx);

        auto mapSpngError = [&](int err) -> ErrorCode {
            if (std::ferror(stagingFile) != 0) return ErrorCode::IOError;
            if (err == SPNG_EMEM) return ErrorCode::OutOfMemory;
            return ErrorCode::ProcessingError;
        };

        if (int err = spng_set_png_file(ctx, stagingFile); err != 0) {
            return mapSpngError(err);
        }

        spng_ihdr ihdr{};
        ihdr.width = static_cast<uint32_t>(image.width);
        ihdr.height = static_cast<uint32_t>(image.height);
        ihdr.bit_depth = 16;
        ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
        if (int err = spng_set_ihdr(ctx, &ihdr); err != 0) {
            return mapSpngError(err);
        }

        if (int err = spng_set_option(ctx, SPNG_FILTER_CHOICE, SPNG_FILTER_CHOICE_SUB); err != 0) {
            return mapSpngError(err);
        }
        if (int err = spng_set_option(ctx, SPNG_IMG_COMPRESSION_LEVEL, 1); err != 0) {
            return mapSpngError(err);
        }

        std::vector<uint8_t> pngIccStorage;
        const std::vector<uint8_t>* customIcc = (metadata && !metadata->iccProfile.empty())
            ? &metadata->iccProfile
            : nullptr;
        const char* customProfileName = (metadata && !metadata->iccProfileName.empty())
            ? metadata->iccProfileName.c_str()
            : "ICC Profile";
        if (!applyPngColorProfile(ctx, colorSpace, pngIccStorage, customIcc, customProfileName)) {
            return ErrorCode::ProcessingError;
        }

        if (metadata && !metadata->exif.empty()) {
            spng_exif exif{};
            exif.length = metadata->exif.size();
            exif.data = reinterpret_cast<char*>(const_cast<uint8_t*>(metadata->exif.data()));
            if (int err = spng_set_exif(ctx, &exif); err != 0) {
                return mapSpngError(err);
            }
        }

        if (int err = spng_encode_image(
                ctx, nullptr, 0, SPNG_FMT_PNG, SPNG_ENCODE_PROGRESSIVE | SPNG_ENCODE_FINALIZE);
            err != 0) {
            return mapSpngError(err);
        }

        std::vector<uint16_t> row(static_cast<size_t>(image.width) * 3u);
        const size_t rowBytes = static_cast<size_t>(rowBytes64);
        constexpr size_t kCancelCheckPixels = 65536;
        size_t pixelsSinceCheck = 0;
        for (int y = 0; y < image.height; ++y) {
            pixelsSinceCheck += static_cast<size_t>(image.width);
            if (pixelsSinceCheck >= kCancelCheckPixels) {
                pixelsSinceCheck = 0;
                checkProcessingCancellation();
            }
            for (int x = 0; x < image.width; ++x) {
                const auto& p = image.at(x, y);
                const size_t base = static_cast<size_t>(x) * 3u;
                row[base + 0] = floatToUint16(p.r);
                row[base + 1] = floatToUint16(p.g);
                row[base + 2] = floatToUint16(p.b);
            }
            const int err = spng_encode_row(ctx, row.data(), rowBytes);
            const bool lastRow = (y == image.height - 1);
            const bool rowOk = lastRow ? (err == SPNG_EOI || err == 0) : (err == 0);
            if (!rowOk) {
                return mapSpngError(err);
            }
        }

        if (std::fflush(stagingFile) != 0 || std::ferror(stagingFile) != 0) {
            return ErrorCode::IOError;
        }
        // 提交点：编码完成后、替换目标文件之前再看一次取消。
        checkProcessingCancellation();
        if (staging.commit() != AtomicOutputStatus::Ok) return ErrorCode::IOError;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    } catch (...) {
        return ErrorCode::IOError;
    }

    return ErrorCode::Success;
}

} // namespace sony2fuji
