#include "pipeline/sdr/pipeline.h"

#include "sony2fuji/dcp_look.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/sony2fuji.h"
#include "base/hdr_sdr_bridge.h"
#include "codecs/raster/image_header_probe.h"
#include "codecs/raw/white_balance.h"
#include "domain/color/lut_compatibility.h"
#include "domain/color/scopes_tone_curve.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/tone/photo_tone_curve.h"
#include "domain/effects/photo_local_masks_brush_cache.h"
#include "domain/effects/raster_mask_codec.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>

namespace sony2fuji {

void computeEffectiveWbAndExposure(
    const RenderParams& local,
    bool displayInput,
    RGB& wb,
    float& exposure
) {
    exposure = std::pow(2.0f, local.exposureEV) * local.brightness;
    wb = RGB(1.0f, 1.0f, 1.0f);
    if (local.wbMode == RenderWhiteBalanceMode::Relative) {
        wb = hdrRelativeWhiteBalance(local.temperature, local.tint);
    } else if (local.wbMode != RenderWhiteBalanceMode::Temperature || displayInput) {
        const auto reference = whiteBalanceForTempTint(6500.0f, 0.0f);
        const auto selected = whiteBalanceForTempTint(local.temperature, local.tint);
        wb = RGB(
            reference.r / std::max(selected.r, 1e-4f),
            reference.g / std::max(selected.g, 1e-4f),
            reference.b / std::max(selected.b, 1e-4f)
        );
        wb.r /= wb.g;
        wb.b /= wb.g;
        wb.g = 1.0f;
    }
    if ((local.inputType == RenderInputType::Buffer || displayInput) &&
        local.wbMode == RenderWhiteBalanceMode::Custom) {
        wb.r *= local.wbMul[0] / local.wbMul[1];
        wb.b *= local.wbMul[2] / local.wbMul[1];
    }
}

RenderStatus Pipeline::validateLook(const char* path, LookFormat* format, uint32_t* formatVersion) {
    if (format) *format = LookFormat::Unknown;
    if (formatVersion) *formatVersion = 0;
    if (path == nullptr || path[0] == '\0') return RenderStatus::InvalidArgument;
    try {
        const auto file = std::filesystem::u8path(path);
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error) || error) {
            return RenderStatus::IoError;
        }
        std::ifstream readable(file, std::ios::binary);
        if (!readable) return RenderStatus::IoError;
        readable.close();
        const auto kind = LUTParser::detectFormat(path);
        if (kind == "rlook") {
            const auto look = DcpLook::loadCached(path);
            if (!look) return RenderStatus::Unsupported;
            if (formatVersion) *formatVersion = look->formatVersion();
            if (format) *format = LookFormat::Rlook;
        } else if (kind == "cube" || kind == "vlt") {
            std::shared_ptr<LUT3D> lut;
            const auto status = loadLUT(path, &lut);
            if (status != RenderStatus::Ok) return status;
            if (!lut->isPhotoLUT()) return RenderStatus::Unsupported;
            if (format) *format = kind == "vlt" ? LookFormat::Vlt : LookFormat::Cube;
            if (formatVersion && kind == "vlt") *formatVersion = 1;
        } else {
            return RenderStatus::Unsupported;
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::filesystem::filesystem_error&) {
        return RenderStatus::IoError;
    } catch (const std::exception&) {
        return RenderStatus::Unsupported;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

int32_t Pipeline::inspectLutColor(const char* path) {
    constexpr int32_t kLutUnreadable = 6;
    if (path == nullptr || path[0] == '\0') {
        return kLutUnreadable;
    }
    try {
        if (LUTParser::detectFormat(path) == "rlook") {
            return DcpLook::loadCached(path)
                ? static_cast<int32_t>(LUTContractState::Legacy)
                : kLutUnreadable;
        }
        const auto lut = LUTParser::loadLUT(path);
        if (!lut) return kLutUnreadable;
        return static_cast<int32_t>(lut->contractState());
    } catch (...) {
        return kLutUnreadable;
    }
}

RenderStatus Pipeline::sampleToneCurve(const ToneCurveConfig& config, const double* x, double* y, uint32_t count) {
    if (!x || !y || count == 0 || !validToneCurve(config) || config.mode != ToneCurveMode::Custom) {
        return RenderStatus::InvalidArgument;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!std::isfinite(x[i])) return RenderStatus::InvalidArgument;
    }
    try {
        const ToneCurve curve(config);
        for (uint32_t i = 0; i < count; ++i) {
            y[i] = curve.evaluate(x[i]);
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::sampleToneCurveV2(
    const ToneCurveConfig& config,
    const ToneCurveParametricConfig* parametric,
    const double* x,
    double* y,
    uint32_t count
) {
    if (!x || !y || count == 0 || !validToneCurve(config, ToneCurveEndpoints::Free)) {
        return RenderStatus::InvalidArgument;
    }
    if (parametric && !parametric->valid()) {
        return RenderStatus::InvalidArgument;
    }
    if (config.mode != ToneCurveMode::Custom && !(parametric && parametric->active())) {
        return RenderStatus::InvalidArgument;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!std::isfinite(x[i])) return RenderStatus::InvalidArgument;
    }
    try {
        const ToneCurve curve(config, ToneCurveEndpoints::Free);
        const ToneCurveParametric parametricEval = parametric
            ? ToneCurveParametric(*parametric)
            : ToneCurveParametric{};
        for (uint32_t i = 0; i < count; ++i) {
            double v = x[i];
            if (parametricEval.active()) {
                v = parametricEval.evaluate(v);
            }
            y[i] = curve.evaluate(v);
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::sampleToneCurveV3(
    const std::array<ToneCurveConfig, 4>& curves,
    const ToneCurveParametricConfig& parametric,
    ToneCurveAlgorithm algorithm,
    bool applyToLuminosity,
    float sCurve,
    uint32_t channel,
    bool includeParametric,
    const double* x,
    double* y,
    uint32_t count
) {
    if (!x || !y || count == 0 || channel > 3u ||
        (algorithm != ToneCurveAlgorithm::PerChannel && algorithm != ToneCurveAlgorithm::HuePreserving) ||
        !std::isfinite(sCurve) || sCurve < -1.0f || sCurve > 1.0f || !parametric.valid()) {
        return RenderStatus::InvalidArgument;
    }
    if (algorithm == ToneCurveAlgorithm::HuePreserving && (applyToLuminosity || sCurve != 0.0f)) {
        return RenderStatus::InvalidArgument;
    }
    if (sCurve != 0.0f && curves[0].mode != ToneCurveMode::Legacy) {
        return RenderStatus::InvalidArgument;
    }
    for (size_t i = 0; i < curves.size(); ++i) {
        if (!validToneCurve(curves[i], ToneCurveEndpoints::Free, algorithm)) {
            return RenderStatus::InvalidArgument;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!std::isfinite(x[i])) return RenderStatus::InvalidArgument;
    }
    try {
        const ToneCurve curve(curves[channel], ToneCurveEndpoints::Free, algorithm);
        const ToneCurveParametric parametricEval = (channel == 0u && includeParametric)
            ? ToneCurveParametric(parametric, algorithm)
            : ToneCurveParametric{};
        for (uint32_t i = 0; i < count; ++i) {
            double v = std::clamp(x[i], 0.0, 1.0);
            if (channel == 0u && parametricEval.active()) {
                v = parametricEval.evaluate(v);
            }
            if (curve.custom()) {
                v = curve.evaluate(v);
            } else if (channel == 0u && std::abs(sCurve) > 1e-6f) {
                v = scopes_detail::evaluateSdrLegacySCurve(v, sCurve);
            }
            y[i] = std::clamp(v, 0.0, 1.0);
        }
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

void Pipeline::releaseWorkspaces() noexcept {
    if (fieldCaches_) {
        fieldCaches_->basicToneFieldCache = {};
        std::vector<float>{}.swap(fieldCaches_->textureV5Field.ab);
        fieldCaches_->textureV5Field.sourceKey = 0;
        fieldCaches_->textureV5Field.gridW = 0;
        fieldCaches_->textureV5Field.gridH = 0;
        std::vector<float>{}.swap(fieldCaches_->clarityField.negBlur);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.medium);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.residual);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.negBlur);
        fieldCaches_->maskClarityField.fingerprint = 0;
        fieldCaches_->maskClarityField.width = 0;
        fieldCaches_->maskClarityField.height = 0;
        fieldCaches_->localMaskCache.reset();
        fieldCaches_->waveletCache.clearRoi();
    }
    // 仅有当前单个会话时才顺带清空进程级缓存；照片仍由其他会话打开时，
    // 导出/缩略图辅助会话结束调用 releaseWorkspaces() 不得清空打开照片的两类缓存。
    if (activeSessionCount() <= 1u) {
        clearLocalMaskBrushPrefixCache();
        clearRasterMaskDecodeCache();
    }
    if (viewportCache_) {
        viewportCache_->clearRoiCaches();
        clearViewportRawCache();
    }
    if (rawCache_) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        rawCache_->resetFocusLensCache();
    }
    if (runtime_) {
        runtime_->releaseGpuWorkspaces();
    }
}

void Pipeline::releaseCaches() noexcept {
    if (fieldCaches_) {
        fieldCaches_->basicToneFieldCache = {};
        std::vector<float>{}.swap(fieldCaches_->textureV5Field.ab);
        fieldCaches_->textureV5Field.sourceKey = 0;
        fieldCaches_->textureV5Field.gridW = 0;
        fieldCaches_->textureV5Field.gridH = 0;
        std::vector<float>{}.swap(fieldCaches_->clarityField.negBlur);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.medium);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.residual);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.negBlur);
        fieldCaches_->maskClarityField.fingerprint = 0;
        fieldCaches_->maskClarityField.width = 0;
        fieldCaches_->maskClarityField.height = 0;
        fieldCaches_->localMaskCache.reset();
        fieldCaches_->waveletCache.clearRoi();
        fieldCaches_->spotHealCache.reset();
        fieldCaches_->lastSourceIdentityKey = 0;
        fieldCaches_->lastPhotoIdentityKey = 0;
    }
    clearLocalMaskBrushPrefixCache();
    clearRasterMaskDecodeCache();
    if (viewportCache_) {
        viewportCache_->clearRoiCaches();
        clearViewportRawCache();
    }
    if (rawCache_) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        rawCache_->resetFocusLensCache();
        rawCache_->maskOverlayReduced = {};
        if (rawCache_->rawProcessor) {
            rawCache_->rawProcessor->releaseCaptureSharpeningCache();
        }
    }
    if (runtime_) {
        runtime_->releaseGpuSourceCaches();
        runtime_->releaseGpuWorkspaces();
    }
}

