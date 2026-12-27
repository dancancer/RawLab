#include "backends/ai/ai_session.h"
#include "backends/ai/ansel_runtime.h"
#include "backends/ai/dualdn_bridge.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "domain/color/photo_rendering.h"
#include "base/gpu_memory_budget.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>

namespace sony2fuji::ai {
namespace {
std::atomic<size_t> gTotalResidentBytes{0};

void notify(const JobProgress& progress, Phase phase, size_t done, size_t total) {
    if (progress && !progress(phase, done, total)) throw Cancelled();
}
std::string producers(const std::string& raw, const std::string& rgb) {
    return "RAW=" + (raw.empty() ? "unknown" : raw) + "; RGB=" + (rgb.empty() ? "unknown" : rgb);
}
struct V2Engine {
    const char* name;
    const char* cacheTag;
    const char* route;
    bool dualDn;
};
constexpr V2Engine kAnselBayer{"ansel-bayer", "ansel-bayer", "AnselBayer", false};
constexpr V2Engine kAnselXTrans{"ansel-xtrans", "ansel-xtrans", "AnselXTrans", false};
// The tag leaves behind results cached before clean photos were routed to Ansel.
constexpr V2Engine kDualDnRaw{"dualdn-raw", "dualdn-raw-v2", "DualDnRaw", true};
// Cached apart from kAnselBayer, so a Fast result never stands in for an unprepared Quality one.
constexpr V2Engine kQualityLowNoise{"ansel-bayer", "quality-low-noise", "AnselBayer", false};

V2Engine selectV2Engine(Mode mode, bool isXTrans, const NoiseParameters& noise) {
    if (isXTrans) return kAnselXTrans;
    if (mode == Mode::Fast) return kAnselBayer;
    return dualDnCoversNoise(noise) ? kDualDnRaw : kQualityLowNoise;
}
// Engines whose cached result may serve this photo while its noise is still unknown.
std::vector<V2Engine> cachedV2Engines(Mode mode, bool isXTrans) {
    if (isXTrans) return {kAnselXTrans};
    if (mode == Mode::Fast) return {kAnselBayer};
    return {kDualDnRaw, kQualityLowNoise};
}
bool isValidHdrBayerProducer(const std::string& producer) noexcept {
#ifdef _WIN32
    return producer == "DirectML";
#elif defined(__linux__) && !defined(__ANDROID__)
    return isLinuxGpuProducerName(producer);
#else
    return producer == "CoreML";
#endif
}
}

AISession::~AISession() {
    releaseResult();
}

void AISession::configure(std::string modelDirectory, std::string cacheDirectory, Backend backend) {
    if (backend != Backend::Cpu && backend != Backend::CoreML &&
        backend != Backend::Auto && backend != Backend::DirectML && backend != Backend::LinuxGpu)
        throw std::invalid_argument("invalid AI backend");
    if (modelDirectory_ != modelDirectory || cacheDirectory_ != cacheDirectory || backend_ != backend) {
        modelDirectory_ = std::move(modelDirectory); cacheDirectory_ = std::move(cacheDirectory); backend_ = backend;
        stamp_.clear(); runtimeDigest_.clear(); runtimeIdentity_.clear(); package_.reset(); releaseResult();
        selectedDevice_.reset(); diagnostics_.reset(deviceID_,static_cast<int>(backend_));
        lastBackend.clear();
    }
    if (!enabled) { releaseResult(); lastBackend.clear(); }
    lastError.clear();
}

void AISession::setMode(Mode mode) {
    if (mode != Mode::Fast && mode != Mode::Quality)
        throw std::invalid_argument("invalid AI denoise mode");
    if (mode_ == mode) return;
    mode_ = mode;
    releaseResult();
}

void AISession::setDevice(std::string deviceID) {
    if (deviceID.size() > 256) throw std::invalid_argument("AI device identifier is too long");
    if (deviceID_ == deviceID) return;
    deviceID_ = std::move(deviceID); selectedDevice_.reset();
    runtimeDigest_.clear(); runtimeIdentity_.clear(); releaseResult(); lastBackend.clear();
    diagnostics_.reset(deviceID_,static_cast<int>(backend_));
}

std::string AISession::runtimeVersion(bool refreshDevice) {
    std::string version;
    if (runtimeVersion_) version = runtimeVersion_(backend_);
    else {
#ifdef _WIN32
        if (backend_ == Backend::Auto || backend_ == Backend::DirectML) {
            if (refreshDevice) selectedDevice_.reset();
            if (!selectedDevice_) selectedDevice_ = findDirectMLAdapter(deviceID_);
            diagnostics_.device(*selectedDevice_);
        }
#elif defined(__linux__) && !defined(__ANDROID__)
        if (backend_ == Backend::Auto || backend_ == Backend::LinuxGpu) {
            if (refreshDevice) selectedDevice_.reset();
            if (!selectedDevice_) selectedDevice_ = findLinuxAiAdapter(deviceID_, refreshDevice);
            diagnostics_.device(*selectedDevice_);
        }
#else
        (void)refreshDevice;
#endif
        version = NetworkGraph::runtimeVersion(backend_,selectedDevice_ ? &*selectedDevice_ : nullptr);
    }
    runtimeIdentity_ = std::move(version);
    diagnostics_.field("runtime_identity",runtimeIdentity_);
    return runtimeIdentity_;
}

void AISession::beginOperation(const char* operation) {
    diagnostics_.reset(deviceID_,static_cast<int>(backend_));
    diagnostics_.field("operation",operation);lastError.clear();
    if (selectedDevice_) diagnostics_.device(*selectedDevice_);
    if (package_) diagnostics_.field("model_digest",package_->digest);
    if (!runtimeIdentity_.empty()) diagnostics_.field("runtime_identity",runtimeIdentity_);
}

const char* AISession::diagnosticsJSON() const {
    diagnosticsJSON_ = diagnostics_.json(); return diagnosticsJSON_.c_str();
}

std::string AISession::packageStamp() const {
    if (modelDirectory_.empty() || cacheDirectory_.empty()) throw std::invalid_argument("AI model/cache directory is not configured");
    std::ostringstream result;
    const auto root = std::filesystem::canonical(std::filesystem::u8path(modelDirectory_));
    result << root.u8string();
    for (const auto* name : {"manifest.json", "raw.onnx", "isp.onnx", "rgb.onnx", "DualDn-LICENSE.txt",
                             "blind_rgb.onnx", "Restormer-LICENSE.txt",
                             "ansel_coarse_bayer.onnx", "ansel_coarse_xtrans.onnx", "ansel_fine.onnx",
                             "Ansel-LICENSE.txt", "NAFNet-LICENSE.txt"}) {
        const auto file = root / name;
        if (!std::filesystem::exists(file)) { result << ":missing:" << name; continue; }
        result << ':' << sourceMetadataKey(file.u8string());
    }
    for (const auto* name : {"raw.mlmodelc", "rgb.mlmodelc", "blind_rgb.mlmodelc",
                             "ansel_coarse_bayer.mlmodelc", "ansel_coarse_xtrans.mlmodelc", "ansel_fine.mlmodelc"}) {
        const auto directory = root / name;
        if (std::filesystem::is_symlink(directory)) throw std::runtime_error("AI model directory cannot be a symlink");
        if (!std::filesystem::exists(directory)) { result << ":missing:" << name; continue; }
        std::vector<std::string> files;
        size_t entries = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(directory)) {
            if (++entries > 128 || entry.is_symlink()) throw std::runtime_error("Invalid AI model resources");
            if (entry.is_regular_file()) files.push_back(entry.path().u8string());
            else if (!entry.is_directory()) throw std::runtime_error("Invalid AI model resource type");
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) result << ':' << sourceMetadataKey(file);
    }
    return result.str();
}

