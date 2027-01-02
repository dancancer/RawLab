#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "codecs/raw/raw_focal_length.h"
#include "base/demosaic_counter.h"
#include "base/cpu_executor.h"
#include "base/scene_exposure.h"
#include "sony2fuji/processing_version.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace sony2fuji {

namespace {
thread_local detail::DualDemosaicTrace* tlsDualTrace = nullptr;
thread_local detail::BayerHighlightProtectionStats tlsLastHighlightStats;
thread_local uint64_t* gActiveDemosaicCounter = nullptr;

void copyPixels(uint16_t (*target)[4], const uint16_t (*source)[4], size_t pixels) {
    CpuExecutor::parallelForRanges(pixels, size_t(1) << 18, [&](size_t first, size_t last) {
        std::memcpy(target + first, source + first, (last - first) * sizeof(*source));
    });
}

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
}

namespace detail {
DualDemosaicTrace* currentDualDemosaicTrace() {
    return tlsDualTrace;
}

void setDualDemosaicTrace(DualDemosaicTrace* trace) {
    tlsDualTrace = trace;
}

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
}

void configureLibRawConcurrency() {
    static std::once_flag hookOnce;
    std::call_once(hookOnce, []() {
        rawlab_libraw_set_parallel_for(&CpuExecutor::parallelForC);
    });
    rawlab_libraw_set_max_threads(CpuExecutor::budget());
}

void RawLabLibRaw::setDualDemosaic(DualDemosaicRun* run) {
    dual_ = run;
    callbacks.interpolate_bayer_cb = run ? &RawLabLibRaw::interpolateBayer : nullptr;
}