namespace {
template <typename MixU64>
void mixUtf8FileStamp(const std::string& utf8Path, MixU64&& mixU64) noexcept {
    if (utf8Path.empty()) return;
    try {
        const auto fsPath = std::filesystem::u8path(utf8Path);
        std::error_code ec;
        const auto sz = std::filesystem::file_size(fsPath, ec);
        if (!ec) mixU64(static_cast<uint64_t>(sz));
        const auto mt = std::filesystem::last_write_time(fsPath, ec);
        if (!ec) mixU64(static_cast<uint64_t>(mt.time_since_epoch().count()));
    } catch (...) {}
}
}

uint64_t Pipeline::computeSourceIdentityKey(
    const RenderParams& params,
    ColorSpace cs,
    bool isLinear
) const {
    uint64_t h = 14695981039346656037ULL;
    auto mixU64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 1099511628211ULL;
        }
    };
    auto mixStr = [&](const std::string& s) {
        mixU64(s.size());
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
    };

    mixU64(static_cast<uint64_t>(params.inputType));
    mixU64(runtime_ ? runtime_->rawRevision : 0ULL);
    if (params.inputType == RenderInputType::Raw) {
        if (rawCache_) {
            mixStr(rawCache_->rawKey);
        }
        mixStr(params.inputPath);
        mixUtf8FileStamp(params.inputPath, mixU64);
    } else if (params.inputPixels && params.inputWidth > 0 && params.inputHeight > 0) {
        size_t bpp = 3u;
        switch (params.inputPixelFormat) {
        case PixelBufferFormat::RGB8: bpp = 3u; break;
        case PixelBufferFormat::RGBA8:
        case PixelBufferFormat::BGRA8: bpp = 4u; break;
        case PixelBufferFormat::RGBA16: bpp = 8u; break;
        }
        const size_t total = static_cast<size_t>(params.inputWidth) * static_cast<size_t>(params.inputHeight) * bpp;
        mixU64(params.inputWidth);
        mixU64(params.inputHeight);
        mixU64(static_cast<uint64_t>(params.inputPixelFormat));
        mixU64(total);
        const auto* bytes = static_cast<const uint8_t*>(params.inputPixels);
        const size_t step = std::max<size_t>(1u, total / 64u);
        for (size_t i = 0; i < total; i += step) {
            h ^= bytes[i];
            h *= 1099511628211ULL;
        }
        h ^= bytes[total - 1u];
        h *= 1099511628211ULL;
    }
    mixU64(static_cast<uint64_t>(params.inputType == RenderInputType::Raw ? cs : params.inputColorSpace));
    mixU64((params.inputType == RenderInputType::Raw ? isLinear : params.inputIsLinear) ? 1u : 0u);
    return h;
}