void AISession::ensureModelPackage() {
    try {
        const auto stamp = packageStamp();
        if (!package_ || stamp != stamp_) {
            auto package = loadModelPackage(modelDirectory_);
            if (packageStamp() != stamp) throw std::runtime_error("AI model changed during validation");
            package_ = std::move(package); stamp_ = stamp; runtimeDigest_.clear(); releaseResult();
        }
    } catch (const std::bad_alloc&) { throw; }
    catch (const std::exception& error) {
        lastError = std::string("Invalid AI model package: ") + error.what();
        throw std::runtime_error(lastError);
    }
    diagnostics_.field("model_digest",package_->digest);
}

void AISession::ensureRuntimeIdentity() {
    if (!runtimeDigest_.empty()) return;
    const auto identity = package_->digest + ":" + runtimeVersion();
    runtimeDigest_ = sha256Bytes(identity.data(),identity.size());
}

std::string AISession::renderKey(const std::string& path, const RAWProcessOptions& options, const std::string& sourceIdentity) {
    if (options.useAutoWhiteBalance) {
        lastError = "AI denoising does not support automatic white balance";
        throw Unsupported(lastError);
    }
    ensureModelPackage();
    ensureRuntimeIdentity();
    const auto id = sourceIdentity.empty() ? sourceIdentityKey(path) : sourceIdentity;
    if (package_->isV2()) {
        const std::string modeTag = mode_ == Mode::Quality ? "quality-v2" : "fast";
        const auto rawKey = rawCacheKeyFromIdentity(id, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, modeTag);
        const auto sceneBase = rawCacheKeyFromIdentity(id, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, "scene");
        return rawKey + ":" + sceneRGBCacheKey(sceneBase, options);
    }
    const auto rawKey = rawCacheKeyFromIdentity(id, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop);
    return rgbCacheKey(rawKey,options) + ":" + sceneRGBCacheKey(rawKey,options);
}