void RawLabLibRaw::interpolateBayer(void* context) {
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

void RawLabLibRaw::rememberActiveArea(void* context) {
    auto* self = static_cast<RawLabLibRaw*>(static_cast<LibRaw*>(context));
    const auto& sizes = self->imgdata.sizes;
    self->activeArea_ = {sizes.left_margin, sizes.top_margin, sizes.width, sizes.height};
}

void RawLabLibRaw::reportProgress(int step, int steps) {
    if (callbacks.progress_cb &&
        callbacks.progress_cb(callbacks.progresscb_data, LIBRAW_PROGRESS_INTERPOLATE, step, steps) != 0)
        throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
}

void RawLabLibRaw::dualInterpolate() {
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
    dual_demosaic::CameraView view;
    view.width = width;
    view.height = height;
    const float green = imgdata.color.pre_mul[1];
    const bool validUnits = std::isfinite(green) && green > 0;
    for (int d = 0; d < 3; ++d)
        for (int c = 0; c < 3; ++c)
            view.toRgb[d][c] = validUnits ? imgdata.color.rgb_cam[d][c] / (65535.f * green) : 0.f;
    auto* trace = detail::currentDualDemosaicTrace();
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
    std::unique_ptr<uint16_t[][4]> other(new uint16_t[pixels][4]);
    reportProgress(0, 4);
    copyPixels(other.get(), imgdata.image, pixels);
    reportProgress(1, 4);
    phase(detail::DualDemosaicTrace::Phase::Vng);
    vng_interpolate();
    reportProgress(2, 4);
    view.pixels = imgdata.image;
    if (!run.haveParams) {
        if (!run.fullFrame) throw LIBRAW_EXCEPTION_DECODE_RAW;
        estimate();
    }
    reportProgress(3, 4);
    phase(detail::DualDemosaicTrace::Phase::Aahd);
    {
        struct ImagePtrGuard {
            uint16_t (*&slot)[4];
            uint16_t (*saved)[4];
            ~ImagePtrGuard() { slot = saved; }
        } imagePtrGuard{imgdata.image, imgdata.image};
        imgdata.image = other.get();
        aahd_interpolate();
    }
    reportProgress(4, 4);
    phase(detail::DualDemosaicTrace::Phase::Blend);
    dual_demosaic::WeightRowSink sink;
    if (trace && trace->keepPixels) {
        record.weights.resize(pixels);
        sink = [&](int y, const float* weights) {
            std::copy(weights, weights + width, record.weights.begin() + ptrdiff_t(size_t(y) * size_t(width)));
        };
    }
    dual_demosaic::blendIntoVng(imgdata.image, other.get(), view, run.params, dual_demosaic::kDefaultBandRows,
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

RAWProcessor::Impl::Impl(bool legacySonyCrop)
    : rawProcessor_(std::make_unique<RawLabLibRaw>()), legacySonyCrop_(legacySonyCrop) {
    configureLibRawConcurrency();
    if (legacySonyCrop) rawProcessor_->imgdata.rawparams.options |= kLegacySonyCrop;
}

RAWProcessor::Impl::~Impl() {
    if (rawProcessor_) {
        rawProcessor_->recycle();
        rawProcessor_->set_dng_host(nullptr);
        rawProcessor_.reset();
    }
}

void RAWProcessor::Impl::invalidateState() {
    captureCache_.reset();
    cameraHDRInspected_ = false;
    inspectedCameraHDRWidth_ = 0;
    inspectedCameraHDRHeight_ = 0;
    x3fProcessor_.reset();
    displayReferred_ = false;
    lastError_.clear(); unpackFailureDetail_.clear(); unpackNotice_.clear();
    rawProcessor_->recycle();
    filepath_.clear();
    sourceReady_ = false;
    sourceUnpacked_ = false;
    profileSourceSnapshot_ = {};
    identificationCameraWB_ = false;
    identificationAutoWB_ = false;
    width_ = height_ = 0;
    fullIWidth_ = fullIHeight_ = 0;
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
    monochromeSource_ = false;
    cfaKind_ = RawCfaKind::Unknown;
    supportsCaptureSharpeningSource_ = false;
    supportsDualDemosaicSource_ = false;
    lastCaptureSharpening_ = {};
    focalPlaneExif_ = {};
    resolvedPixelPitchUm_ = 0.0f;
    exifAperture_ = 0.0f;
    lastDualDemosaic_ = {};
    lastDualRun_ = {};
    lastXTransDemosaic_ = {};
    lastXTransRun_ = {};
    cachedXTransCa_ = {};
    cachedXTransCaGreenScale_ = 1.0f;
    cachedXTransCaReady_ = false;
    dualNoise_.clear();
    previewExposureEV_ = 0;
    baselineExposureEV_ = 0;
    metadataExposureEV_ = 0;
    fujiRotate_ = false;
    sdkStage3_ = false;
    usedDngSdk_ = false;
    lensReport_ = {};
    gainMap_.reset();
    outputSpace_ = ColorSpace::sRGB;
    bayerMetadata_ = {}; bayerMetadataReady_ = false; bayerDaylightWB_ = {};
    cfaMetadata_ = {}; cfaMetadataReady_ = false; cfaDaylightWB_ = {};
}

bool RAWProcessor::Impl::dualDemosaicApplies(BayerDemosaicMethod method) const {
    return method == BayerDemosaicMethod::DualAAHDVNG &&
        detail::libRawBayerQuality(bayerSource_, fujiRotate_, method) == 12;
}

DualNoiseKey RAWProcessor::Impl::dualNoiseKey() const {
    const auto& params = rawProcessor_->imgdata.params;
    DualNoiseKey key;
    key.cameraWb = params.use_camera_wb;
    key.autoWb = params.use_auto_wb;
    key.fbdd = params.fbdd_noiserd;
    std::copy_n(params.user_mul, 4, key.userMul.begin());
    return key;
}

bool RAWProcessor::Impl::useCachedDualNoise(const DualNoiseKey& key, DualDemosaicRun& run) const {
    for (const auto& entry : dualNoise_) {
        if (!(entry.first == key)) continue;
        run.params = entry.second;
        run.haveParams = true;
        return true;
    }
    return false;
}

void RAWProcessor::Impl::rememberDualNoise(const DualNoiseKey& key, const dual_demosaic::NoiseParams& params) {
    dualNoise_.erase(std::remove_if(dualNoise_.begin(), dualNoise_.end(),
        [&](const auto& entry) { return entry.first == key; }), dualNoise_.end());
    dualNoise_.emplace_back(key, params);
    if (dualNoise_.size() > 4) dualNoise_.erase(dualNoise_.begin());
}

void RAWProcessor::Impl::reportDualDemosaic() {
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

int RAWProcessor::Impl::getWidth() const { return sourceReady_ ? width_ : 0; }
int RAWProcessor::Impl::getHeight() const { return sourceReady_ ? height_ : 0; }
std::pair<int, int> RAWProcessor::Impl::getNativeOutputSize() const { return nativeOutputSize_; }
std::string RAWProcessor::Impl::getCameraMake() const { return sourceReady_ ? cameraMake_ : std::string(); }
std::string RAWProcessor::Impl::getCameraModel() const { return sourceReady_ ? cameraModel_ : std::string(); }
ColorSpace RAWProcessor::Impl::getNativeColorSpace() const { return outputSpace_; }
float RAWProcessor::Impl::getPreviewExposureEV() const { return previewExposureEV_; }
float RAWProcessor::Impl::getBaselineExposureEV() const { return baselineExposureEV_; }
float RAWProcessor::Impl::getMetadataExposureEV() const { return metadataExposureEV_; }

float RAWProcessor::Impl::getFocalLength35mm() const {
    if (!sourceReady_ || !rawProcessor_) return 0.0f;
    return resolveRawFocalLength35mm(rawProcessor_->imgdata);
}

bool RAWProcessor::Impl::getAsShotWhiteBalance(float& temperature, float& tint) const {
    if (displayReferred_) return false;
    if (!whiteBalance_ || !whiteBalance_->available()) return false;
    temperature = whiteBalance_->asShot().temperature;
    tint = whiteBalance_->asShot().tint;
    return true;
}

bool RAWProcessor::Impl::getAsShotWhiteBalanceMultipliers(float multipliers[3]) const {
    if (displayReferred_ || !asShotWbValid_) return false;
    std::copy_n(asShotWbMul_.data(), 3, multipliers);
    return true;
}

bool RAWProcessor::Impl::computeTemperatureWhiteBalanceMultipliers(
    float temperature, float tint, float multipliers[3]
) const {
    if (displayReferred_ || !whiteBalance_) return false;
    float mul[4]{};
    if (!whiteBalance_->multipliers(temperature, tint, mul)) return false;
    std::copy_n(mul, 3, multipliers);
    return true;
}

bool RAWProcessor::Impl::getLastAppliedWhiteBalanceMultipliers(float multipliers[3]) const {
    if (displayReferred_ || !lastAppliedWbValid_) return false;
    std::copy_n(lastAppliedWbMul_.data(), 3, multipliers);
    return true;
}

bool RAWProcessor::Impl::getCameraToSrgbMatrix(float matrix[3][3]) const {
    if (displayReferred_ || !cameraToSrgbValid_) return false;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            matrix[row][col] = cameraToSrgb_[row][col];
    return true;
}

bool RAWProcessor::Impl::supportsNoiseReduction() const { return sourceReady_ && bayerSource_; }
RawCfaKind RAWProcessor::Impl::getCfaKind() const { return sourceReady_ ? cfaKind_ : RawCfaKind::Unknown; }
bool RAWProcessor::Impl::supportsCaptureSharpeningSource() const { return sourceReady_ && supportsCaptureSharpeningSource_; }

bool RAWProcessor::Impl::supportsCameraHDRCaptureSharpening() const {
    return cameraHDRInspected_ && !sdkStage3_ &&
        detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_) &&
        rawProcessor_ && !rawProcessor_->is_floating_point();
}

bool RAWProcessor::Impl::supportsDualDemosaicSource() const { return sourceReady_ && supportsDualDemosaicSource_; }
bool RAWProcessor::Impl::isDisplayReferred() const { return displayReferred_; }
bool RAWProcessor::Impl::isMonochrome() const { return sourceReady_ && monochromeSource_; }
const std::string& RAWProcessor::Impl::getLastError() const { return lastError_; }
LensCorrectionReport RAWProcessor::Impl::getLensCorrectionReport() const { return lensReport_; }
RAWCaptureSharpeningReport RAWProcessor::Impl::getCaptureSharpeningReport() const { return lastCaptureSharpening_; }
RAWDualDemosaicReport RAWProcessor::Impl::getDualDemosaicReport() const { return lastDualDemosaic_; }
RAWInputProfileReport RAWProcessor::Impl::getInputProfileReport() const { return lastInputProfile_; }

bool RAWProcessor::Impl::getCameraColorMatrix(float matrix[3][3]) const {
    if (!cameraColorMatrixValid_) return false;
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            matrix[row][col] = cameraColorMatrix_[row][col];
    return true;
}

bool RAWProcessor::Impl::getLastRgbCam(float matrix[3][3]) const {
    if (!lastCalibrationValid_) return false;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            matrix[row][col] = lastRgbCam_[row][col];
        }
    }
    return true;
}

bool RAWProcessor::Impl::getLastWbUsed(float multipliers[3]) const {
    if (!lastCalibrationValid_) return false;
    for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(lastWbUsed_[c]) || lastWbUsed_[c] <= 0.0f) return false;
        multipliers[c] = lastWbUsed_[c];
    }
    return true;
}