uint64_t Pipeline::computePhotoIdentityKey(
    const RenderParams& params,
    ColorSpace cs,
    bool isLinear
) const {
    uint64_t h = 14695981039346656037ULL;
    auto mixU64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 1099511628211ULL;
        }
    };
    auto mixStr = [&](const std::string& s) {
        mixU64(s.size());
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
    };

    mixU64(static_cast<uint64_t>(params.inputType));
    if (params.inputType == RenderInputType::Raw) {
        mixStr(params.inputPath);
        mixUtf8FileStamp(params.inputPath, mixU64);
    } else if (params.inputPixels && params.inputWidth > 0 && params.inputHeight > 0) {
        size_t bpp = 3u;
        switch (params.inputPixelFormat) {
        case PixelBufferFormat::RGB8: bpp = 3u; break;
        case PixelBufferFormat::RGBA8:
        case PixelBufferFormat::BGRA8: bpp = 4u; break;
        case PixelBufferFormat::RGBA16: bpp = 8u; break;
        }
        const size_t total = static_cast<size_t>(params.inputWidth) * static_cast<size_t>(params.inputHeight) * bpp;
        mixU64(params.inputWidth);
        mixU64(params.inputHeight);
        mixU64(static_cast<uint64_t>(params.inputPixelFormat));
        mixU64(total);
        const auto* bytes = static_cast<const uint8_t*>(params.inputPixels);
        const size_t step = std::max<size_t>(1u, total / 64u);
        for (size_t i = 0; i < total; i += step) {
            h ^= bytes[i];
            h *= 1099511628211ULL;
        }
        h ^= bytes[total - 1u];
        h *= 1099511628211ULL;
        mixU64(static_cast<uint64_t>(params.inputColorSpace));
        mixU64(params.inputIsLinear ? 1u : 0u);
    } else {
        mixU64(static_cast<uint64_t>(cs));
        mixU64(isLinear ? 1u : 0u);
    }
    return h == 0ULL ? 1ULL : h;
}