void AISession::syncResidentBytes() noexcept {
    const size_t current = residentBytes();
    if (current > trackedResidentBytes_) {
        gTotalResidentBytes.fetch_add(current - trackedResidentBytes_, std::memory_order_relaxed);
    } else if (current < trackedResidentBytes_) {
        gTotalResidentBytes.fetch_sub(trackedResidentBytes_ - current, std::memory_order_relaxed);
    }
    trackedResidentBytes_ = current;
}

void AISession::releaseResult() noexcept {
    loaded_ = {};
    loadedKey_.clear();
    syncResidentBytes();
}

size_t AISession::residentBytes() const noexcept {
    return loaded_.bayer.normalizedMosaic.size() * sizeof(float) +
        loaded_.bayer.cameraCorrection.size() * sizeof(RGB) +
        loaded_.scene.values.size() * sizeof(float);
}

size_t AISession::totalResidentBytes() noexcept {
    return gTotalResidentBytes.load(std::memory_order_relaxed);
}

PreparedDenoise AISession::loadPreparedResult(const std::string& path, const RAWProcessOptions& options,
                                                const RAWBayerSource* metadata, const std::string& identity,
                                                std::string& resolvedKey) {
    releaseResult();
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto key = renderKey(path, options, identity);
        DenoiseCache cache(cacheDirectory_);
        std::string rawProducer, rgbProducer;
        if (package_->isV2()) {
            const auto sceneBase = rawCacheKeyFromIdentity(identity, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, "scene");
            if (auto scene = cache.load(sceneRGBCacheKey(sceneBase, options), CacheKind::SceneRGB, 0, 0, {}, &rgbProducer)) {
                PreparedDenoise loaded;
                loaded.scene = std::move(*scene);
                resolvedKey = key;
                lastError.clear();
                lastBackend = "SceneRGB=" + rgbProducer;
                return loaded;
            }
            std::optional<Tensor> raw;
            const char* engineName = "";
            if (metadata) for (const auto& engine : cachedV2Engines(mode_, metadata->isXTrans())) {
                const auto v2RawKey = rawCacheKeyFromIdentity(identity, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, engine.cacheTag);
                raw = cache.load(v2RawKey, CacheKind::Raw, metadata->width, metadata->height, {}, &rawProducer);
                engineName = engine.name;
                if (raw) break;
            }
            if (!raw) {
                const auto runtime = package_->digest + ":" + runtimeVersion(true);
                const auto current = sha256Bytes(runtime.data(), runtime.size());
                if (attempt == 0 && current != runtimeDigest_) { runtimeDigest_ = current; continue; }
                lastError = "AI result is missing or invalid; prepare this photo before rendering or exporting";
                throw NotReady(lastError);
            }
            PreparedDenoise loaded;
            loaded.bayer = RAWBayerOverride{metadata->width, metadata->height, std::move(raw->values), {}, true, 1.0f};
            resolvedKey = key;
            lastError.clear();
            lastBackend = std::string(engineName) + "=" + rawProducer;
            return loaded;
        }
        const auto rawKey = rawCacheKeyFromIdentity(identity, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop);
        if (auto scene = cache.load(sceneRGBCacheKey(rawKey, options), CacheKind::SceneRGB, 0, 0, {}, &rgbProducer)) {
            PreparedDenoise loaded;
            loaded.scene = std::move(*scene);
            resolvedKey = key;
            lastError.clear();
            lastBackend = "SceneRGB=" + rgbProducer;
            return loaded;
        }
        std::string rawPayload;
        auto raw = metadata ? cache.load(rawKey, CacheKind::Raw, metadata->width, metadata->height, {}, &rawProducer, &rawPayload) : std::optional<Tensor>{};
        auto cameraCorrection = raw ? cache.loadRGBCorrection(rgbCacheKey(rawKey, options), metadata->width, metadata->height,
            rawPayload, &rgbProducer) : std::optional<std::vector<RGB>>{};
        if (!raw || !cameraCorrection) {
            const auto runtime = package_->digest + ":" + runtimeVersion(true);
            const auto current = sha256Bytes(runtime.data(), runtime.size());
            if (attempt == 0 && current != runtimeDigest_) { runtimeDigest_ = current; continue; }
            lastError = "AI result is missing or invalid; prepare this photo before rendering or exporting";
            throw NotReady(lastError);
        }
        PreparedDenoise loaded;
        loaded.bayer = RAWBayerOverride{metadata->width, metadata->height, std::move(raw->values), std::move(*cameraCorrection)};
        resolvedKey = key;
        lastError.clear();
        lastBackend = producers(rawProducer, rgbProducer);
        return loaded;
    }
    throw NotReady("GPU AI result is unavailable");
}