bool RAWProcessor::Impl::getWhiteBalanceCalibration(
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

ErrorCode RAWProcessor::Impl::estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV) {
    RawCancellationScope cancellationScope(*rawProcessor_);
    outBaselineEV = 0.0f;
    if (filepath_.empty() || !sourceReady_) return ErrorCode::FileNotFound;
    if (options.rawNoiseReduction < 0 || options.rawNoiseReduction > 2 ||
        (options.rawNoiseReduction > 0 && !supportsNoiseReduction()))
        return ErrorCode::InvalidFormat;
    if (!validBayerDemosaic(options.bayerDemosaic) || !validXTransDemosaic(options.xTransDemosaic)) return ErrorCode::InvalidFormat;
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
    DcrawProcessRequest dcrawRequest;
    dcrawRequest.whiteBalance = DcrawWhiteBalanceMode::Camera;
    dcrawRequest.halfSize = options.halfSize && bayerSource_ && options.rawNoiseReduction == 0;
    dcrawRequest.rawNoiseReduction = options.rawNoiseReduction;
    const ErrorCode runResult = runDcrawProcess(options, dcrawRequest, width, height, channels, green);
    if (runResult != ErrorCode::Success) return runResult;
    reportXTransDemosaic(options);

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
    const auto correction = cameraCorrection(options, width, height, channels,
        {data.color.pre_mul[0] / green, 1.0f, data.color.pre_mul[2] / green});
    float previewEV = 0.0f;
    outBaselineEV = measureBaselineEV(data.image, width, height, channels, cameraMatrix, scale,
        correction, nullptr, options, &previewEV);
    return ErrorCode::Success;
}