uint64_t Pipeline::computeGuideAppearanceKey(
    const RenderParams& params,
    const RGB& wb,
    float exposure
) const {
    uint64_t h = 14695981039346656037ULL;
    auto mixU64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            h ^= (v >> (i * 8)) & 0xFFu;
            h *= 1099511628211ULL;
        }
    };
    auto mixF32 = [&](float f) {
        uint32_t bits = 0;
        const float canonical = (f == 0.0f) ? 0.0f : f;
        std::memcpy(&bits, &canonical, sizeof(bits));
        mixU64(bits);
    };
    auto mixStr = [&](const std::string& s) {
        mixU64(s.size());
        for (unsigned char c : s) {
            h ^= c;
            h *= 1099511628211ULL;
        }
    };

    mixF32(wb.r);
    mixF32(wb.g);
    mixF32(wb.b);
    mixF32(exposure);
    mixU64(params.displayV5ExpWb.hash());
    mixU64(params.hasCustomToSrgb ? 1u : 0u);
    if (params.hasCustomToSrgb) {
        for (const auto& row : params.customToSrgb) {
            for (float v : row) {
                mixF32(v);
            }
        }
    }
    if (state_) {
        mixU64(state_->lensCorrection.active() ? 1u : 0u);
        mixU64(state_->lensCorrection.distortion ? 1u : 0u);
        mixU64(state_->lensCorrection.vignetting ? 1u : 0u);
        mixU64(state_->lensCorrection.tca ? 1u : 0u);
        mixU64(state_->lensCorrection.autoCrop ? 1u : 0u);
        mixStr(state_->lensCorrection.profileID);
        mixU64(state_->hasDisplayLensMetadata ? 1u : 0u);
        mixStr(state_->displayLensMetadata.cameraMake);
        mixStr(state_->displayLensMetadata.cameraModel);
        mixStr(state_->displayLensMetadata.lensMake);
        mixStr(state_->displayLensMetadata.lensModel);
        mixF32(state_->displayLensMetadata.focalLength);
        mixF32(state_->displayLensMetadata.aperture);
        mixF32(state_->displayLensMetadata.cropFactor);
        mixU64(state_->displayLensMetadata.embeddedGeometry ? 1u : 0u);
        mixU64(state_->displayLensOrientation);
    }
    return h;
}