const PreparedDenoise& AISession::result(const std::string& path, const RAWProcessOptions& options,
                                        const RAWBayerSource* metadata, const std::string& sourceIdentity) {
    const auto identity = sourceIdentity.empty() ? sourceIdentityKey(path) : sourceIdentity;
    if (!loadedKey_.empty() && loadedKey_ == renderKey(path, options, identity)) return loaded_;
    std::string resolvedKey;
    loaded_ = loadPreparedResult(path, options, metadata, identity, resolvedKey);
    loadedKey_ = std::move(resolvedKey);
    syncResidentBytes();
    return loaded_;
}

PreparedDenoise AISession::takeResult(const std::string& path, const RAWProcessOptions& options,
                                      const RAWBayerSource* metadata, const std::string& sourceIdentity) {
    const auto identity = sourceIdentity.empty() ? sourceIdentityKey(path) : sourceIdentity;
    std::string resolvedKey;
    return loadPreparedResult(path, options, metadata, identity, resolvedKey);
}

PrepareReport AISession::prepare(const std::string& path, const RAWProcessOptions& options, const JobProgress& callback) {
    releaseResult();
    selectedDevice_.reset(); runtimeDigest_.clear();
    beginOperation("prepare");
    const JobProgress progress = [&](Phase phase, size_t done, size_t total) {
        diagnostics_.progress(static_cast<int>(phase),done,total);
        return !callback || callback(phase,done,total);
    };
    lastBackend.clear();
    if (options.useAutoWhiteBalance) throw std::invalid_argument("AI denoising does not support automatic white balance");
    notify(progress, Phase::Loading, 0, 1);
    ensureModelPackage();
    ensureRuntimeIdentity();
    const AIExecution execution{selectedDevice_ ? &*selectedDevice_ : nullptr,&diagnostics_};
    const auto sourceId = sourceIdentityKey(path, checkProcessingCancellation);
    const bool isV2 = package_->isV2();
    const auto rawKey = rawCacheKeyFromIdentity(sourceId, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop);
    const auto rgbKey = isV2 ? std::string() : rgbCacheKey(rawKey, options);
    const auto sceneBaseKey = isV2
        ? rawCacheKeyFromIdentity(sourceId, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, "scene")
        : rawKey;
    const auto sceneKey = sceneRGBCacheKey(sceneBaseKey, options);
    const auto modelStamp = stamp_;
    auto validateSource = [&] {
        const auto currentId = sourceIdentityKey(path, checkProcessingCancellation);
        if (currentId != sourceId || packageStamp() != modelStamp)
            throw std::runtime_error("RAW or model changed during AI processing; please retry");
    };
    auto processor = std::make_unique<RAWProcessor>(options.legacySonyCrop);
    const auto loadStatus = processor->loadFile(path);
    if (loadStatus != ErrorCode::Success) throw DecodeError(loadStatus,"Cannot decode RAW for AI denoising");
    RAWBayerSource source;
    DenoiseCache cache(cacheDirectory_);
    PrepareReport report;
    NoiseParameters noise;
    bool useCfa = isV2 ? processor->getCfaMetadata(source) : processor->getBayerMetadata(source);
    report.routeReason = isV2 ? "non-CFA or unsupported sensor geometry" : "non-Bayer or unsupported sensor geometry";
    if (useCfa && isV2) {
        for (const auto& engine : cachedV2Engines(mode_, source.isXTrans())) {
            const auto v2RawKey = rawCacheKeyFromIdentity(sourceId, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, engine.cacheTag);
            if (!cache.verify(v2RawKey, CacheKind::Raw, source.width, source.height, {}, &report.raw.backend)) continue;
            processor.reset();
            source = {};
            notify(progress, Phase::Loading, 1, 1);
            report.route = engine.route;
            report.routeReason.clear();
            report.rawCacheHit = true;
            notify(progress, Phase::Raw, 1, 1);
            validateSource();
            notify(progress, Phase::Saving, 1, 1);
            try { cache.prune(uint64_t(8) * 1024 * 1024 * 1024, {v2RawKey}); }
            catch (const std::filesystem::filesystem_error&) {}
            releaseResult();
            lastError.clear();
            lastBackend = std::string(engine.name) + "=" + report.raw.backend;
            return report;
        }
    }
    if (useCfa) {
        const auto sourceStatus = isV2 ? processor->readCfaSource(options, source) : processor->readBayerSource(options, source);
        if (sourceStatus != ErrorCode::Success)
            throw DecodeError(sourceStatus, isV2 ? "Cannot read CFA RAW with the selected white balance"
                                                 : "Cannot read Bayer RAW with the selected white balance");
        if (!isV2) {
            useCfa = supportsDualDnBridge(source);
            report.routeReason = "camera matrix or white balance cannot use the DualDn bridge";
        }
        if (useCfa) {
            try { noise = selectNoiseProfile(source); }
            catch (const NoiseEstimateUnavailable& error) { useCfa = false; report.routeReason = error.what(); }
        }
    }
    notify(progress, Phase::Loading, 1, 1);
    if (!useCfa) {
        source = {};
        report.route = "SceneRGB";
        if (package_->blindRGBPath.empty() && package_->blindRGBCoreMLPath.empty())
            throw std::runtime_error("Scene RGB AI model is not installed");
        if (cache.verify(sceneKey,CacheKind::SceneRGB,0,0,{},&report.rgb.backend)) {
            processor.reset();
            report.rgbCacheHit = true; notify(progress,Phase::RGB,1,1);
            validateSource(); notify(progress,Phase::Saving,1,1);
        } else {
            auto decode = options;
            decode.halfSize = false; decode.rawNoiseReduction = 0; decode.bayerOverride = nullptr;
            decode.captureSharpening = false;
            decode.outputLinear = true; decode.outputAdobe = false; decode.outputAces = false;
            decode.applyBaselineExposure = false; decode.matchEmbeddedPreviewExposure = false;
            decode.exposure = 0; decode.brightness = 1;
            ImageData scene;
            const auto decodeStatus = processor->process(decode,scene);
            if (decodeStatus != ErrorCode::Success) throw DecodeError(decodeStatus,"Cannot decode scene RGB for AI denoising");
            const float metadataExposureEV = processor->getMetadataExposureEV();
            processor.reset();
            (void)requestGpuMemoryYield();
            auto correction = denoiseSceneRGB(scene,std::exp2(sceneExposureEV(metadataExposureEV)),
                *package_,backend_,report.rgb,[&](size_t done,size_t total) { return !progress || progress(Phase::RGB,done,total); },execution);
            scene = {};
            validateSource(); notify(progress,Phase::Saving,0,1);
            cache.store(sceneKey,CacheKind::SceneRGB,correction.width,correction.height,
                correction.values.data(),correction.values.size(),{},report.rgb.backend,[&] {
                    notify(progress,Phase::Saving,1,1); validateSource(); checkProcessingCancellation(); });
            correction = {};
        }
        try { cache.prune(uint64_t(8)*1024*1024*1024,{sceneKey}); }
        catch (const std::filesystem::filesystem_error&) {}
        releaseResult(); lastError.clear(); lastBackend = "SceneRGB=" + report.rgb.backend;
        return report;
    }
    processor.reset();
    if (isV2) {
        const auto engine = selectV2Engine(mode_, source.isXTrans(), noise);
        const auto v2RawKey = rawCacheKeyFromIdentity(sourceId, runtimeDigest_, static_cast<int>(backend_), options.legacySonyCrop, engine.cacheTag);
        report.route = engine.route;
        report.routeReason.clear();
        report.noise = noise;
        if (cache.verify(v2RawKey, CacheKind::Raw, source.width, source.height, {}, &report.raw.backend)) {
            source = {};
            report.rawCacheHit = true;
            notify(progress, Phase::Raw, 1, 1);
            validateSource();
            notify(progress, Phase::Saving, 1, 1);
        } else {
            (void)requestGpuMemoryYield();
            RAWBayerOverride denoised;
            if (engine.dualDn) {
#ifdef __APPLE__
                if (backend_ == Backend::Auto || backend_ == Backend::CoreML) {
                    CoreMLGraph::verifyGPUPlacement(package_->coreMLPaths[0], GraphKind::Raw);
                }
#endif
                denoised = denoiseRaw(source, *package_, noise, backend_, report.raw,
                    [&](size_t done, size_t total) { return !progress || progress(Phase::Raw, done, total); }, execution);
            } else {
#ifdef __APPLE__
                if (backend_ == Backend::Auto || backend_ == Backend::CoreML) {
                    const GraphKind coarseKind = source.isXTrans() ? GraphKind::AnselCoarseXTrans : GraphKind::AnselCoarseBayer;
                    const std::string& coarsePath = source.isXTrans() ? package_->anselCoarseXTransCoreMLPath : package_->anselCoarseBayerCoreMLPath;
                    CoreMLGraph::verifyGPUPlacement(coarsePath, coarseKind);
                    CoreMLGraph::verifyGPUPlacement(package_->anselFineCoreMLPath, GraphKind::AnselFine);
                }
#endif
                denoised = denoiseAnsel(source, *package_, noise, backend_, report.raw,
                    [&](size_t done, size_t total) { return !progress || progress(Phase::Raw, done, total); }, execution);
            }
            source = {};
            validateSource();
            notify(progress, Phase::Saving, 0, 1);
            cache.store(v2RawKey, CacheKind::Raw, denoised.width, denoised.height,
                        denoised.normalizedMosaic.data(), denoised.normalizedMosaic.size(), {}, report.raw.backend, [&] {
                            notify(progress, Phase::Saving, 1, 1); validateSource(); checkProcessingCancellation(); });
            denoised = {};
        }
        try { cache.prune(uint64_t(8) * 1024 * 1024 * 1024, {v2RawKey}); }
        catch (const std::filesystem::filesystem_error&) {}
        releaseResult(); lastError.clear();
        lastBackend = std::string(engine.name) + "=" + report.raw.backend;
        return report;
    }
    report.route = "Bayer"; report.routeReason.clear(); report.noise = noise;
    std::string rawPayload;
    bool rawVerified = cache.verify(rawKey, CacheKind::Raw, source.width, source.height, {}, &report.raw.backend, &rawPayload);
    const bool rgbVerified = rawVerified && cache.verify(rgbKey, CacheKind::RGB, source.width, source.height, rawPayload, &report.rgb.backend);
    if (rawVerified && rgbVerified) {
        source = {};
        report.rawCacheHit = true;
        report.rgbCacheHit = true;
        notify(progress, Phase::Raw, 1, 1);
        notify(progress, Phase::RGB, 1, 1);
        validateSource();
        notify(progress, Phase::Saving, 1, 1);
    } else {
        RAWBayerOverride denoised;
        if (rawVerified) {
            if (auto raw = cache.load(rawKey, CacheKind::Raw, source.width, source.height, {}, &report.raw.backend, &rawPayload)) {
                denoised = {source.width, source.height, std::move(raw->values), {}};
                report.rawCacheHit = true;
                notify(progress, Phase::Raw, 1, 1);
            } else {
                rawVerified = false;
            }
        }
        if (!rawVerified) {
            (void)requestGpuMemoryYield();
#ifdef __APPLE__
            if (backend_ == Backend::Auto || backend_ == Backend::CoreML) {
                CoreMLGraph::verifyGPUPlacement(package_->coreMLPaths[1], GraphKind::RGB);
            }
#endif
            denoised = denoiseRaw(source, *package_, noise, backend_, report.raw,
                [&](size_t done, size_t total) { return !progress || progress(Phase::Raw, done, total); },execution);
            validateSource();
            notify(progress, Phase::Saving, 0, 1);
            cache.store(rawKey, CacheKind::Raw, source.width, source.height, denoised.normalizedMosaic.data(),
                        denoised.normalizedMosaic.size(), {}, report.raw.backend,[&] { checkProcessingCancellation(); }, &rawPayload);
        }
        if (cache.verify(rgbKey, CacheKind::RGB, source.width, source.height, rawPayload, &report.rgb.backend)) {
            denoised = {}; source = {};
            report.rgbCacheHit = true;
            notify(progress, Phase::RGB, 1, 1);
            validateSource(); notify(progress, Phase::Saving, 1, 1);
        } else {
            (void)requestGpuMemoryYield();
            auto correction = denoiseRgb(source, denoised, *package_, noise, backend_, RGBOutput::CameraCorrection, report.rgb,
                [&](size_t done, size_t total) { return !progress || progress(Phase::RGB, done, total); },execution);
            denoised = {}; source = {};
            validateSource();
            if (correction.width <= 0 || correction.height <= 0)
                throw std::runtime_error("Invalid AI RGB correction dimensions");
            notify(progress, Phase::Saving, 0, 1);
            cache.store(rgbKey, CacheKind::RGB, correction.width, correction.height, correction.values.data(), correction.values.size(), rawPayload, report.rgb.backend,[&] {
                notify(progress,Phase::Saving,1,1); validateSource(); checkProcessingCancellation(); });
            correction = {};
        }
    }
    try { cache.prune(uint64_t(8) * 1024 * 1024 * 1024, {rawKey, rgbKey}); }
    catch (const std::filesystem::filesystem_error&) {  }
    releaseResult(); lastError.clear();
    lastBackend = producers(report.raw.backend, report.rgb.backend);
    return report;
}