void RAWProcessor::Impl::snapshotGainMap() {
    gainMap_.reset();
    const auto& data = rawProcessor_->imgdata;
    if (!data.idata.dng_version || data.idata.is_foveon || data.rawdata.ioparams.fuji_width) return;
    // SDK 执行 Stage2 后图像已裁到 ActiveArea，边距从零算起。
    const bool stage2 = (data.process_warnings & LIBRAW_WARN_DNG_STAGE2_APPLIED) != 0;
    const auto& active = rawProcessor_->activeArea();
    const int activeLeft = stage2 ? 0 : active.left, activeTop = stage2 ? 0 : active.top;
    DngGainLayout layout;
    layout.activeWidth = active.width;
    layout.activeHeight = active.height;
    layout.left = data.sizes.left_margin - activeLeft;
    layout.top = data.sizes.top_margin - activeTop;
    layout.width = data.sizes.width;
    layout.height = data.sizes.height;
    layout.colors = data.idata.colors;
    layout.mosaic = data.idata.filters != 0;
    if (data.idata.colors == 3 && data.idata.filters > 1000) {
        for (int slot = 0; slot < 4; ++slot) {
            // COLOR 的行列从当前边距算起，换算只看奇偶。
            const int color = rawProcessor_->COLOR((slot / 2 + layout.top) & 1, (slot + layout.left) & 1);
            layout.bayer[slot] = color == 3 ? 1 : color;
        }
    }
    const auto bytes = [&](int list, bool alreadyApplied) {
        const auto& raw = data.color.dng_levels.rawopcodes[list];
        return alreadyApplied ? DngOpcodeBytes{} : DngOpcodeBytes{raw.data, raw.len};
    };
    // 缩小版 RAW 由 SDK 执行列表 2 时没有标志，所以只要用过 SDK 就不再乘一次。
    gainMap_ = DngGainMap::parse(bytes(1, stage2 || usedDngSdk_), bytes(2, sdkStage3_), layout);
}

std::shared_ptr<const DngGainMap> RAWProcessor::Impl::gainMapFor(const RAWProcessOptions& options) const {
    return usesDngGainMap(int64_t(options.processingVersion)) ? gainMap_ : nullptr;
}

