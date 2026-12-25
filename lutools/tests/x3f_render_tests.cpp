#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/raw_processor.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/x3f_processor.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
using Session = std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)>;
Session session() {
    sony2fuji_session* result = nullptr;
    require(sony2fuji_session_create(&result) == SONY2FUJI_STATUS_OK, "create session");
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION; gpu.struct_size = sizeof(gpu);
    gpu.mode = SONY2FUJI_GPU_OFF;
    require(sony2fuji_session_set_gpu_config(result, &gpu) == SONY2FUJI_STATUS_OK, "CPU mode");
    return Session(result, sony2fuji_session_destroy);
}
struct Render { uint32_t width, height; std::vector<uint8_t> pixels; };
struct TemporaryDirectory {
    std::filesystem::path path;
    TemporaryDirectory() : path(std::filesystem::temp_directory_path() /
        ("rawlab-x3f-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        require(std::filesystem::create_directory(path), "create test workspace");
    }
    ~TemporaryDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
};
Render render(sony2fuji_session* s, const char* path, sony2fuji_x3f_mode mode, float ev = 0) {
    require(sony2fuji_session_set_x3f_mode(s, mode) == SONY2FUJI_STATUS_OK, "set X3F mode");
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path;
    request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500;
    std::fill(std::begin(request.wb_mul), std::end(request.wb_mul), 1);
    request.brightness = request.contrast = request.saturation = 1;
    request.exposure_ev = ev;
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGB8;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    sony2fuji_buffer buffer{};
    const auto status = sony2fuji_process(s, &request, &buffer);
    if (status != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error(std::string(sony2fuji_status_message(status)) + ": " + sony2fuji_session_x3f_error(s));
    }
    const auto* bytes = static_cast<const uint8_t*>(buffer.data);
    Render result{buffer.width, buffer.height, std::vector<uint8_t>(bytes, bytes + buffer.size_bytes)};
    sony2fuji_release_buffer(&buffer);
    return result;
}

void replacedSource(const char* source) {
    std::ifstream original(std::filesystem::u8path(source), std::ios::binary);
    unsigned char header[232]{};
    original.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!original || header[4] != 2 || header[6] != 2) return;
    TemporaryDirectory temp;
    const auto input = temp.path / "source.X3F", replacement = temp.path / "replacement.X3F";
    std::filesystem::copy_file(source, input);
    const auto stamp = std::filesystem::last_write_time(input);
    const auto size = std::filesystem::file_size(input);
    auto cached = session();
    const auto before = render(cached.get(), input.u8string().c_str(), SONY2FUJI_X3F_NORMAL);
    std::filesystem::copy_file(input, replacement);
    std::filesystem::permissions(replacement, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    int slot = -1;
    for (int i = 0; i < 32; ++i) if (header[72 + i] == 1) slot = i;
    require(slot >= 0, "fixture has saved exposure");
    uint32_t bits = 0;
    for (int i = 0; i < 4; ++i) bits |= uint32_t(header[104 + slot * 4 + i]) << (8 * i);
    float exposure; std::memcpy(&exposure, &bits, sizeof(bits)); exposure += .25f;
    std::memcpy(&bits, &exposure, sizeof(bits));
    unsigned char value[4]; for (int i = 0; i < 4; ++i) value[i] = bits >> (8 * i);
    {
        std::fstream edit(replacement, std::ios::binary | std::ios::in | std::ios::out);
        edit.seekp(104 + slot * 4); edit.write(reinterpret_cast<const char*>(value), 4);
        require(bool(edit), "modify only temporary copy");
    }
    std::error_code replaceError;
    std::filesystem::remove(input, replaceError);
#ifdef _WIN32
    // LibRaw 的 Windows 流没有 FILE_SHARE_DELETE；此平台不能制造打开期间的同路径替换。
    if (replaceError.value() == 32) {
        std::cout << "SKIP same-path replacement: Windows LibRaw input denies file deletion while open\n";
        return;
    }
#endif
    require(!replaceError, "remove temporary source for replacement");
    std::filesystem::rename(replacement, input);
    std::filesystem::last_write_time(input, stamp);
    require(std::filesystem::file_size(input) == size && std::filesystem::last_write_time(input) == stamp,
            "replacement retains size and timestamp");
    const auto after = render(cached.get(), input.u8string().c_str(), SONY2FUJI_X3F_NORMAL);
    auto fresh = session();
    const auto expected = render(fresh.get(), input.u8string().c_str(), SONY2FUJI_X3F_NORMAL);
    require(after.pixels != before.pixels && after.pixels == expected.pixels, "source replacement invalidates decode cache");
    std::cout << "PASS same-path same-size same-mtime X3F replacement\n";
}

void cancellation(const char* source) {
    sony2fuji::RAWProcessor processor;
    require(processor.loadFile(source) == sony2fuji::ErrorCode::Success, "load cancellation fixture");
    const auto started = std::chrono::steady_clock::now();
    const auto callback = [](void* context) -> int32_t {
        const auto start = *static_cast<const std::chrono::steady_clock::time_point*>(context);
        return std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(75);
    };
    bool cancelled = false;
    sony2fuji::ImageData output;
    {
        sony2fuji::ProcessingCancellationScope scope({callback, const_cast<std::chrono::steady_clock::time_point*>(&started)});
        sony2fuji::RAWProcessOptions options; options.x3fMode = sony2fuji::X3fMode::Normal;
        try { processor.process(options, output); } catch (const sony2fuji::ProcessingCancelled&) { cancelled = true; }
    }
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    require(cancelled && output.pixels.empty(), "in-flight native cancellation does not publish pixels");
    require(milliseconds < 2000, "native cancellation must reach the decoder promptly");
    std::cout << "PASS native X3F cancellation " << milliseconds << " ms\n";
}

void formatIdentity() {
    const auto fixture = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "linear-uncompressed.dng";
    TemporaryDirectory temp;
    const auto disguised = temp.path / "incorrect.X3F";
    std::filesystem::copy_file(fixture, disguised);
    sony2fuji_x3f_mode mode = SONY2FUJI_X3F_NORMAL;
    require(sony2fuji_x3f_default_mode("", &mode) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "empty default-mode path is invalid");
    const auto missing = temp.path / "missing.X3F";
    require(sony2fuji_x3f_default_mode(missing.u8string().c_str(), &mode) == SONY2FUJI_STATUS_IO_ERROR,
            "missing default-mode source retains IO error");
    require(sony2fuji_x3f_default_mode(disguised.u8string().c_str(), &mode) == SONY2FUJI_STATUS_OK &&
            mode == SONY2FUJI_X3F_LEGACY, "non-FOVb X3F extension keeps LibRaw legacy compatibility");
    sony2fuji::RAWProcessor processor;
    require(processor.loadFile(disguised.u8string()) == sony2fuji::ErrorCode::Success, "LibRaw recognizes renamed DNG");
    sony2fuji::RAWProcessOptions options; options.x3fMode = sony2fuji::X3fMode::Normal;
    sony2fuji::ImageData image;
    require(processor.process(options, image) == sony2fuji::ErrorCode::InvalidFormat && image.pixels.empty(),
            "an X3F name cannot silently select a different decoder in normal mode");
    require(processor.loadFile(fixture.u8string()) == sony2fuji::ErrorCode::Success, "ordinary DNG still loads");
    require(processor.process(options, image) == sony2fuji::ErrorCode::Success, "X3F mode does not override other RAW formats");
    const auto normal = image.pixels;
    options.x3fMode = sony2fuji::X3fMode::Legacy;
    require(processor.process(options, image) == sony2fuji::ErrorCode::Success, "ordinary DNG legacy mode");
    require(normal.size() == image.pixels.size() &&
            std::memcmp(normal.data(), image.pixels.data(), normal.size() * sizeof(sony2fuji::RGB)) == 0,
            "non-X3F pixels remain unchanged");
}

sony2fuji_x3f_mode defaultMode(const char* path) {
    sony2fuji_x3f_mode mode = SONY2FUJI_X3F_NORMAL;
    require(sony2fuji_x3f_default_mode(path, &mode) == SONY2FUJI_STATUS_OK,
            "X3F default query succeeds for a valid source");
    return mode;
}

void familyDispatchCapabilities() {
    const bool available = sony2fuji_x3f_available() != 0;
    for (const char* supported : {
             "DP1", "SIGMA DP1", "DP1S", "SIGMA DP1S", "DP1X", "SIGMA DP1X",
             "DP2", "SIGMA DP2", "DP2S", "SIGMA DP2S", "DP2X", "SIGMA DP2X",
             "SD9", "SIGMA SD9", "SD10", "SIGMA SD10", "SD14", "SIGMA SD14", "SD15", "SIGMA SD15",
             "SD1", "SIGMA SD1", "DP2 Merrill", "SIGMA SD1 Merrill",
             "dp2 Quattro", "sd Quattro H"}) {
        require(sony2fuji::x3fModelSupported(supported) == available,
                "Sigma Foveon Classic/Merrill/Quattro models use Normal when available");
    }
    require(!sony2fuji::x3fModelSupported("x530"), "Polaroid x530 uses Legacy");
    require(!sony2fuji::x3fModelSupported("Polaroid x530"), "Polaroid x530 uses Legacy");
}

void errorSemantics(const char* path) {
    auto s = session();
    require(sony2fuji_session_set_x3f_mode(s.get(), SONY2FUJI_X3F_NORMAL) == SONY2FUJI_STATUS_OK, "normal error probe");
    sony2fuji_lens_correction_config lens{};
    lens.version = SONY2FUJI_LENS_CORRECTION_CONFIG_VERSION; lens.struct_size = sizeof(lens); lens.distortion = 1;
    require(sony2fuji_session_set_lens_correction(s.get(), &lens) == SONY2FUJI_STATUS_OK, "lens error probe");
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path;
    request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGBA8;
    request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500;
    request.brightness = request.contrast = request.saturation = 1;
    std::fill(std::begin(request.wb_mul), std::end(request.wb_mul), 1);
    request.intent = SONY2FUJI_INTENT_PREVIEW; request.preview_long_edge = 32;
    sony2fuji_buffer buffer{};
    require(sony2fuji_process(s.get(), &request, &buffer) == SONY2FUJI_STATUS_UNSUPPORTED, "normal lens rejection");
    require(std::string(sony2fuji_session_x3f_error(s.get())).find("lens") != std::string::npos, "normal lens error is specific");
    float ev = 0; request.version = 0;
    require(sony2fuji_session_estimate_auto_exposure(s.get(), &request, &ev) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "invalid meter request");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0, "meter failure does not reuse a previous X3F error");