std::string AISession::hdrBayerKey(const std::string& path, bool legacySonyCrop, const std::string& sourceIdentity) {
#ifdef _WIN32
    const bool supported = backend_ == Backend::Auto || backend_ == Backend::DirectML;
#elif defined(__linux__) && !defined(__ANDROID__)
    const bool supported = (backend_ == Backend::Auto || backend_ == Backend::LinuxGpu) && linuxAiHardwareAvailable();
#else
    const bool supported = (backend_ == Backend::Auto || backend_ == Backend::CoreML) && CoreMLGraph::gpuPlanAvailable();
#endif
    if (!supported) throw Unsupported("HDR Bayer AI requires the platform hardware GPU");
    ensureModelPackage();
    ensureRuntimeIdentity();
    const auto id = sourceIdentity.empty() ? sourceIdentityKey(path, checkProcessingCancellation) : sourceIdentity;
    if (package_->isV2()) {
        // The key is handed out before the noise is known, so it names the mode and not the network.
        const std::string engine = mode_ == Mode::Quality ? "quality-v2" : kAnselBayer.cacheTag;
        const auto rawKey = rawCacheKeyFromIdentity(id, runtimeDigest_, static_cast<int>(backend_), legacySonyCrop, engine);
        const auto hdrKey = "rawlab-hdr-bayer-v2:" + engine + ":" + rawKey;
        return sha256Bytes(hdrKey.data(), hdrKey.size());
    }
    const auto rawKey = rawCacheKeyFromIdentity(id, runtimeDigest_, static_cast<int>(backend_), legacySonyCrop);
    const auto hdrKey = "rawlab-hdr-bayer-v1:" + rawKey;
    return sha256Bytes(hdrKey.data(), hdrKey.size());
}