void Pipeline::syncSourceIdentityKey(uint64_t key) {
    if (fieldCaches_ && fieldCaches_->lastSourceIdentityKey != key) {
        fieldCaches_->basicToneFieldCache = {};
        std::vector<float>{}.swap(fieldCaches_->textureV5Field.ab);
        fieldCaches_->textureV5Field.sourceKey = 0;
        fieldCaches_->textureV5Field.gridW = 0;
        fieldCaches_->textureV5Field.gridH = 0;
        std::vector<float>{}.swap(fieldCaches_->clarityField.negBlur);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.medium);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.residual);
        std::vector<float>{}.swap(fieldCaches_->maskClarityField.negBlur);
        fieldCaches_->maskClarityField.fingerprint = 0;
        fieldCaches_->maskClarityField.width = 0;
        fieldCaches_->maskClarityField.height = 0;
        fieldCaches_->localMaskCache.reset();
        fieldCaches_->waveletCache.clearRoi();
        fieldCaches_->spotHealCache.reset();
        if (viewportCache_) {
            viewportCache_->clearRoiCaches();
        }
        fieldCaches_->lastSourceIdentityKey = key;
        if (runtime_) {
            runtime_->releaseGpuWorkspaces();
        }
    }
}

void Pipeline::syncPhotoIdentityKey(uint64_t photoKey) {
    if (fieldCaches_ && fieldCaches_->lastPhotoIdentityKey != photoKey) {
        fieldCaches_->basicToneFieldCache = {};
        fieldCaches_->waveletCache.clearRoi();
        // lastPhotoIdentityKey 不受 invalidateRawDerivedCaches() 归零影响，因此可可靠识别跨照片切换。
        if (fieldCaches_->lastPhotoIdentityKey != 0ULL) {
            clearLocalMaskBrushPrefixCache();
            clearRasterMaskDecodeCache();
            // 若新照片的编辑状态在切换渲染前已先解码其自身图像蒙版，仅保留新照片当前持有的条目，避免下一帧重复解压。
            if (state_) {
                for (const auto& layer : state_->localMasks.layers) {
                    for (const auto& comp : layer.components) {
                        if (comp.kind == MaskComponentKind::Raster && comp.raster.image) {
                            retainRasterMaskInDecodeCache(comp.raster.image);
                        }
                    }
                }
            }
        }
        fieldCaches_->lastPhotoIdentityKey = photoKey;
    }
}

