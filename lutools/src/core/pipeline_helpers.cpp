#include "core/pipeline.h"

#include "sony2fuji/dcp_look.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/sony2fuji.h"
#include "core/lut_compatibility.h"
#include "core/photo_pipeline_stages.h"
#include "core/photo_tone_curve.h"

#include <cmath>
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

} // namespace sony2fuji