void AISession::prepareHDRBayer(const std::string& path, const std::string& identity,
                                const RAWBayerSource& source, bool legacySonyCrop, const JobProgress& callback) {
    releaseResult();
    lastBackend.clear();
    selectedDevice_.reset();
    runtimeDigest_.clear();
    beginOperation("prepare-hdr-bayer");
    const JobProgress progress = [&](Phase phase, size_t done, size_t total) {
        diagnostics_.progress(static_cast<int>(phase), done, total);
        return !callback || callback(phase, done, total);
    };
    const auto key = hdrBayerKey(path, legacySonyCrop, identity);
    const auto modelStamp = stamp_;
    auto validateIdentity = [&] {
        if (sourceIdentityKey(path, checkProcessingCancellation) != identity || packageStamp() != modelStamp)
            throw std::runtime_error("RAW or model changed during HDR AI processing");
    };
    DenoiseCache cache(cacheDirectory_);
    std::string producer;
    if (cache.verify(key, CacheKind::Raw, source.width, source.height, {}, &producer) && isValidHdrBayerProducer(producer)) {
        notify(progress, Phase::Raw, 1, 1);
        validateIdentity();
        notify(progress, Phase::Saving, 1, 1);
        lastBackend = producer;
    } else {
        (void)requestGpuMemoryYield();
        const auto noise = selectNoiseProfile(source);
        const bool useAnsel = package_->isV2() && !selectV2Engine(mode_, false, noise).dualDn;
#ifdef __APPLE__
        if (useAnsel) {
            CoreMLGraph::verifyGPUPlacement(package_->anselCoarseBayerCoreMLPath, GraphKind::AnselCoarseBayer);
            CoreMLGraph::verifyGPUPlacement(package_->anselFineCoreMLPath, GraphKind::AnselFine);
        } else {
            CoreMLGraph::verifyRawGPUPlacement(package_->coreMLPaths[0]);
        }
#endif
        const AIExecution execution{selectedDevice_ ? &*selectedDevice_ : nullptr, &diagnostics_};
        RuntimeReport report;
        const auto denoised = useAnsel
            ? denoiseAnsel(source, *package_, noise, backend_, report,
                [&](size_t done, size_t total) { return progress(Phase::Raw, done, total); }, execution)
            : denoiseRaw(source, *package_, noise, backend_, report,
                [&](size_t done, size_t total) { return progress(Phase::Raw, done, total); }, execution);
        if (!isValidHdrBayerProducer(report.backend))
            throw Unsupported("HDR Bayer AI did not run on the platform GPU");
        validateIdentity();
        notify(progress, Phase::Saving, 0, 1);
        cache.store(key, CacheKind::Raw, source.width, source.height, denoised.normalizedMosaic.data(),
                    denoised.normalizedMosaic.size(), {}, report.backend, [&] {
            notify(progress, Phase::Saving, 1, 1);
            validateIdentity();
            checkProcessingCancellation();
        });
        lastBackend = report.backend;
    }
    try { cache.prune(uint64_t(8) * 1024 * 1024 * 1024, {key}); }
    catch (const std::filesystem::filesystem_error&) {}
}

RAWBayerOverride AISession::loadHDRBayer(const std::string& key, const RAWBayerSource& metadata) {
    std::string producer;
    auto raw = DenoiseCache(cacheDirectory_).load(key, CacheKind::Raw, metadata.width, metadata.height, {}, &producer);
    if (!raw || !isValidHdrBayerProducer(producer))
        throw NotReady("The HDR Bayer AI result is missing or invalid; prepare this photo before rendering or exporting");
    lastBackend = producer;
    return {metadata.width, metadata.height, std::move(raw->values), {}, true};
}
}
