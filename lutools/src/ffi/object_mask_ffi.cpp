#include "sony2fuji/ffi/sony2fuji_object_mask.h"

#include "ffi/object_mask_handle.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <utility>

using namespace sony2fuji;

namespace {

constexpr uint32_t kMaxPictureEdge = 2048;
constexpr size_t kMaxDeviceIdBytes = 256;

static_assert(SONY2FUJI_OBJECT_MAX_POINTS == object::kMaxPoints);
static_assert(SONY2FUJI_OBJECT_EDGE_FINE == static_cast<int>(object::Edge::Fine) && SONY2FUJI_OBJECT_EDGE_SAM == static_cast<int>(object::Edge::Sam));

template <typename Byte>
Byte* copyBytes(const void* data, size_t size) {
    auto* copy = static_cast<Byte*>(std::malloc(size));
    if (!copy) throw std::bad_alloc();
    std::memcpy(copy, data, size);
    return copy;
}
char* copyText(const std::string& text) { return copyBytes<char>(text.c_str(), text.size() + 1u); }

template <typename Struct>
bool current(const Struct* in) { return in && in->version == SONY2FUJI_OBJECT_MASK_VERSION && in->struct_size == sizeof(Struct); }

template <typename Struct>
std::function<bool()> cancelCheck(const Struct& in) {
    if (!in.is_cancelled) return {};
    return [callback = in.is_cancelled, context = in.cancel_context] { return callback(context) != 0; };
}

bool parseOpen(const sony2fuji_object_open_request_v1& in, object::OpenRequest& out) {
    if (in.pixel_format != SONY2FUJI_PIXEL_RGB8 && in.pixel_format != SONY2FUJI_PIXEL_RGBA8 &&
        in.pixel_format != SONY2FUJI_PIXEL_BGRA8) return false;
    out.picture = {in.pixels, in.width, in.height, in.row_bytes, in.pixel_format == SONY2FUJI_PIXEL_RGB8 ? 3 : 4,
                   in.pixel_format == SONY2FUJI_PIXEL_BGRA8};
    if (!in.pixels || in.width == 0u || in.height == 0u || std::max(in.width, in.height) > kMaxPictureEdge ||
        in.row_bytes < static_cast<size_t>(in.width) * out.picture.channels) return false;
    if (in.model_directory) out.modelDirectory = in.model_directory;
    if (in.ai_device) out.device = in.ai_device;
    if (out.device.size() > kMaxDeviceIdBytes) return false;
    out.cancelled = cancelCheck(in);
    return true;
}

bool parsePrompt(const sony2fuji_object_prompt_v1& in, object::Prompt& out) {
    if (in.point_count > SONY2FUJI_OBJECT_MAX_POINTS || (in.point_count > 0u && !in.points)) return false;
    if (in.has_box != 0) out.box = subject::Box{in.box[0], in.box[1], in.box[2], in.box[3]};
    for (uint32_t i = 0; i < in.point_count; ++i) out.points.push_back({in.points[i].x, in.points[i].y, in.points[i].add != 0});
    return object::valid(out);
}

bool parseOptions(const sony2fuji_object_refine_options_v1& in, object::RefineOptions& out) {
    if (in.fine_level < SONY2FUJI_SUBJECT_FAST || in.fine_level > SONY2FUJI_SUBJECT_FINE) return false;
    out.fineLevel = static_cast<subject::Level>(in.fine_level);
    for (size_t i = 0; i < out.fineModelDirectories.size(); ++i)
        if (in.fine_model_directories[i]) out.fineModelDirectories[i] = in.fine_model_directories[i];
    out.freePixels = in.free_pixels;
    out.freeChars = in.free_chars;
    return true;
}

void fill(const object::Result& from, sony2fuji_object_result_v1& to) {
    if (!from.message.empty()) to.message = copyText(from.message);
    if (!from.mask.pixels.empty()) {
        to.data = copyText(from.mask.data);
        to.source = copyText(from.source);
        to.pixels = copyBytes<uint8_t>(from.mask.pixels.data(), from.mask.pixels.size());
        to.width = from.mask.width;
        to.height = from.mask.height;
        std::copy(std::begin(from.mask.rect), std::end(from.mask.rect), to.rect);
        to.edge = static_cast<sony2fuji_object_edge>(from.edge);
    }
    to.outcome = static_cast<sony2fuji_subject_outcome>(from.outcome);
}

// body 返回 false 表示参数不对。异常不能穿过 C 接口，变成 outcome。
template <typename Body>
sony2fuji_status guarded(sony2fuji_object_result_v1& out, const Body& body) {
    try {
        if (!body()) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    } catch (const std::bad_alloc&) {
        sony2fuji_object_result_release(&out);
        out.outcome = SONY2FUJI_SUBJECT_OUT_OF_MEMORY;
    } catch (const std::exception&) {
        sony2fuji_object_result_release(&out);
        out.outcome = SONY2FUJI_SUBJECT_FAILED;
    }
    return SONY2FUJI_STATUS_OK;
}

}

extern "C" {

int32_t sony2fuji_object_mask_available(void) {
    try {
        return object::hardwareRuntime({}).hardware.gpuAvailable() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

const char* sony2fuji_object_mask_catalog_key(void) { return object::catalogKey(); }

sony2fuji_status sony2fuji_object_session_open(const sony2fuji_object_open_request_v1* request,
                                               sony2fuji_object_session** out_session,
                                               sony2fuji_object_result_v1* out_result) {
    if (out_session) *out_session = nullptr;
    if (out_result) *out_result = {};
    if (!out_session || !out_result) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return guarded(*out_result, [&] {
        object::OpenRequest parsed;
        if (!current(request) || !parseOpen(*request, parsed)) return false;
        auto handle = std::make_unique<sony2fuji_object_session>();
        object::Result result;
        handle->session = object::Session::open(parsed, object::hardwareRuntime(parsed.device), result);
        fill(result, *out_result);
        if (handle->session) *out_session = handle.release();
        return true;
    });
}

sony2fuji_status sony2fuji_object_session_select(sony2fuji_object_session* session, const sony2fuji_object_prompt_v1* prompt,
                                                 sony2fuji_object_result_v1* out_result) {
    if (!out_result) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_result = {};
    return guarded(*out_result, [&] {
        object::Prompt parsed;
        if (!session || !current(prompt) || !parsePrompt(*prompt, parsed)) return false;
        fill(session->session->select(parsed, cancelCheck(*prompt)), *out_result);
        return true;
    });
}

sony2fuji_status sony2fuji_object_session_refine(sony2fuji_object_session* session, const sony2fuji_object_prompt_v1* prompt,
                                                 const sony2fuji_object_refine_options_v1* options,
                                                 sony2fuji_object_result_v1* out_result) {
    if (!out_result) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_result = {};
    return guarded(*out_result, [&] {
        object::Prompt parsed;
        object::RefineOptions limits;
        if (!session || !current(prompt) || !parsePrompt(*prompt, parsed) || !current(options) || !parseOptions(*options, limits)) return false;
        fill(session->session->refine(parsed, limits, cancelCheck(*prompt)), *out_result);
        return true;
    });
}

void sony2fuji_object_session_idle(sony2fuji_object_session* session) {
    if (session) session->session->idle();
}

void sony2fuji_object_session_close(sony2fuji_object_session* session) { delete session; }

void sony2fuji_object_result_release(sony2fuji_object_result_v1* result) {
    if (!result) return;
    std::free(result->data);
    std::free(result->source);
    std::free(result->pixels);
    std::free(result->message);
    *result = {};
}

}