CameraCorrection RAWProcessor::Impl::cameraCorrection(
    const RAWProcessOptions& options, int width, int height, int channels, const std::array<float, 3>& wbUsed
) const {
    auto gainMap = gainMapFor(options);
    // 非方形像素会被 LibRaw 拉伸，尺寸对不上时位置无从换算，按没有校正处理。
    if (gainMap && !(width == gainMap->width() && height == gainMap->height()) &&
        !(width == (gainMap->width() + 1) / 2 && height == (gainMap->height() + 1) / 2)) gainMap.reset();
    return CameraCorrection(options.lensDatabase, lensMetadata(*rawProcessor_, sdkStage3_), options.lensCorrection,
        width, height, channels, std::move(gainMap), wbUsed,
        lastXTransDemosaic_.redCaApplied, lastXTransDemosaic_.blueCaApplied);
}

float RAWProcessor::Impl::measureBaselineEV(
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    const float (*cameraMatrix)[4],
    float scale,
    const CameraCorrection& correction,
    const RAWBayerOverride* replacement,
    const RAWProcessOptions& options,
    float* outPreviewEV
) {
    float baseline = options.applyBaselineExposure ? sceneExposureEV(metadataExposureEV_) : 0;
    if (outPreviewEV) *outPreviewEV = 0;
    if (options.matchEmbeddedPreviewExposure) {
        auto* previewCache = currentPreviewExposureCache();
        auto preview = previewCache ? previewCache->getOrLoad(filepath_) : localPreviewCache_.getOrLoad(filepath_);
        if (!preview.empty()) {
            // 文件自带的校正只该提亮四角。相机预览未必校正过四角，把增益算进来会让整张变暗。
            std::vector<float> luminance;
            luminance.reserve(128 * 128);
            alignas(16) float coordinates[6];
            for (int y = 0; y < 128; ++y) for (int x = 0; x < 128; ++x) {
                const int row = (2 * y + 1) * height / 256;
                const int col = (2 * x + 1) * width / 256;
                if (correction.hasGeometry()) correction.map(col, row, 1, 1, coordinates);
                const auto p = sampleProcessedRGB(image, width, height, channels, cameraMatrix, scale,
                    correction, replacement, /*applyFileGains=*/false, row, col, correction.hasGeometry() ? coordinates : nullptr);
                luminance.push_back(std::max(0.0f, .2126f * p.r + .7152f * p.g + .0722f * p.b));
            }
            bool matched = false;
            const auto estimate = options.matchPreviewAfterDisplay ? estimatePreviewDisplayExposureEV : estimatePreviewExposureEV;
            const float matchedEV = estimate(std::move(luminance), std::move(preview), &matched);
            if (outPreviewEV) *outPreviewEV = matchedEV;
            if (matched) baseline = matchedEV;
        }
    }
    return baseline;
}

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

ErrorCode RAWProcessor::loadFile(const std::string& filepath) { return pImpl_->loadFile(filepath); }
ErrorCode RAWProcessor::loadFile(const std::string& filepath, X3fMode mode) { return pImpl_->loadFile(filepath, mode); }
ErrorCode RAWProcessor::inspectFile(const std::string& filepath) { return pImpl_->inspectFile(filepath); }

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

ErrorCode RAWProcessor::unpackInspectedCameraHDR() { return pImpl_->unpackInspectedCameraHDR(); }
ErrorCode RAWProcessor::process(const RAWProcessOptions& options, ImageData& output) {
    return pImpl_->process(options, output);
}
ErrorCode RAWProcessor::estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV) {
    return pImpl_->estimatePreviewExposure(options, outBaselineEV);
}

bool RAWProcessor::isDisplayReferred() const { return pImpl_->isDisplayReferred(); }
bool RAWProcessor::isMonochrome() const { return pImpl_->isMonochrome(); }
const std::string& RAWProcessor::getLastError() const { return pImpl_->getLastError(); }

ErrorCode RAWProcessor::readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    return pImpl_->readBayerSource(options, output);
}
ErrorCode RAWProcessor::renderCaptureSharpeningMaskPreview(
    const RAWProcessOptions& options,
    int orientedRoiX0,
    int orientedRoiY0,
    int orientedRoiX1,
    int orientedRoiY1,
    std::vector<uint8_t>& outOrientedRgba8,
    int& outWidth,
    int& outHeight) {
    return pImpl_->renderCaptureSharpeningMaskPreview(
        options, orientedRoiX0, orientedRoiY0, orientedRoiX1, orientedRoiY1, outOrientedRgba8, outWidth, outHeight);
}
void RAWProcessor::releaseCaptureSharpeningCache() noexcept { pImpl_->releaseCaptureSharpeningCache(); }
bool RAWProcessor::hasWarmCaptureSharpeningCache() const noexcept { return pImpl_->hasWarmCaptureSharpeningCache(); }
bool RAWProcessor::getBayerMetadata(RAWBayerSource& output) const { return pImpl_->getBayerMetadata(output); }
ErrorCode RAWProcessor::readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    return pImpl_->readCfaSource(options, output);
}
bool RAWProcessor::getCfaMetadata(RAWBayerSource& output) const { return pImpl_->getCfaMetadata(output); }