    request.version = SONY2FUJI_REQUEST_VERSION;
    require(sony2fuji_process(s.get(), &request, &buffer) == SONY2FUJI_STATUS_UNSUPPORTED, "normal lens rejection before process invalid-arg check");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) > 0, "normal lens error recorded");
    request.version = 0;
    require(sony2fuji_process(s.get(), &request, &buffer) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "invalid process request");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0, "process validation failure does not reuse a previous X3F error");

    request.version = SONY2FUJI_REQUEST_VERSION;
    require(sony2fuji_process(s.get(), &request, &buffer) == SONY2FUJI_STATUS_UNSUPPORTED, "normal lens rejection before session_render invalid-arg check");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) > 0, "normal lens error recorded again");
    sony2fuji_render_options_v1 invalidOptions{};
    require(sony2fuji_session_render(s.get(), &invalidOptions, "{}", &buffer, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "invalid session_render options");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0,
            "session_render validation failure does not reuse a previous X3F error");
}

void librawLoadErrorDiagnostics() {
    TemporaryDirectory temp;
    const auto brokenX3f = temp.path / "broken.X3F";
    {
        std::ofstream out(brokenX3f, std::ios::binary);
        out.write("FOVb\0\0\0\0", 8);
    }
    const auto brokenArw = temp.path / "broken.ARW";
    {
        std::ofstream out(brokenArw, std::ios::binary);
        out.write("NOT_A_RAW_FILE", 14);
    }
    auto makeRequest = [](const char* path) {
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION; req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_RAW; req.input_path = path;
        req.output_target = SONY2FUJI_TARGET_BUFFER; req.output_format = SONY2FUJI_OUTPUT_RGBA8;
        req.wb_mode = SONY2FUJI_WB_CAMERA; req.temperature = 6500;
        req.brightness = req.contrast = req.saturation = 1;
        std::fill(std::begin(req.wb_mul), std::end(req.wb_mul), 1);
        req.intent = SONY2FUJI_INTENT_PREVIEW; req.preview_long_edge = 32;
        return req;
    };
    auto s = session();
    require(sony2fuji_session_set_x3f_mode(s.get(), SONY2FUJI_X3F_NORMAL) == SONY2FUJI_STATUS_OK, "set x3f normal");
    sony2fuji_buffer buf{};
    auto x3fPath = brokenX3f.u8string();
    auto x3fReq = makeRequest(x3fPath.c_str());
    const auto x3fStatus = sony2fuji_process(s.get(), &x3fReq, &buf);
    require(x3fStatus != SONY2FUJI_STATUS_OK, "broken FOVb must fail");
    const std::string x3fMsg = sony2fuji_session_x3f_error(s.get());
    require(x3fMsg.find("LibRaw open failed:") != std::string::npos,
            "broken X3F load failure must expose LibRaw reason in x3f_error");

    sony2fuji_hdr_source_info_v1 hdrInfo{};
    hdrInfo.version = SONY2FUJI_HDR_VERSION; hdrInfo.struct_size = sizeof(hdrInfo);
    sony2fuji_hdr_diagnostic_v1 hdrDiag{};
    hdrDiag.version = SONY2FUJI_HDR_VERSION; hdrDiag.struct_size = sizeof(hdrDiag);
    require(sony2fuji_hdr_probe_camera_raw(x3fPath.c_str(), &hdrInfo, &hdrDiag) == SONY2FUJI_STATUS_UNSUPPORTED &&
            hdrDiag.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_RAW,
            "broken FOVb X3F must report NotHDR/UNSUPPORTED_RAW instead of HDR failure");

    auto arwPath = brokenArw.u8string();
    auto arwReq = makeRequest(arwPath.c_str());
    const auto arwStatus = sony2fuji_process(s.get(), &arwReq, &buf);
    require(arwStatus != SONY2FUJI_STATUS_OK, "broken ARW must fail");
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0,
            "non-X3F RAW failure must not populate x3f_error");

    const auto dngFixture = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "linear-uncompressed.dng";
    if (std::filesystem::exists(dngFixture)) {
        const auto disguisedX3f = temp.path / "disguised.X3F";
        std::filesystem::copy_file(dngFixture, disguisedX3f);
        auto disguisedPath = disguisedX3f.u8string();
        auto anchorReq = makeRequest(disguisedPath.c_str());
        anchorReq.wb_mode = SONY2FUJI_WB_TEMPERATURE;
        require(sony2fuji_session_set_raw_exposure_mode(s.get(), SONY2FUJI_EXPOSURE_PREVIEW) == SONY2FUJI_STATUS_OK,
                "set raw exposure preview mode");
        const auto anchorStatus = sony2fuji_process(s.get(), &anchorReq, &buf);
        require(anchorStatus != SONY2FUJI_STATUS_OK, "non-FOVb .X3F preview anchor must fail");
        require(std::string(sony2fuji_session_x3f_error(s.get())).find("FOVb") != std::string::npos,
                "preview-anchor X3F failure must preserve x3f_error");

        sony2fuji::RAWProcessor reused;
        int w = 0, h = 0; uint64_t px = 0;
        reused.loadFile(dngFixture.u8string());
        require(reused.getWidth() > 0, "baseline RAWProcessor loaded DNG before X3F HDR probe");
        require(reused.inspectCameraHDR(x3fPath, w, h, px) == sony2fuji::ErrorCode::InvalidFormat,
                "reused RAWProcessor rejects FOVb X3F in inspectCameraHDR");
        require(reused.getWidth() == 0, "inspectCameraHDR short-circuit invalidates prior RAWProcessor state");
    }
    std::cout << "PASS X3F LibRaw load error diagnostics\n";
}

