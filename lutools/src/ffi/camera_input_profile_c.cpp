#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/camera_input_profile.h"
#include "sony2fuji/raw_processor.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace {

static_assert(sizeof(sony2fuji_camera_input_profile_info) == 632,
              "sony2fuji_camera_input_profile_info must remain zero-padding 632 bytes");

constexpr uint64_t kMaxProbeFileBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kMaxDngFileBytes = 512ull * 1024ull * 1024ull;

std::string sha256ToHex(const std::array<uint8_t, 32>& digest) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t b : digest) {
        oss << std::setw(2) << static_cast<unsigned>(b);
    }
    return oss.str();
}

void copyTruncated(char* dst, size_t dstSize, const std::string& src) {
    if (!dst || dstSize == 0) return;
    const size_t n = std::min(dstSize - 1, src.size());
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

sony2fuji_status readBoundedFile(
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
    const uint64_t fileSize = std::filesystem::file_size(fsPath, ec);
    if (ec) return SONY2FUJI_STATUS_IO_ERROR;
    if (fileSize > maxBytes) {
        outTooLarge = true;
        return SONY2FUJI_STATUS_UNSUPPORTED;
    }
    std::ifstream ifs(fsPath, std::ios::binary);
    if (!ifs) return SONY2FUJI_STATUS_IO_ERROR;
    outBytes.resize(static_cast<size_t>(fileSize));
    if (fileSize > 0) {
        ifs.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(fileSize));
        if (!ifs) return SONY2FUJI_STATUS_IO_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

uint32_t profileFlags(const sony2fuji::CameraInputProfile& p) {
    uint32_t flags = 0;
    for (const auto& c : p.calibrations) {
        if (c.hasForwardMatrix) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX;
        if (!c.hueSatMap.entries.empty()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP;
    }
    if (!p.lookTable.entries.empty()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE;
    if (p.tone.has_value()) flags |= SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE;
    return flags;
}

sony2fuji_status assignUtf8Blob(const std::string& text, sony2fuji_blob* outBlob) {
    sony2fuji_release_blob(outBlob);
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    void* mem = std::malloc(text.size());
    if (!mem && !text.empty()) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    if (!text.empty()) std::memcpy(mem, text.data(), text.size());
    outBlob->data = mem;
    outBlob->size_bytes = text.size();
    return SONY2FUJI_STATUS_OK;
}

} // namespace

extern "C" {

sony2fuji_status sony2fuji_probe_camera_input_profile(
    const char* dcp_path,
    const char* raw_path,
    sony2fuji_camera_input_profile_info* out_info
) {
    if (!dcp_path || dcp_path[0] == '\0' || !out_info) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    if (out_info->version != SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION ||
        out_info->struct_size != sizeof(sony2fuji_camera_input_profile_info)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    const uint32_t ver = out_info->version;
    const uint32_t sz = out_info->struct_size;
    std::memset(out_info, 0, sizeof(*out_info));
    out_info->version = ver;
    out_info->struct_size = sz;

    try {
        std::vector<uint8_t> bytes;
        bool tooLarge = false;
        const sony2fuji_status readSt = readBoundedFile(dcp_path, kMaxProbeFileBytes, bytes, tooLarge);
        if (tooLarge) {
            out_info->error_code = SONY2FUJI_INPUT_PROFILE_TOO_LARGE;
            return SONY2FUJI_STATUS_UNSUPPORTED;
        }
        if (readSt != SONY2FUJI_STATUS_OK) {
            return readSt;
        }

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
        out_info->flags = profileFlags(p);
        out_info->default_black_render = p.defaultBlackRender;
        out_info->baseline_exposure_offset = p.baselineExposureOffset;
        copyTruncated(out_info->sha256_hex, sizeof(out_info->sha256_hex), sha256ToHex(p.sha256));
        copyTruncated(out_info->unique_camera_model, sizeof(out_info->unique_camera_model), p.uniqueCameraModel);
        copyTruncated(out_info->profile_name, sizeof(out_info->profile_name), p.profileName);

        if (raw_path && raw_path[0] != '\0') {
            sony2fuji::RAWProcessor raw;
            const auto loadRc = raw.inspectFile(raw_path);
            if (loadRc != sony2fuji::ErrorCode::Success) {
                out_info->matches_raw = 0;
                out_info->raw_error_code = SONY2FUJI_INPUT_PROFILE_UNSUPPORTED_SOURCE;
            } else {
                sony2fuji::CameraInputProfileError rawReason = sony2fuji::CameraInputProfileError::None;
                const bool ok = raw.supportsCameraInputProfile(p, &rawReason);
                out_info->matches_raw = ok ? 1u : 0u;
                out_info->raw_error_code = static_cast<uint32_t>(rawReason);
            }
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        out_info->error_code = SONY2FUJI_INPUT_PROFILE_MALFORMED;
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_list_dng_embedded_profiles(
    const char* dng_path,
    sony2fuji_blob* out_json_blob
) {
    sony2fuji_release_blob(out_json_blob);
    if (!dng_path || dng_path[0] == '\0' || !out_json_blob) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        std::vector<uint8_t> bytes;
        bool tooLarge = false;
        const sony2fuji_status readSt = readBoundedFile(dng_path, kMaxDngFileBytes, bytes, tooLarge);
        if (tooLarge) return SONY2FUJI_STATUS_UNSUPPORTED;
        if (readSt != SONY2FUJI_STATUS_OK) return readSt;

        const auto profiles = sony2fuji::readDngEmbeddedProfiles(bytes.data(), bytes.size());
        nlohmann::json arr = nlohmann::json::array();
        for (size_t i = 0; i < profiles.size(); ++i) {
            const auto& p = profiles[i];
            const uint32_t f = profileFlags(p);
            nlohmann::json item = {
                {"dng_profile_index", i},
                {"profile_name", p.profileName},
                {"unique_camera_model", p.uniqueCameraModel},
                {"sha256", sha256ToHex(p.sha256)},
                {"calibration_count", p.calibrations.size()},
                {"illuminant_1", p.calibrations.empty() ? 0u : static_cast<uint32_t>(p.calibrations[0].illuminant)},
                {"illuminant_2", p.calibrations.size() < 2 ? 0u : static_cast<uint32_t>(p.calibrations[1].illuminant)},
                {"has_forward_matrix", (f & SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX) != 0u},
                {"has_hue_sat_map", (f & SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP) != 0u},
                {"has_look_table", (f & SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE) != 0u},
                {"has_tone_curve", (f & SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE) != 0u},
            };
            arr.push_back(std::move(item));
        }
        return assignUtf8Blob(arr.dump(), out_json_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

} // extern "C"