std::string makeRoiWaveletBaseKey(
    uint64_t sourceIdentityKey,
    const RenderParams& local,
    const PipelineRawCache& rawCache,
    const PipelineEditState& state,
    bool needsFullDisplayLens
) {
    std::string key = std::to_string(sourceIdentityKey);
    if (local.inputType == RenderInputType::Raw) {
        uint32_t baselineBits = 0;
        static_assert(sizeof(baselineBits) == sizeof(rawCache.baselineEv));
        std::memcpy(&baselineBits, &rawCache.baselineEv, sizeof(baselineBits));
        key += ":raw:" + rawCache.rawKey + ":baseline:" + std::to_string(baselineBits);
    } else if (needsFullDisplayLens) {
        uint64_t lensKey = 14695981039346656037ULL;
        detail_source_identity::fnvMixPod(lensKey, state.lensDatabaseRevision);
        detail_source_identity::fnvMixPod(lensKey, state.lensCorrection.distortion);
        detail_source_identity::fnvMixPod(lensKey, state.lensCorrection.vignetting);
        detail_source_identity::fnvMixPod(lensKey, state.lensCorrection.tca);
        detail_source_identity::fnvMixPod(lensKey, state.lensCorrection.autoCrop);
        detail_source_identity::fnvMixStr(lensKey, state.lensCorrection.profileID);
        detail_source_identity::fnvMixPod(lensKey, state.displayLensOrientation);
        detail_source_identity::fnvMixStr(lensKey, state.displayLensMetadata.cameraMake);
        detail_source_identity::fnvMixStr(lensKey, state.displayLensMetadata.cameraModel);
        detail_source_identity::fnvMixStr(lensKey, state.displayLensMetadata.lensMake);
        detail_source_identity::fnvMixStr(lensKey, state.displayLensMetadata.lensModel);
        detail_source_identity::fnvMixPod(lensKey, state.displayLensMetadata.focalLength);
        detail_source_identity::fnvMixPod(lensKey, state.displayLensMetadata.aperture);
        detail_source_identity::fnvMixPod(lensKey, state.displayLensMetadata.cropFactor);
        detail_source_identity::fnvMixPod(lensKey, state.displayLensMetadata.embeddedGeometry);
        key += ":dlens:" + std::to_string(lensKey);
    }
    return key;
}

std::string makeRoiWaveletTileKey(
    const std::string& baseKey,
    ProcessingVersion version,
    ColorSpace rawColorSpace,
    bool rawIsLinear,
    const RoiSubRect& srcRect,
    const RoiSubRect& stageRect,
    uint32_t tileW,
    uint32_t tileH,
    bool gpuPipeline
) {
    return baseKey + ":pv:" + std::to_string(static_cast<int>(version)) +
        ":cs:" + std::to_string(static_cast<int>(rawColorSpace)) +
        ":lin:" + (rawIsLinear ? "1" : "0") +
        ":roi:" + std::to_string(srcRect.x0) + "," + std::to_string(srcRect.y0) + "," +
        std::to_string(srcRect.x1) + "," + std::to_string(srcRect.y1) +
        ":stage:" + std::to_string(stageRect.x0) + "," + std::to_string(stageRect.y0) + "," +
        std::to_string(stageRect.x1) + "," + std::to_string(stageRect.y1) +
        ":tile:" + std::to_string(tileW) + "x" + std::to_string(tileH) +
        ":gpu:" + (gpuPipeline ? "1" : "0");
}

bool PipelineRenderEngine::computeRequiredViewportSourceSize(int nativeW, int nativeH, int& reqW, int& reqH) const {
    if (nativeW <= 0 || nativeH <= 0) return false;
    const auto& state = *pipeline_.state_;
    const auto geomOut = geometryOutputSize(nativeW, nativeH, state.geometry);
    if (geomOut.first <= 0 || geomOut.second <= 0) return false;
    RenderParams sizeReq = local_;
    if ((features_.neighborhood() || features_.geometry) && sizeReq.intent == RenderIntent::Preview &&
        sizeReq.previewLongEdge > 0) {
        sizeReq.previewLongEdge = std::min(sizeReq.previewLongEdge,
            static_cast<uint32_t>(std::max(geomOut.first, geomOut.second)));
    }
    uint32_t outW = 0, outH = 0;
    if (computeTargetSize(sizeReq, static_cast<uint32_t>(geomOut.first),
            static_cast<uint32_t>(geomOut.second), &outW, &outH) != RenderStatus::Ok) {
        return false;
    }
    if (features_.geometry) {
        const auto src = geometryViewportSourceSize(nativeW, nativeH, state.geometry, outW, outH);
        reqW = src.first;
        reqH = src.second;
    } else {
        reqW = static_cast<int>(outW);
        reqH = static_cast<int>(outH);
    }
    return reqW > 0 && reqH > 0;
}

