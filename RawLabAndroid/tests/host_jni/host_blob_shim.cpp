#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/camera_input_profile.h"
#include "jni_internal.h"
#include "jni_utf8_helper.h"
#include "core/wavelet_denoise.h"
#include "core/hdr_rendering.h"
#include "core/hdr_pipeline.h"
#include "core/simd_hwy.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" void sony2fuji_release_blob(sony2fuji_blob* blob) {
    if (!blob) return;
    std::free(blob->data);
    blob->data = nullptr;
    blob->size_bytes = 0;
}

extern "C" const char* sony2fuji_status_message(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_OK: return "OK";
        case SONY2FUJI_STATUS_INVALID_ARGUMENT: return "Invalid argument";
        case SONY2FUJI_STATUS_UNSUPPORTED: return "Unsupported";
        case SONY2FUJI_STATUS_IO_ERROR: return "I/O error";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "Out of memory";
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR: return "Output I/O error";
        case SONY2FUJI_STATUS_CANCELLED: return "Cancelled";
        case SONY2FUJI_STATUS_PROCESSING_ERROR: return "Processing error";
        default: return "Unknown error";
    }
}

namespace sony2fuji {

bool validWaveletDenoiseOptions(const WaveletDenoiseOptions& options) {
    if (!validProcessingVersion(options.processingVersion)) return false;
    for (float value : {options.luma, options.chroma, options.coarse}) {
        if (!std::isfinite(value) || value < 0.0f || value > 100.0f) return false;
    }
    return true;
}

void validateHDRRenderOptions(const HDRRenderOptions&) {
    throw std::logic_error("HDR render pipeline is not linked into host JVM JNI library");
}

namespace hdr {

std::shared_ptr<const HDRLook> loadLookResource(const char*, std::string_view) {
    throw std::logic_error("HDR look loader is not linked into host JVM JNI library");
}

} // namespace hdr

namespace simd_hwy {

void convolveRowHorizontal(const float* src, float* dst, int width, const float* weights, int radius) noexcept {
    for (int x = 0; x < width; ++x) {
        float acc = src[x] * weights[0];
        for (int k = 1; k <= radius; ++k) {
            const int xl = std::max(0, x - k);
            const int xr = std::min(width - 1, x + k);
            acc += (src[xl] + src[xr]) * weights[k];
        }
        dst[x] = acc;
    }
}

void convolveRowVertical(const float* const* rowPtrs, float* dst, int width, const float* weights, int tapCount) noexcept {
    for (int x = 0; x < width; ++x) {
        float acc = 0.0f;
        for (int t = 0; t < tapCount; ++t) acc += rowPtrs[t][x] * weights[t];
        dst[x] = acc;
    }
}

void minMaxRowHorizontal(const float* src, float* dstMin, float* dstMax, int width, int radius) noexcept {
    for (int x = 0; x < width; ++x) {
        float lo = src[x], hi = src[x];
        const int x0 = std::max(0, x - radius), x1 = std::min(width - 1, x + radius);
        for (int k = x0; k <= x1; ++k) { lo = std::min(lo, src[k]); hi = std::max(hi, src[k]); }
        dstMin[x] = lo; dstMax[x] = hi;
    }
}

void minMaxRowVertical(const float* const* minRows, const float* const* maxRows, float* dstMin, float* dstMax, int width, int tapCount) noexcept {
    for (int x = 0; x < width; ++x) {
        float lo = minRows[0][x], hi = maxRows[0][x];
        for (int t = 1; t < tapCount; ++t) { lo = std::min(lo, minRows[t][x]); hi = std::max(hi, maxRows[t][x]); }
        dstMin[x] = lo; dstMax[x] = hi;
    }
}

void max3RowHorizontal(const float* src, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        dst[x] = std::max({src[std::max(0, x - 1)], src[x], src[std::min(width - 1, x + 1)]});
    }
}

void max3RowVertical(const float* row0, const float* row1, const float* row2, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) dst[x] = std::max({row0[x], row1[x], row2[x]});
}

void sobelMagnitudeRow(const float* r0, const float* r1, const float* r2, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        const int xl = std::max(0, x - 1), xr = std::min(width - 1, x + 1);
        const float gx = -r0[xl] + r0[xr] - 2.0f * r1[xl] + 2.0f * r1[xr] - r2[xl] + r2[xr];
        const float gy = -r0[xl] - 2.0f * r0[x] - r0[xr] + r2[xl] + 2.0f * r2[x] + r2[xr];
        dst[x] = std::sqrt(gx * gx + gy * gy);
    }
}

} // namespace simd_hwy

} // namespace sony2fuji

