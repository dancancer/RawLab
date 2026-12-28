#include "sony2fuji/ffi/sony2fuji_subject_mask.h"

#include "pipeline/sdr/subject_mask_detector.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>

using namespace sony2fuji;

namespace {

constexpr uint32_t kMaxPictureEdge = 2048;
constexpr size_t kMaxDeviceIdBytes = 256;

char* copyText(const std::string& text) {
    auto* copy = static_cast<char*>(std::malloc(text.size() + 1u));
    if (!copy) throw std::bad_alloc();
    std::memcpy(copy, text.c_str(), text.size() + 1u);
    return copy;
}

bool parseRequest(const sony2fuji_subject_mask_request_v1& in, subject::DetectRequest& out) {
    if (in.version != SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION || in.struct_size != sizeof(in)) return false;
    if (in.pixel_format != SONY2FUJI_PIXEL_RGB8 && in.pixel_format != SONY2FUJI_PIXEL_RGBA8 &&
        in.pixel_format != SONY2FUJI_PIXEL_BGRA8) return false;
    auto& picture = out.picture;
    picture = {in.pixels, in.width, in.height, in.row_bytes, in.pixel_format == SONY2FUJI_PIXEL_RGB8 ? 3 : 4,
               in.pixel_format == SONY2FUJI_PIXEL_BGRA8};
    if (!in.pixels || in.width == 0u || in.height == 0u || std::max(in.width, in.height) > kMaxPictureEdge ||
        in.row_bytes < static_cast<size_t>(in.width) * picture.channels) return false;
    if (in.level < SONY2FUJI_SUBJECT_FAST || in.level > SONY2FUJI_SUBJECT_FINE) return false;
    out.level = static_cast<subject::Level>(in.level);
    if (in.has_box != 0) {
        out.box = subject::Box{in.box[0], in.box[1], in.box[2], in.box[3]};
        if (!out.box->valid()) return false;
    }
    for (size_t i = 0; i < out.modelDirectories.size(); ++i)
        if (in.model_directories[i]) out.modelDirectories[i] = in.model_directories[i];
    if (in.is_cancelled)
        out.cancelled = [callback = in.is_cancelled, context = in.cancel_context] { return callback(context) != 0; };
    return true;
}

}

extern "C" {

int32_t sony2fuji_subject_mask_available(void) {
    try {
        return subject::hardwareRuntime().gpuAvailable() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

const char* sony2fuji_subject_mask_catalog_key(sony2fuji_subject_level level) {
#if defined(__APPLE__)
    (void)level;
    return nullptr;
#else
#if defined(_WIN32)
    static constexpr const char* kKeys[] = {
        "subject-mask-directml-512", "subject-mask-directml-768", "subject-mask-directml-1024"};
#else
    static constexpr const char* kKeys[] = {
        "subject-mask-webgpu-512", "subject-mask-webgpu-768", "subject-mask-webgpu-1024"};
#endif
    return level >= SONY2FUJI_SUBJECT_FAST && level <= SONY2FUJI_SUBJECT_FINE ? kKeys[level] : nullptr;
#endif
}

sony2fuji_status sony2fuji_subject_mask_detect(const sony2fuji_subject_mask_request_v1* request,
                                               sony2fuji_subject_mask_result_v1* out_result) {
    return sony2fuji_subject_mask_detect_on(request, nullptr, out_result);
}

sony2fuji_status sony2fuji_subject_mask_detect_on(const sony2fuji_subject_mask_request_v1* request, const char* ai_device,
                                                  sony2fuji_subject_mask_result_v1* out_result) {
    if (!out_result) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_result = {};
    subject::DetectRequest parsed;
    try {
        if (ai_device) parsed.device = ai_device;
        if (parsed.device.size() > kMaxDeviceIdBytes || !request || !parseRequest(*request, parsed))
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        const auto detected = subject::detect(parsed, subject::hardwareRuntime());
        out_result->level = static_cast<sony2fuji_subject_level>(detected.level);
        if (!detected.message.empty()) out_result->message = copyText(detected.message);
        if (detected.outcome == subject::Outcome::Ok) {
            out_result->data = copyText(detected.data);
            out_result->source = copyText("birefnet-lite-" + std::to_string(subject::spec(detected.level).inputSize) + "/subject/1");
            out_result->width = detected.width;
            out_result->height = detected.height;
        }
        out_result->outcome = static_cast<sony2fuji_subject_outcome>(detected.outcome);
    } catch (const std::bad_alloc&) {
        sony2fuji_subject_mask_release(out_result);
        out_result->outcome = SONY2FUJI_SUBJECT_OUT_OF_MEMORY;
    } catch (const std::exception&) {
        sony2fuji_subject_mask_release(out_result);
        out_result->outcome = SONY2FUJI_SUBJECT_FAILED;
    }
    return SONY2FUJI_STATUS_OK;
}

void sony2fuji_subject_mask_release(sony2fuji_subject_mask_result_v1* result) {
    if (!result) return;
    std::free(result->data);
    std::free(result->source);
    std::free(result->message);
    *result = {};
}

sony2fuji_status sony2fuji_subject_lens_mark(int32_t distortion_active, int32_t auto_crop, const char* profile_id,
                                             int32_t has_focal, double focal, int32_t has_crop_factor, double crop_factor,
                                             char out[16]) {
    if (!out) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    out[0] = '\0';
    try {
        const std::string mark = subject::lensMark(
            distortion_active != 0, auto_crop != 0, profile_id ? profile_id : "",
            has_focal != 0 ? std::optional<double>(focal) : std::nullopt,
            has_crop_factor != 0 ? std::optional<double>(crop_factor) : std::nullopt);
        std::memcpy(out, mark.c_str(), mark.size() + 1u);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception&) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status sony2fuji_subject_restore_vision_border(float* values, uint32_t width, uint32_t height, size_t row_bytes) {
    if (!values || width == 0u || height == 0u || row_bytes / sizeof(float) < width) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        subject::restoreVisionBorder(values, width, height, row_bytes);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    }
}

}