int RAWProcessor::getWidth() const { return pImpl_->getWidth(); }
int RAWProcessor::getHeight() const { return pImpl_->getHeight(); }
std::pair<int, int> RAWProcessor::getNativeOutputSize() const { return pImpl_->getNativeOutputSize(); }
std::string RAWProcessor::getCameraMake() const { return pImpl_->getCameraMake(); }
std::string RAWProcessor::getCameraModel() const { return pImpl_->getCameraModel(); }
ColorSpace RAWProcessor::getNativeColorSpace() const { return pImpl_->getNativeColorSpace(); }
float RAWProcessor::getPreviewExposureEV() const { return pImpl_->getPreviewExposureEV(); }
float RAWProcessor::getBaselineExposureEV() const { return pImpl_->getBaselineExposureEV(); }
float RAWProcessor::getMetadataExposureEV() const { return pImpl_->getMetadataExposureEV(); }
float RAWProcessor::getFocalLength35mm() const { return pImpl_->getFocalLength35mm(); }

bool RAWProcessor::getAsShotWhiteBalance(float& temperature, float& tint) const {
    return pImpl_->getAsShotWhiteBalance(temperature, tint);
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
bool RAWProcessor::getCameraToSrgbMatrix(float matrix[3][3]) const { return pImpl_->getCameraToSrgbMatrix(matrix); }
bool RAWProcessor::supportsNoiseReduction() const { return pImpl_->supportsNoiseReduction(); }
RawCfaKind RAWProcessor::getCfaKind() const { return pImpl_->getCfaKind(); }
bool RAWProcessor::supportsCaptureSharpeningSource() const { return pImpl_->supportsCaptureSharpeningSource(); }
bool RAWProcessor::supportsCameraHDRCaptureSharpening() const { return pImpl_->supportsCameraHDRCaptureSharpening(); }
bool RAWProcessor::supportsDualDemosaicSource() const { return pImpl_->supportsDualDemosaicSource(); }
LensCorrectionReport RAWProcessor::getLensCorrectionReport() const { return pImpl_->getLensCorrectionReport(); }
RAWCaptureSharpeningReport RAWProcessor::getCaptureSharpeningReport() const { return pImpl_->getCaptureSharpeningReport(); }
RAWDualDemosaicReport RAWProcessor::getDualDemosaicReport() const { return pImpl_->getDualDemosaicReport(); }
RAWXTransDemosaicReport RAWProcessor::getXTransDemosaicReport() const { return pImpl_->getXTransDemosaicReport(); }
RAWInputProfileReport RAWProcessor::getInputProfileReport() const { return pImpl_->getInputProfileReport(); }
bool RAWProcessor::getCameraColorMatrix(float matrix[3][3]) const { return pImpl_->getCameraColorMatrix(matrix); }
bool RAWProcessor::getLastRgbCam(float matrix[3][3]) const { return pImpl_->getLastRgbCam(matrix); }
bool RAWProcessor::getLastWbUsed(float multipliers[3]) const { return pImpl_->getLastWbUsed(multipliers); }

bool RAWProcessor::getWhiteBalanceCalibration(
    double first[3][3],
    double second[3][3],
    double& firstTemperature,
    double& secondTemperature
) const {
    return pImpl_->getWhiteBalanceCalibration(first, second, firstTemperature, secondTemperature);
}

DemosaicCounterScope::DemosaicCounterScope(uint64_t* counter) noexcept
    : previous_(gActiveDemosaicCounter) {
    gActiveDemosaicCounter = counter;
}

DemosaicCounterScope::~DemosaicCounterScope() noexcept {
    gActiveDemosaicCounter = previous_;
}

void recordDemosaicExecution() noexcept {
    if (gActiveDemosaicCounter) {
        ++(*gActiveDemosaicCounter);
    }
}

}