bool PipelineRenderEngine::computeWbShortcutMatrix(bool& hasMatrix, ColorConverter::Matrix3x3& outMatrix) const {
    const auto& rawCache = *pipeline_.rawCache_;
    float targetMul[3]{};
    bool hasTarget = false;
    if (local_.wbMode == RenderWhiteBalanceMode::Camera) {
        std::copy_n(rawCache.rawCacheAsShotWbMul.data(), 3, targetMul);
        hasTarget = true;
    } else if (local_.wbMode == RenderWhiteBalanceMode::Temperature) {
        hasTarget = rawCache.computeCachedTemperatureWhiteBalanceMultipliers(local_.temperature, local_.tint, targetMul);
    } else if (local_.wbMode == RenderWhiteBalanceMode::Custom &&
               std::isfinite(local_.wbMul[0]) && local_.wbMul[0] > 0.0f &&
               std::isfinite(local_.wbMul[1]) && local_.wbMul[1] > 0.0f &&
               std::isfinite(local_.wbMul[2]) && local_.wbMul[2] > 0.0f) {
        targetMul[0] = local_.wbMul[0] / local_.wbMul[1];
        targetMul[1] = 1.0f;
        targetMul[2] = local_.wbMul[2] / local_.wbMul[1];
        hasTarget = true;
    }
    if (!hasTarget) return false;
    float ratio[3]{};
    for (int c = 0; c < 3; ++c) {
        ratio[c] = targetMul[c] / rawCache.rawCacheAppliedWbMul[c];
        if (!std::isfinite(ratio[c]) || ratio[c] <= 0.0f) return false;
    }
    hasMatrix = false;
    if (std::abs(ratio[0] - 1.0f) > 1e-6f || std::abs(ratio[2] - 1.0f) > 1e-6f) {
        ColorConverter::Matrix3x3 M;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                M[r][c] = rawCache.rawCacheCamToSrgb[r][c];
        const auto M_inv = ColorConverter::invertMatrix(M);
        const ColorConverter::Matrix3x3 D{{{ratio[0], 0.0f, 0.0f}, {0.0f, ratio[1], 0.0f}, {0.0f, 0.0f, ratio[2]}}};
        const auto W = ColorConverter::multiplyMatrices(M, ColorConverter::multiplyMatrices(D, M_inv));
        const auto mat = features_.wavelet
            ? W
            : ColorConverter::multiplyMatrices(W, ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB));
        for (const auto& row : mat)
            for (float v : row)
                if (!std::isfinite(v)) return false;
        hasMatrix = true;
        outMatrix = mat;
    }
    return true;
}

bool Pipeline::probeRawNativeSize(
    const RenderParams& params, const std::string& baseSourceKey, int& knownW, int& knownH
) {
    const auto& state = *state_;
    auto& rawCache = *rawCache_;
    const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state.processingVersion);
    const std::string probeKey = baseSourceKey + ":x3f:" + std::to_string(static_cast<int>(state.x3fMode));
    if (rawCache.probedHeaderKey != probeKey) {
        uint32_t probedW = 0, probedH = 0;
        const auto probeRes = probeInputHeaderSize(
            params.inputPath.c_str(), legacySonyCrop, state.x3fMode, probedW, probedH);
        if (probeRes != ProbeSizeResult::OpenFailed) {
            rawCache.probedHeaderKey = probeKey;
            rawCache.probedHeaderResult = probeRes;
            rawCache.probedHeaderWidth = probedW;
            rawCache.probedHeaderHeight = probedH;
        }
    }
    if (rawCache.probedHeaderKey == probeKey && rawCache.probedHeaderResult == ProbeSizeResult::Probed &&
        rawCache.probedHeaderWidth > 0 && rawCache.probedHeaderHeight > 0) {
        knownW = static_cast<int>(rawCache.probedHeaderWidth);
        knownH = static_cast<int>(rawCache.probedHeaderHeight);
        return true;
    }
    return false;
}