extern "C" sony2fuji_status sony2fuji_point_color_preview_swatch(
    float,
    float,
    float,
    float,
    float,
    float,
    float*,
    float*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_inspect_raw_focus_point(
    const char*,
    sony2fuji_focus_point_info*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_project_focus_point(
    const sony2fuji_focus_point_info*,
    const sony2fuji_geometry_config*,
    const sony2fuji_perspective_config*,
    sony2fuji_focus_point_projection*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_session_project_focus_point(
    sony2fuji_session*,
    const char*,
    const sony2fuji_focus_point_info*,
    const sony2fuji_geometry_config*,
    const sony2fuji_perspective_config*,
    sony2fuji_focus_point_projection*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

namespace rawlab::jni {

std::shared_ptr<Session> acquireSession(jlong) {
    throw std::invalid_argument("Processor is closed");
}

void handleSdrException(JNIEnv* env, const char* fallbackMessage) noexcept {
    if (env && !env->ExceptionCheck()) {
        if (jclass clazz = env->FindClass("java/lang/IllegalArgumentException")) {
            env->ThrowNew(clazz, fallbackMessage ? fallbackMessage : "Host JNI error");
            env->DeleteLocalRef(clazz);
        }
    }
}

BitmapPixels::BitmapPixels(JNIEnv* e, jobject bitmap, jint, jint, jint, bool)
    : env(e), value(bitmap) {
    throw std::runtime_error("BitmapPixels is not supported in host JVM test shim");
}

OutputBitmapLock::OutputBitmapLock(JNIEnv* e, jobject bmp, AndroidBitmapInfo&, uint32_t, uint32_t)
    : env(e), bitmap(bmp) {
    throw std::runtime_error("OutputBitmapLock is not supported in host JVM test shim");
}

} // namespace rawlab::jni

namespace {

constexpr uint64_t kHostMaxDcpBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kHostMaxDngBytes = 512ull * 1024ull * 1024ull;

std::string hostSha256Hex(const std::array<uint8_t, 32>& digest) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t b : digest) {
        oss << std::setw(2) << static_cast<unsigned>(b);
    }
    return oss.str();
}

std::string hostLowerTrim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    std::string out;
    out.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
    }
    return out;
}

void hostCopyTruncated(char* dst, size_t dstSize, const std::string& src) {
    if (!dst || dstSize == 0) return;
    const size_t n = std::min(dstSize - 1, src.size());
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

sony2fuji_status hostReadBounded(
    const char* path,
    uint64_t maxBytes,
    std::vector<uint8_t>& outBytes,
    bool& outTooLarge
) {
    outTooLarge = false;
    outBytes.clear();
    if (!path || path[0] == '\0') return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::error_code ec;
    const auto fsPath = std::filesystem::u8path(path);
    if (!std::filesystem::exists(fsPath, ec) || ec) return SONY2FUJI_STATUS_IO_ERROR;
    if (!std::filesystem::is_regular_file(fsPath, ec) || ec) return SONY2FUJI_STATUS_UNSUPPORTED;
    const uint64_t sz = std::filesystem::file_size(fsPath, ec);
    if (ec) return SONY2FUJI_STATUS_IO_ERROR;
    if (sz > maxBytes) {
        outTooLarge = true;
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    std::ifstream ifs(fsPath, std::ios::binary);
    if (!ifs) return SONY2FUJI_STATUS_IO_ERROR;
    outBytes.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        ifs.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(sz));
        if (!ifs) return SONY2FUJI_STATUS_IO_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

uint32_t hostProfileFlags(const sony2fuji::CameraInputProfile& p) {
    uint32_t flags = 0;
    for (const auto& c : p.calibrations) {
        if (c.hasForwardMatrix) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX;
        if (!c.hueSatMap.entries.empty()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP;
    }
    if (!p.lookTable.entries.empty()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE;
    if (p.tone.has_value()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE;
    return flags;
}

} // namespace

extern "C" sony2fuji_status sony2fuji_probe_camera_input_profile(
    const char* dcp_path,
    const char* raw_path,
    sony2fuji_camera_input_profile_info* out_info
) {
    if (!dcp_path || dcp_path[0] == '\0' || !out_info) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (out_info->version != SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION ||
        out_info->struct_size != sizeof(sony2fuji_camera_input_profile_info)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t ver = out_info->version;
    const uint32_t sz = out_info->struct_size;
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->version = ver;
    out_info->struct_size = sz;

    std::vector<uint8_t> bytes;
    bool tooLarge = false;
    const sony2fuji_status readSt = hostReadBounded(dcp_path, kHostMaxDcpBytes, bytes, tooLarge);
    if (tooLarge) {
        out_info->error_code = SONY2FUJI_INPUT_PROFILE_TOO_LARGE;
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    if (readSt != SONY2FUJI_STATUS_OK) return readSt;

    sony2fuji::CameraInputProfileError err = sony2fuji::CameraInputProfileError::None;
    const auto parsed = sony2fuji::parseCameraInputProfile(bytes.data(), bytes.size(), err);
    if (!parsed.has_value()) {
        out_info->error_code = static_cast<uint32_t>(
            err == sony2fuji::CameraInputProfileError::None
                ? sony2fuji::CameraInputProfileError::Malformed
                : err);
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    const auto& p = *parsed;
    out_info->error_code = SONY2FUJI_INPUT_PROFILE_OK;
    out_info->calibration_count = static_cast<uint32_t>(p.calibrations.size());
    if (!p.calibrations.empty()) out_info->illuminant_1 = p.calibrations[0].illuminant;
    if (p.calibrations.size() >= 2) out_info->illuminant_2 = p.calibrations[1].illuminant;
    out_info->flags = hostProfileFlags(p);
    out_info->default_black_render = p.defaultBlackRender;
    out_info->baseline_exposure_offset = p.baselineExposureOffset;
    hostCopyTruncated(out_info->sha256_hex, sizeof(out_info->sha256_hex), hostSha256Hex(p.sha256));
    hostCopyTruncated(out_info->unique_camera_model, sizeof(out_info->unique_camera_model), p.uniqueCameraModel);
    hostCopyTruncated(out_info->profile_name, sizeof(out_info->profile_name), p.profileName);

    if (raw_path && raw_path[0] != '\0') {
        std::vector<uint8_t> rawBytes;
        bool rawTooLarge = false;
        if (hostReadBounded(raw_path, kHostMaxDngBytes, rawBytes, rawTooLarge) != SONY2FUJI_STATUS_OK) {
            out_info->matches_raw = 0;
            out_info->raw_error_code = SONY2FUJI_INPUT_PROFILE_UNSUPPORTED_SOURCE;
        } else {
            const auto embedded = sony2fuji::readDngEmbeddedProfiles(rawBytes.data(), rawBytes.size());
            if (embedded.empty()) {
                out_info->matches_raw = 0;
                out_info->raw_error_code = SONY2FUJI_INPUT_PROFILE_UNSUPPORTED_SOURCE;
            } else {
                const std::string want = hostLowerTrim(p.uniqueCameraModel);
                const std::string have = hostLowerTrim(embedded[0].uniqueCameraModel);
                if (want.empty() || want == have) {
                    out_info->matches_raw = 1;
                    out_info->raw_error_code = SONY2FUJI_INPUT_PROFILE_OK;
                } else {
                    out_info->matches_raw = 0;
                    out_info->raw_error_code = SONY2FUJI_INPUT_PROFILE_CAMERA_MODEL_MISMATCH;
                }
            }
        }
    }
    return SONY2FUJI_STATUS_OK;
}

extern "C" sony2fuji_status sony2fuji_list_dng_embedded_profiles(
    const char* dng_path,
    sony2fuji_blob* out_json_blob
) {
    sony2fuji_release_blob(out_json_blob);
    if (!dng_path || dng_path[0] == '\0' || !out_json_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::vector<uint8_t> bytes;
    bool tooLarge = false;
    const sony2fuji_status readSt = hostReadBounded(dng_path, kHostMaxDngBytes, bytes, tooLarge);
    if (tooLarge) return SONY2FUJI_STATUS_UNSUPPORTED;
    if (readSt != SONY2FUJI_STATUS_OK) return readSt;

    const auto profiles = sony2fuji::readDngEmbeddedProfiles(bytes.data(), bytes.size());
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = 0; i < profiles.size(); ++i) {
        const auto& p = profiles[i];
        const uint32_t f = hostProfileFlags(p);
        arr.push_back(nlohmann::json{
            {"dng_profile_index", i},
            {"profile_name", p.profileName},
            {"unique_camera_model", p.uniqueCameraModel},
            {"sha256", hostSha256Hex(p.sha256)},
            {"calibration_count", p.calibrations.size()},
            {"illuminant_1", p.calibrations.empty() ? 0u : static_cast<uint32_t>(p.calibrations[0].illuminant)},
            {"illuminant_2", p.calibrations.size() < 2 ? 0u : static_cast<uint32_t>(p.calibrations[1].illuminant)},
            {"has_forward_matrix", (f & SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX) != 0u},
            {"has_hue_sat_map", (f & SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP) != 0u},
            {"has_look_table", (f & SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE) != 0u},
            {"has_tone_curve", (f & SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE) != 0u},
        });
    }
    const std::string text = arr.dump();
    void* mem = std::malloc(text.size());
    if (!mem && !text.empty()) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    if (!text.empty()) std::memcpy(mem, text.data(), text.size());
    out_json_blob->data = mem;
    out_json_blob->size_bytes = text.size();
    return SONY2FUJI_STATUS_OK;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeExtractCaptureMetadataJson(
    JNIEnv* env, jclass, jstring input) {
    if (!input) return nullptr;
    const std::string path = rawlab::jni_domain::fromJString(env, input);
    if (env->ExceptionCheck() || path.empty()) return nullptr;
    rawlab::jni_domain::BlobGuard jsonBlob;
    const sony2fuji_status status = sony2fuji_extract_capture_metadata_json(path.c_str(), &jsonBlob.value);
    if (status != SONY2FUJI_STATUS_OK || !jsonBlob.value.data || jsonBlob.value.size_bytes == 0) {
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, jsonBlob);
}
