#include "raw_info.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/raw_processor.h"
#include <cmath>
#include <filesystem>
#include <new>

namespace sony2fuji {
namespace {
using Json = nlohmann::json;

sony2fuji_status metadataStatus(ErrorCode code) {
    switch (code) {
        case ErrorCode::FileNotFound: return SONY2FUJI_STATUS_IO_ERROR;
        case ErrorCode::InvalidFormat:
        case ErrorCode::Unsupported: return SONY2FUJI_STATUS_UNSUPPORTED;
        case ErrorCode::OutOfMemory: return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        default: return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

Json text(const std::string& value) {
    return value.empty() ? Json(nullptr) : Json(value);
}

template <typename T> Json positive(T value) {
    return std::isfinite(value) && value > 0 ? Json(value) : Json(nullptr);
}

const char* focusPointStatusString(sony2fuji_focus_point_status status) noexcept {
    switch (status) {
        case SONY2FUJI_FOCUS_POINT_AVAILABLE: return "available";
        case SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS: return "manual_focus";
        case SONY2FUJI_FOCUS_POINT_NO_AF_METADATA: return "no_af_metadata";
        case SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT: return "unsupported_format";
        case SONY2FUJI_FOCUS_POINT_OUTSIDE_CROP: return "outside_crop";
        case SONY2FUJI_FOCUS_POINT_NOT_RAW: return "not_raw";
        case SONY2FUJI_FOCUS_POINT_UNAVAILABLE:
        default:
            return "unavailable";
    }
}

const char* focusPointSourceString(sony2fuji_focus_point_source source) noexcept {
    switch (source) {
        case SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION: return "sony_focus_location";
        case SONY2FUJI_FOCUS_SOURCE_SONY_FLEXIBLE_SPOT: return "sony_flexible_spot";
        case SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO: return "canon_af_info";
        case SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO: return "nikon_af_info";
        case SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL: return "fuji_focus_pixel";
        case SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF: return "olympus_af";
        case SONY2FUJI_FOCUS_SOURCE_PENTAX_RICOH_AF: return "pentax_ricoh_af";
        case SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF: return "panasonic_af";
        case SONY2FUJI_FOCUS_SOURCE_EXIF_SUBJECT_AREA: return "exif_subject_area";
        case SONY2FUJI_FOCUS_SOURCE_NONE:
        default:
            return "none";
    }
}

const char* focusModeKindString(sony2fuji_focus_mode_kind mode) noexcept {
    switch (mode) {
        case SONY2FUJI_FOCUS_MODE_AUTO: return "auto";
        case SONY2FUJI_FOCUS_MODE_MANUAL: return "manual";
        case SONY2FUJI_FOCUS_MODE_UNKNOWN:
        default:
            return "unknown";
    }
}

Json focusPointToJson(const sony2fuji_focus_point_info& fp) {
    const Json orientedSize = (fp.oriented_source_width > 0 && fp.oriented_source_height > 0)
        ? Json{{"width", fp.oriented_source_width}, {"height", fp.oriented_source_height}}
        : Json(nullptr);
    const Json point = fp.available != 0
        ? Json{{"x", fp.norm_x}, {"y", fp.norm_y}}
        : Json(nullptr);
    const Json box = (fp.available != 0 && fp.has_box != 0)
        ? Json{{"width", fp.norm_width}, {"height", fp.norm_height}}
        : Json(nullptr);
    return {
        {"available", fp.available != 0},
        {"status", focusPointStatusString(fp.status)},
        {"source", focusPointSourceString(fp.source)},
        {"focus_mode", focusModeKindString(fp.focus_mode)},
        {"oriented_source_size", orientedSize},
        {"point", point},
        {"box", box},
    };
}

} // namespace

RawInfoResult inspectRawInfo(const std::string& absoluteUTF8Path) {
    try {
        if (absoluteUTF8Path.empty() || absoluteUTF8Path.find('\0') != std::string::npos ||
            !std::filesystem::u8path(absoluteUTF8Path).is_absolute()) {
            return {SONY2FUJI_STATUS_INVALID_ARGUMENT, "Input path must be absolute UTF-8", nullptr};
        }
        RawIdentificationMetadata meta;
        const ErrorCode code = RAWProcessor::inspectIdentificationMetadata(absoluteUTF8Path, meta);
        if (code != ErrorCode::Success) {
            return {metadataStatus(code), meta.errorMessage, nullptr};
        }

        const Json baseline = meta.hasBaselineExposure && std::isfinite(meta.baselineExposureEv)
            ? Json(meta.baselineExposureEv)
            : Json(nullptr);
        const Json orientation = meta.orientation >= 0 && meta.orientation <= 7
            ? Json(meta.orientation)
            : Json(nullptr);
        Json result = {
            {"input_path", absoluteUTF8Path},
            {"camera", {{"make", text(meta.cameraMake)}, {"model", text(meta.cameraModel)}}},
            {"lens", {{"model", text(meta.lensModel)},
                      {"focal_length_mm", positive(meta.focalLengthMm)}}},
            {"identified_size", {{"width", positive(meta.identifiedWidth)},
                                 {"height", positive(meta.identifiedHeight)}, {"orientation", orientation}}},
            // SDK Stage3, active crops and subsequent geometry can alter output dimensions.
            {"rendered_size", nullptr},
            {"capture", {{"iso", positive(meta.iso)}, {"aperture", positive(meta.aperture)},
                         {"shutter_seconds", positive(meta.shutterSeconds)}, {"exposure_bias_ev", nullptr},
                         {"baseline_exposure_ev", baseline}}},
            // LibRaw's channel multipliers are not a calibrated Kelvin/tint measurement.
            {"as_shot_white_balance", {{"temperature_kelvin", nullptr}, {"tint", nullptr}}}
        };
        sony2fuji_focus_point_info fpInfo{};
        fpInfo.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        fpInfo.struct_size = sizeof(fpInfo);
        if (sony2fuji_inspect_raw_focus_point(absoluteUTF8Path.c_str(), &fpInfo) == SONY2FUJI_STATUS_OK) {
            result["focus_point"] = focusPointToJson(fpInfo);
        } else {
            sony2fuji_focus_point_info unavailable{};
            unavailable.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
            unavailable.struct_size = sizeof(unavailable);
            unavailable.status = SONY2FUJI_FOCUS_POINT_UNAVAILABLE;
            result["focus_point"] = focusPointToJson(unavailable);
        }
        return {SONY2FUJI_STATUS_OK, {}, std::move(result)};
    } catch (const std::bad_alloc&) {
        return {SONY2FUJI_STATUS_OUT_OF_MEMORY, "Out of memory", nullptr};
    } catch (const std::filesystem::filesystem_error& error) {
        return {SONY2FUJI_STATUS_IO_ERROR, error.what(), nullptr};
    }
}

} // namespace sony2fuji
