#include "pipeline/sdr/pipeline.h"

#include "sony2fuji/dcp_look.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/sony2fuji.h"
#include "domain/color/lut_compatibility.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/tone/photo_tone_curve.h"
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

void Pipeline::releaseWorkspaces() noexcept {
    if (fieldCaches_) {
        fieldCaches_->localMaskCache.reset();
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
        fieldCaches_->localMaskCache.reset();
        fieldCaches_->spotHealCache.reset();
        fieldCaches_->lastSourceIdentityKey = 0;
    }
    if (viewportCache_) {
        viewportCache_->clearRoiCaches();
        clearViewportRawCache();
    }
    if (rawCache_) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        rawCache_->resetFocusLensCache();
        if (rawCache_->rawProcessor) {
            rawCache_->rawProcessor->releaseCaptureSharpeningCache();
        }
    }
    if (runtime_) {
        runtime_->releaseGpuSourceCaches();
        runtime_->releaseGpuWorkspaces();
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
        if (!params.inputPath.empty()) {
            std::error_code ec;
            const auto sz = std::filesystem::file_size(params.inputPath, ec);
            if (!ec) mixU64(static_cast<uint64_t>(sz));
            const auto mt = std::filesystem::last_write_time(params.inputPath, ec);
            if (!ec) mixU64(static_cast<uint64_t>(mt.time_since_epoch().count()));
        }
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
        fieldCaches_->localMaskCache.reset();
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

}