// 直接比较线性浮点：8 位输出看不出高光超出白色的部分和中间调的小差别。
sony2fuji::ImageData normalPixels(const std::filesystem::path& path, std::string& note) {
    sony2fuji::RAWProcessor processor;
    require(processor.loadFile(path.u8string(), sony2fuji::X3fMode::Normal) == sony2fuji::ErrorCode::Success, "load X3F variant");
    sony2fuji::RAWProcessOptions options;
    options.x3fMode = sony2fuji::X3fMode::Normal;
    options.outputLinear = true;
    sony2fuji::ImageData image;
    if (processor.process(options, image) != sony2fuji::ErrorCode::Success) throw std::runtime_error("X3F variant: " + processor.getLastError());
    note = processor.getLastError();
    return image;
}

void requireSamePhoto(const std::filesystem::path& actual, const std::filesystem::path& expected, const char* message) {
    std::string actualNote, expectedNote;
    const auto a = normalPixels(actual, actualNote), b = normalPixels(expected, expectedNote);
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size() &&
            std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(sony2fuji::RGB)) == 0, message);
    require(std::any_of(b.pixels.begin(), b.pixels.end(), [](const auto& p) { return std::max({p.r, p.g, p.b}) > 1; }),
            "variant keeps highlights above display white");
    require(actualNote.empty() && expectedNote.empty(), "another spelling is not reported as a replacement");
}