bool PipelineRenderEngine::canUseColdInteractiveHalfSizeRaw() const {
    const auto& state = *pipeline_.state_;
    const auto& rawCache = *pipeline_.rawCache_;
    const auto& viewport = *pipeline_.viewportCache_;
    if (!viewport.interactivePreview || !viewportPreview_ || !previewToBuffer_ ||
        roiActive_ || preHsl_ || migrationFrame_ ||
        local_.intent != RenderIntent::Preview ||
        (local_.previewLongEdge == 0 && local_.sizeMode == RenderSizeMode::Native) ||
        normalX3f_ || useAI_ || features_.geometry ||
        state.rawNoiseReduction != 0 || chromaMode_ != 0) {
        return false;
    }
    std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
    if (!pipeline_.buildRawCacheWbKeys(local_, baseSourceKey, fileKey, wbBaseKey, previewExposureKey)) {
        return false;
    }
    if (rawCache.rawProcessor && rawCache.processorKey == fileKey &&
        rawCache.rawProcessor->hasWarmCaptureSharpeningCache()) {
        return false;
    }
    if (!rawCache.rawCache.empty() &&
        (rawCache.rawCacheWbBaseKey == wbBaseKey || rawCache.processorKey == fileKey)) {
        return false;
    }
    int knownW = 0, knownH = 0;
    if (!pipeline_.probeRawNativeSize(local_, baseSourceKey, knownW, knownH)) {
        return false;
    }
    int reqW = 0, reqH = 0;
    return computeRequiredViewportSourceSize(knownW, knownH, reqW, reqH) &&
        reqW <= knownW / 2 && reqH <= knownH / 2;
}

bool PipelineRenderEngine::canUseViewportHalfSizeRaw() const {
    const auto& state = *pipeline_.state_;
    const auto& rawCache = *pipeline_.rawCache_;
    if (!viewportPreview_ || !previewToBuffer_ || roiActive_ || preHsl_ || migrationFrame_ ||
        local_.intent != RenderIntent::Preview ||
        (local_.previewLongEdge == 0 && local_.sizeMode == RenderSizeMode::Native) ||
        normalX3f_ || useAI_ || state.rawNoiseReduction != 0 || chromaMode_ != 0 ||
        !usesFrontEndV4(state.processingVersion) ||
        (matchesEmbeddedPreview(state.rawExposureMode) && local_.wbMode == RenderWhiteBalanceMode::Camera)) {
        return false;
    }
    if (local_.wbMode == RenderWhiteBalanceMode::Camera && rawCache.rawCache.empty()) {
        return false;
    }
    std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
    const bool keysOk = pipeline_.buildRawCacheWbKeys(local_, baseSourceKey, fileKey, wbBaseKey, previewExposureKey);
    int knownW = 0, knownH = 0;
    if (keysOk && !rawCache.rawCache.empty() && rawCache.rawCacheWbBaseKey == wbBaseKey &&
        rawCache.rawNativeSize.first > 0 && rawCache.rawNativeSize.second > 0) {
        knownW = rawCache.rawNativeSize.first;
        knownH = rawCache.rawNativeSize.second;
    } else if (keysOk) {
        pipeline_.probeRawNativeSize(local_, baseSourceKey, knownW, knownH);
    }
    if (knownW <= 0 || knownH <= 0) {
        return false;
    }
    int reqW = 0, reqH = 0;
    return computeRequiredViewportSourceSize(knownW, knownH, reqW, reqH) &&
        std::max(reqW, reqH) < std::max(knownW, knownH);
}

}
