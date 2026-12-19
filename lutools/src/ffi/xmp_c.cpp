#include "sony2fuji/ffi/sony2fuji_c.h"

#include "codecs/raster/xmp_import.h"
#include "../../third_party/nlohmann/json.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

namespace {

using sony2fuji::xmp::XmpErrorKind;
using sony2fuji::xmp::XmpKind;
using sony2fuji::xmp::XmpOutcome;

sony2fuji_xmp_kind mapXmpKind(XmpKind k) {
    switch (k) {
        case XmpKind::EnhancedProfile:
            return SONY2FUJI_XMP_KIND_ENHANCED_PROFILE;
        case XmpKind::ParametricPreset:
            return SONY2FUJI_XMP_KIND_PARAMETRIC_PRESET;
        case XmpKind::Unknown:
        default:
            return SONY2FUJI_XMP_KIND_UNKNOWN;
    }
}

sony2fuji_status mapXmpErrorStatus(XmpErrorKind kind) {
    switch (kind) {
        case XmpErrorKind::IoError:
            return SONY2FUJI_STATUS_IO_ERROR;
        case XmpErrorKind::Unsupported:
            return SONY2FUJI_STATUS_UNSUPPORTED;
        case XmpErrorKind::ProcessingError:
            return SONY2FUJI_STATUS_PROCESSING_ERROR;
        case XmpErrorKind::SecurityLimit:
        case XmpErrorKind::InvalidXml:
        case XmpErrorKind::InvalidArgument:
        default:
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status assignBlob(const std::string& bytes, sony2fuji_blob* outBlob) {
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_blob(outBlob);
    if (bytes.empty()) return SONY2FUJI_STATUS_OK;
    void* mem = std::malloc(bytes.size());
    if (!mem) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    std::memcpy(mem, bytes.data(), bytes.size());
    outBlob->data = mem;
    outBlob->size_bytes = bytes.size();
    return SONY2FUJI_STATUS_OK;
}

void writeErrorBlob(sony2fuji_blob* outErrorBlob, const std::string& code, const std::string& message) {
    if (!outErrorBlob) return;
    const nlohmann::json err = {
        {"code", code},
        {"message", message},
    };
    (void)assignBlob(err.dump(), outErrorBlob);
}

void clearOptionalBlob(sony2fuji_blob* blob) {
    if (blob) sony2fuji_release_blob(blob);
}

} // namespace

sony2fuji_status sony2fuji_xmp_inspect_file(
    const char* path,
    sony2fuji_xmp_kind* out_kind,
    sony2fuji_blob* out_json_blob,
    sony2fuji_blob* out_error_blob
) {
    if (out_kind) *out_kind = SONY2FUJI_XMP_KIND_UNKNOWN;
    clearOptionalBlob(out_json_blob);
    clearOptionalBlob(out_error_blob);
    if (!path || !out_json_blob) {
        writeErrorBlob(out_error_blob, "invalid_argument", "path and out_json_blob are required");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const XmpOutcome res = sony2fuji::xmp::inspectXmpFile(path);
    if (!res.ok) {
        writeErrorBlob(out_error_blob, res.errorCode, res.errorMessage);
        return mapXmpErrorStatus(res.errorKind);
    }
    if (out_kind) *out_kind = mapXmpKind(res.value.kind);
    return assignBlob(res.value.reportJson, out_json_blob);
}

sony2fuji_status sony2fuji_xmp_inspect_bytes(
    const void* data,
    size_t size_bytes,
    const char* source_name,
    sony2fuji_xmp_kind* out_kind,
    sony2fuji_blob* out_json_blob,
    sony2fuji_blob* out_error_blob
) {
    if (out_kind) *out_kind = SONY2FUJI_XMP_KIND_UNKNOWN;
    clearOptionalBlob(out_json_blob);
    clearOptionalBlob(out_error_blob);
    if ((!data && size_bytes > 0) || !out_json_blob) {
        writeErrorBlob(out_error_blob, "invalid_argument", "data and out_json_blob are required");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const XmpOutcome res = sony2fuji::xmp::inspectXmpBytes(
        data,
        size_bytes,
        source_name ? std::string(source_name) : std::string{});
    if (!res.ok) {
        writeErrorBlob(out_error_blob, res.errorCode, res.errorMessage);
        return mapXmpErrorStatus(res.errorKind);
    }
    if (out_kind) *out_kind = mapXmpKind(res.value.kind);
    return assignBlob(res.value.reportJson, out_json_blob);
}

sony2fuji_status sony2fuji_xmp_convert_enhanced_profile_file(
    const char* path,
    sony2fuji_blob* out_cube_blob,
    sony2fuji_blob* out_json_blob,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_cube_blob);
    clearOptionalBlob(out_json_blob);
    clearOptionalBlob(out_error_blob);
    if (!path || !out_cube_blob) {
        writeErrorBlob(out_error_blob, "invalid_argument", "path and out_cube_blob are required");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const XmpOutcome res = sony2fuji::xmp::convertEnhancedProfileFile(path);
    if (!res.ok) {
        writeErrorBlob(out_error_blob, res.errorCode, res.errorMessage);
        return mapXmpErrorStatus(res.errorKind);
    }
    const sony2fuji_status cubeStatus = assignBlob(res.value.cubeBytes, out_cube_blob);
    if (cubeStatus != SONY2FUJI_STATUS_OK) return cubeStatus;
    if (out_json_blob) {
        return assignBlob(res.value.reportJson, out_json_blob);
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_xmp_convert_enhanced_profile_bytes(
    const void* data,
    size_t size_bytes,
    const char* source_name,
    sony2fuji_blob* out_cube_blob,
    sony2fuji_blob* out_json_blob,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_cube_blob);
    clearOptionalBlob(out_json_blob);
    clearOptionalBlob(out_error_blob);
    if ((!data && size_bytes > 0) || !out_cube_blob) {
        writeErrorBlob(out_error_blob, "invalid_argument", "data and out_cube_blob are required");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const XmpOutcome res = sony2fuji::xmp::convertEnhancedProfileBytes(
        data,
        size_bytes,
        source_name ? std::string(source_name) : std::string{});
    if (!res.ok) {
        writeErrorBlob(out_error_blob, res.errorCode, res.errorMessage);
        return mapXmpErrorStatus(res.errorKind);
    }
    const sony2fuji_status cubeStatus = assignBlob(res.value.cubeBytes, out_cube_blob);
    if (cubeStatus != SONY2FUJI_STATUS_OK) return cubeStatus;
    if (out_json_blob) {
        return assignBlob(res.value.reportJson, out_json_blob);
    }
    return SONY2FUJI_STATUS_OK;
}