// 换用别的白平衡后照片能打开，会话里必须能读到换了什么；命中缓存时也要在。
void replacedWhiteBalanceNote(const std::filesystem::path& replaced, const char* original, const char* recorded) {
    auto s = session();
    const auto path = replaced.u8string();
    for (int pass = 0; pass < 2; ++pass) {
        render(s.get(), path.c_str(), SONY2FUJI_X3F_NORMAL);
        const std::string note = sony2fuji_session_x3f_error(s.get());
        require(note.find(recorded) != std::string::npos && note.find("\"Auto\"") != std::string::npos,
                "a replaced white balance stays readable after a successful render");
    }
    render(s.get(), path.c_str(), SONY2FUJI_X3F_LEGACY);
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0, "legacy render has no replacement note");
    render(s.get(), original, SONY2FUJI_X3F_NORMAL);
    require(std::strlen(sony2fuji_session_x3f_error(s.get())) == 0, "the note does not reach the next photo");
}

void merrillHeaderVariants(const char* source) {
    std::ifstream original(std::filesystem::u8path(source), std::ios::binary);
    unsigned char header[424]{};
    original.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!original || std::memcmp(header, "FOVb", 4) != 0) return;
    uint32_t version = 0;
    std::memcpy(&version, header + 4, 4);
    if (version != 0x30000u) return;

    auto findSlot = [&](unsigned char kind) -> int {
        for (int i = 0; i < 64; ++i) if (header[104 + i] == kind) return i;
        return -1;
    };
    const int s7 = findSlot(7), s8 = findSlot(8), s9 = findSlot(9);
    require(s7 >= 0 && s8 >= 0 && s9 >= 0, "Merrill fixture has color wheel slots 7..9");

    TemporaryDirectory temp;
    auto writeVariant = [&](const char* name, auto&& mutate) {
        const auto dst = temp.path / name;
        std::filesystem::copy_file(std::filesystem::u8path(source), dst);
        std::filesystem::permissions(dst, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
        {
            std::fstream file(dst, std::ios::binary | std::ios::in | std::ios::out);
            require(bool(file), "open Merrill variant for header mutation");
            mutate(file);
            file.flush();
            require(bool(file), "write Merrill variant header");
        }
        auto fresh = session();
        const auto rendered = render(fresh.get(), dst.u8string().c_str(), SONY2FUJI_X3F_NORMAL);
        require(rendered.width > 0 && rendered.height > 0 && !rendered.pixels.empty(),
                "Merrill variant rendered non-empty pixels");
    };

    {
        const auto lazyFail = temp.path / "lazy_reopen_fail.x3f";
        std::filesystem::copy_file(std::filesystem::u8path(source), lazyFail);
        std::filesystem::permissions(lazyFail, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
        sony2fuji::RAWProcessor proc;
        require(proc.loadFile(lazyFail.u8string(), sony2fuji::X3fMode::Normal) == sony2fuji::ErrorCode::Success,
                "metadata-only Normal X3F load succeeds before lazy reopen failure");
        {
            std::ofstream trunc(lazyFail, std::ios::binary | std::ios::trunc);
            trunc.write("FOVb\0\0\0\0", 8);
        }
        sony2fuji::RAWProcessOptions legacyOpts;
        legacyOpts.x3fMode = sony2fuji::X3fMode::Legacy;
        sony2fuji::ImageData out;
        require(proc.process(legacyOpts, out) != sony2fuji::ErrorCode::Success,
                "lazy Legacy reopen fails after source truncation");
        require(proc.getLastError().find("LibRaw open failed:") != std::string::npos,
                "ensureIdentificationMode failure preserves LibRaw open reason");
    }

    auto writeFloat = [](std::fstream& file, int slot, float value) {
        file.seekp(168 + slot * 4);
        file.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    writeVariant("merrill_spp_signed_color.x3f", [&](std::fstream& f) {
        writeFloat(f, s7, -0.05f);
        writeFloat(f, s8, 0.02f);
        writeFloat(f, s9, 0.0f);
    });
    writeVariant("merrill_spp_single_color.x3f", [&](std::fstream& f) {
        writeFloat(f, s7, 0.05f);
        writeFloat(f, s8, 0.0f);
        writeFloat(f, s9, 0.0f);
    });
    const int exposure = findSlot(1), saturation = findSlot(5);
    require(exposure >= 0 && saturation >= 0, "Merrill fixture has saved exposure and saturation");
    auto whiteBalance = [&](const char* wb, bool adjusted) {
        const auto dst = temp.path / (std::string(wb) + (adjusted ? "_adjusted.x3f" : ".x3f"));
        std::filesystem::copy_file(std::filesystem::u8path(source), dst);
        std::filesystem::permissions(dst, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
        std::fstream file(dst, std::ios::binary | std::ios::in | std::ios::out);
        char names[64]{};
        std::strncpy(names, wb, 31);
        std::memcpy(names + 32, header + 72, 32);
        if (adjusted) {
            std::memcpy(names + 32, "Vivid", 6);
            writeFloat(file, exposure, 1);
            writeFloat(file, saturation, 1);
        }
        file.seekp(40);
        file.write(names, sizeof(names));
        file.flush();
        require(bool(file), "write Merrill white balance variant");
        return dst;
    };
    for (const bool adjusted : {false, true}) {
        requireSamePhoto(whiteBalance("Shadow", adjusted), whiteBalance("Shade", adjusted), "Merrill Shadow renders as Shade");
        requireSamePhoto(whiteBalance("Florescent", adjusted), whiteBalance("Fluorescent", adjusted),
                         "Merrill Florescent renders as Fluorescent");
    }
    replacedWhiteBalanceNote(whiteBalance("ColorTemp", false), source, "\"ColorTemp\"");
    std::cout << "PASS Merrill SPP color wheel, white balance spellings and replacement note\n";
}

uint32_t littleEndian(const std::vector<uint8_t>& data, size_t at) {
    require(at + 4 <= data.size(), "offset inside X3F data");
    return data[at] | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24;
}

void putWord(std::vector<uint8_t>& data, size_t at, uint32_t value) {
    require(at + 4 <= data.size(), "offset inside X3F data");
    for (int i = 0; i < 4; ++i) data[at + i] = uint8_t(value >> (8 * i));
}

// Quattro 的白平衡编号在压缩的 CAMF（类型 5）里，改编号要先解开。
std::vector<uint8_t> decodeQuattroCamf(const std::vector<uint8_t>& file, size_t section) {
    require(littleEndian(file, section + 8) == 5, "Quattro fixture has a type 5 CAMF");
    std::vector<uint8_t> plain(littleEndian(file, section + 12));
    uint8_t accumulated = uint8_t(littleEndian(file, section + 16));
    const size_t table = section + 28;
    size_t bit = (table + 32) * 8;
    const auto nextBit = [&] {
        require(bit / 8 < file.size(), "CAMF bit stream inside file");
        const int value = file[bit / 8] >> (7 - bit % 8) & 1;
        ++bit;
        return value;
    };
    for (auto& byte : plain) {
        int code = 0, length = 0, size = -1;
        while (size < 0) {
            code = code << 1 | nextBit();
            require(++length <= 8, "known CAMF Huffman code");
            for (int i = 0; i < 14 && file[table + i * 2]; ++i) {
                if (file[table + i * 2] == length && file[table + i * 2 + 1] >> (8 - length) == code) size = i;
            }
        }
        int difference = 0;
        for (int i = 0; i < size; ++i) difference = difference << 1 | nextBit();
        if (size && !(difference >> (size - 1))) difference -= (1 << size) - 1;
        byte = accumulated = uint8_t(accumulated + difference);
    }
    return plain;
}

// 把照片改成另一个白平衡编号；borrowed 不为空时，Overcast 改用这个条目的校准数据。
void setQuattroWhiteBalance(std::vector<uint8_t>& camf, uint32_t code, const char* borrowed) {
    bool found = false;
    for (size_t entry = 0; entry + 20 <= camf.size() && littleEndian(camf, entry);) {
        const std::string id(camf.begin() + entry, camf.begin() + entry + 4);
        const size_t value = entry + littleEndian(camf, entry + 16);
        const auto text = [&](size_t at) { return std::string(reinterpret_cast<const char*>(&camf.at(at))); };
        if (id == "CMbM" && text(entry + littleEndian(camf, entry + 12)) == "WhiteBalance") {
            camf.at(entry + littleEndian(camf, value + 8)) = uint8_t(code);
            found = true;
        } else if (id == "CMbP" && borrowed) {
            size_t overcast = 0, target = 0;
            for (uint32_t i = 0; i < littleEndian(camf, value); ++i) {
                const size_t pair = value + 8 + i * 8;
                const auto name = text(entry + littleEndian(camf, value + 4) + littleEndian(camf, pair));
                if (name == "Overcast") overcast = pair;
                if (name == borrowed) target = pair;
            }
            if (overcast && target) putWord(camf, overcast + 4, littleEndian(camf, target + 4));
        }
        entry += littleEndian(camf, entry + 8);
    }
    require(found, "Quattro fixture has a white balance code");
}

void quattroCodeVariants(const char* source) {
    std::ifstream input(std::filesystem::u8path(source), std::ios::binary);
    const std::vector<uint8_t> original((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (original.size() < 8 || littleEndian(original, 4) < 0x40000) return;
    const size_t directory = littleEndian(original, original.size() - 4);
    size_t slot = 0;
    for (uint32_t i = 0; i < littleEndian(original, directory + 8); ++i) {
        const size_t entry = directory + 12 + i * 12;
        if (std::memcmp(original.data() + entry + 8, "CAMF", 4) == 0) slot = entry;
    }
    require(slot != 0, "Quattro fixture has CAMF");
    const auto plain = decodeQuattroCamf(original, littleEndian(original, slot));

    TemporaryDirectory temp;
    auto variant = [&](uint32_t code, const char* borrowed) {
        auto camf = plain;
        setQuattroWhiteBalance(camf, code, borrowed);
        // 写回 Merrill 的加密格式（类型 2）：两种格式解码后走同一条路。
        std::vector<uint8_t> section(28);
        std::memcpy(section.data(), "SECc", 4);
        uint32_t key = 0x12345678;
        putWord(section, 4, 0x20000); putWord(section, 8, 2); putWord(section, 24, key);
        for (const auto byte : camf) {
            key = (key * 1597 + 51749) % 244944;
            const auto high = uint32_t(int64_t(key) * 301593171 >> 24);
            section.push_back(byte ^ uint8_t((((key << 8) - high) / 2 + high) >> 17));
        }
        std::vector<uint8_t> file(original.begin(), original.begin() + directory);
        file.resize((file.size() + 3) / 4 * 4);
        const auto camfOffset = file.size();
        file.insert(file.end(), section.begin(), section.end());
        file.resize((file.size() + 3) / 4 * 4);
        const auto newDirectory = file.size();
        file.insert(file.end(), original.begin() + directory, original.end());
        putWord(file, newDirectory + slot - directory, uint32_t(camfOffset));
        putWord(file, newDirectory + slot - directory + 4, uint32_t(section.size()));
        putWord(file, file.size() - 4, uint32_t(newDirectory));
        const auto path = temp.path / ("code" + std::to_string(code) + (borrowed ? borrowed : "") + ".x3f");
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
        return path;
    };
    requireSamePhoto(variant(3, nullptr), variant(4, "Shade"), "Quattro code 3 renders with the Shade entries");
    requireSamePhoto(variant(6, nullptr), variant(4, "Fluorescent"), "Quattro code 6 renders with the Fluorescent entries");
    replacedWhiteBalanceNote(variant(11, nullptr), source, "\"ColorTemp\"");
    std::cout << "PASS Quattro white balance codes and replacement note\n";
}
}

int main(int argc, char** argv) {
    try {
        auto s = session();
        require(sony2fuji_session_set_x3f_mode(nullptr, SONY2FUJI_X3F_NORMAL) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "null setter rejected");
        require(sony2fuji_session_set_x3f_mode(s.get(), static_cast<sony2fuji_x3f_mode>(99)) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                "unknown mode rejected");
        formatIdentity();
        familyDispatchCapabilities();
        librawLoadErrorDiagnostics();
        {
            TemporaryDirectory synthetic;
            const auto fovb = synthetic.path / "synthetic.X3F";
            std::ofstream out(fovb, std::ios::binary);
            out.write("FOVb\0\0\0\0", 8);
            out.close();
            errorSemantics(fovb.u8string().c_str());
        }
        if (sony2fuji_x3f_available()) {
            const auto fixture = std::filesystem::path(__FILE__).parent_path() / "fixtures" / "synthetic-merrill.x3f";
            merrillHeaderVariants(fixture.u8string().c_str());
        }
        if (argc == 1) {
            std::cout << "PASS X3F mode validation; real RAW coverage requires explicit fixture arguments\n";
            return 0;
        }
        require(sony2fuji_x3f_available() == 1, "normal decoder included");
        std::vector<sony2fuji_x3f_mode> defaults;
        defaults.reserve(static_cast<size_t>(argc - 1));
        for (int i = 1; i < argc; ++i) defaults.push_back(defaultMode(argv[i]));
        for (int i = 0; i < static_cast<int>(defaults.size()); ++i) {
            if (defaults[static_cast<size_t>(i)] == SONY2FUJI_X3F_NORMAL) {
                errorSemantics(argv[i + 1]);
                break;
            }
        }
        for (int i = 1; i < argc; ++i) {
            const auto legacy = render(s.get(), argv[i], SONY2FUJI_X3F_LEGACY);
            if (defaults[static_cast<size_t>(i - 1)] == SONY2FUJI_X3F_LEGACY) {
                std::cout << "PASS legacy-only X3F default " << argv[i] << " " << legacy.width << "x" << legacy.height << '\n';
                continue;
            }
            const auto normal = render(s.get(), argv[i], SONY2FUJI_X3F_NORMAL);
            const auto restored = render(s.get(), argv[i], SONY2FUJI_X3F_LEGACY);
            require(legacy.width == restored.width && legacy.height == restored.height && legacy.pixels == restored.pixels,
                    "legacy pixels survive a mode round trip");
            auto fresh = session();
            const auto repeat = render(fresh.get(), argv[i], SONY2FUJI_X3F_NORMAL);
            require(normal.width == repeat.width && normal.height == repeat.height && normal.pixels == repeat.pixels,
                    "normal cache matches a fresh session");
            require(normal.pixels != legacy.pixels, "normal mode changes actual decoded color");

            sony2fuji::RAWProcessor processor;
            require(processor.loadFile(argv[i]) == sony2fuji::ErrorCode::Success, "direct RAW load");
            sony2fuji::RAWProcessOptions options;
            options.x3fMode = sony2fuji::X3fMode::Normal;
            options.outputLinear = false;
            options.outputBitsPerSample = 8;
            sony2fuji::ImageData direct;
            require(processor.process(options, direct) == sony2fuji::ErrorCode::Success, "direct normal output");
            require(processor.isDisplayReferred(), "normal output declares display reference");
            require(direct.width == normal.width && direct.height == normal.height, "native crop and orientation agree");
            const auto channels = normal.pixels.size() / direct.pixels.size();
            int maximum = 0;
            for (size_t n = 0; n < direct.pixels.size(); ++n) {
                const auto& p = direct.pixels[n];
                const float values[] = {p.r, p.g, p.b};
                for (int c = 0; c < 3; ++c) maximum = std::max(maximum,
                    std::abs(int(std::lround(values[c] * 255)) - int(normal.pixels[n * channels + c])));
            }
            require(maximum <= 1, "shared workflow must not apply another neutral display curve");
            if (i == 1) {
                sony2fuji::RAWProcessor identified;
                require(identified.loadFile(argv[i], sony2fuji::X3fMode::Normal) == sony2fuji::ErrorCode::Success,
                        "normal X3F identification without duplicate unpack");
                sony2fuji::ImageData identifiedNormal, identifiedLegacy, referenceLegacy;
                require(identified.process(options, identifiedNormal) == sony2fuji::ErrorCode::Success,
                        "metadata-only normal process");
                auto equal = [](const auto& a, const auto& b) {
                    return a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size() &&
                        std::equal(a.pixels.begin(), a.pixels.end(), b.pixels.begin(), [](const auto& x, const auto& y) {
                            return x.r == y.r && x.g == y.g && x.b == y.b;
                        });
                };
                require(equal(direct, identifiedNormal), "metadata-only normal pixels remain exact");
                options.x3fMode = sony2fuji::X3fMode::Legacy;
                require(identified.process(options, identifiedLegacy) == sony2fuji::ErrorCode::Success &&
                        processor.process(options, referenceLegacy) == sony2fuji::ErrorCode::Success,
                        "legacy mode lazily unpacks the identified source");
                require(equal(identifiedLegacy, referenceLegacy), "lazy legacy pixels remain exact");
                std::cout << "PASS metadata-only X3F load and lazy legacy round trip\n";
            }
            const auto brighter = render(fresh.get(), argv[i], SONY2FUJI_X3F_NORMAL, 1);
            require(brighter.pixels != normal.pixels, "relative exposure participates in normal workflow");
            std::cout << "PASS native X3F workflow " << argv[i] << " " << normal.width << "x" << normal.height
                      << " display rounding max=" << maximum << '\n';
        }
        for (int i = 1; i < argc; ++i) {
            if (defaults[static_cast<size_t>(i - 1)] != SONY2FUJI_X3F_NORMAL) continue;
            merrillHeaderVariants(argv[i]);
            quattroCodeVariants(argv[i]);
            replacedSource(argv[i]);
            cancellation(argv[i]);
        }
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << '\n'; return 1; }
}
