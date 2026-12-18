// 超过旧 128 MP 上限的整幅照片门禁（#933）：用真实大图走一遍客户端会调用的 C ABI 流程。
// 用法：large_photo_gate_tests hdr <大图> <通用 RAW>          HDR 解码、编辑、内存内 Ultra HDR JPEG 导出、SDR 原尺寸导出
//       large_photo_gate_tests ai <大图> <通用 RAW> <模型包>   SDR AI 与 HDR AI（需要 Core ML 或 DirectML 硬件）
// 优先用显式给出的大图（SONY2FUJI_TEST_LARGE_RAW），它不超过 128 MP 时直接失败；没有大图时，
// 通用 RAW（SONY2FUJI_TEST_RAW）超过 128 MP 才使用，否则以 77 跳过。Windows 远程验证只能上传
// 通用 RAW，所以靠这条退路运行。
#include "sony2fuji/pixel_limits.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#else
#include <sys/resource.h>
#endif

namespace {
constexpr uint64_t kFormerCap = 128'000'000;

template<class T> T init() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(T);
    return value;
}
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
using Clock = std::chrono::steady_clock;
long long elapsedMs(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
// 进程峰值内存（MiB）。各阶段依次运行，所以只能说明"到这一步为止的最高值"。
double peakMiB() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return -1;
    return double(counters.PeakWorkingSetSize) / (1024.0 * 1024.0);
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    return double(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return double(usage.ru_maxrss) / 1024.0;
#endif
#endif
}
void report(const char* step, Clock::time_point start, const std::string& detail = {}) {
    std::cout << "PASS " << step << ": " << elapsedMs(start) << " ms, peak " << int(peakMiB()) << " MiB"
              << (detail.empty() ? "" : ", ") << detail << std::endl;
}
struct Session {
    sony2fuji_session* value = nullptr;
    Session() { require(sony2fuji_session_create(&value) == SONY2FUJI_STATUS_OK, "session creation failed"); }
    ~Session() { sony2fuji_session_destroy(value); }
};
struct Pair {
    sony2fuji_hdr_image_pair_v1 value = init<sony2fuji_hdr_image_pair_v1>();
    ~Pair() { sony2fuji_hdr_release_pair(&value); }
};
struct TemporaryDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("rawlab-large-photo-" + std::to_string(Clock::now().time_since_epoch().count()));
    TemporaryDirectory() { std::filesystem::create_directories(path); }
    ~TemporaryDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
};

// 只读 JPEG 帧头里的尺寸，不解码像素。
std::pair<uint32_t, uint32_t> jpegSize(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> head(1 << 20);
    file.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
    head.resize(size_t(file.gcount()));
    for (size_t i = 2; i + 9 < head.size();) {
        if (head[i] != 0xff) { ++i; continue; }
        const uint8_t marker = head[i + 1];
        const size_t length = size_t(head[i + 2]) << 8 | head[i + 3];
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
            return {uint32_t(head[i + 7]) << 8 | head[i + 8], uint32_t(head[i + 5]) << 8 | head[i + 6]};
        i += 2 + length;
    }
    throw std::runtime_error("JPEG frame header not found");
}

sony2fuji_request nativeJpegRequest(const std::string& raw, const std::string& output) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION;
    request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW;
    request.input_path = raw.c_str();
    request.wb_mode = SONY2FUJI_WB_CAMERA;
    request.temperature = 6500;
    request.brightness = 1;
    request.saturation = 1;
    request.wb_mul[0] = request.wb_mul[1] = request.wb_mul[2] = request.wb_mul[3] = 1;
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    request.output_target = SONY2FUJI_TARGET_FILE;
    request.output_format = SONY2FUJI_OUTPUT_JPEG;
    request.output_path = output.c_str();
    request.jpeg_quality = 90;
    return request;
}

sony2fuji_hdr_source_info_v1 probeLarge(const std::string& raw) {
    auto info = init<sony2fuji_hdr_source_info_v1>();
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    const auto status = sony2fuji_hdr_probe_camera_raw(raw.c_str(), &info, &diagnostic);
    require(status == SONY2FUJI_STATUS_OK, "camera RAW HDR probe failed: status " + std::to_string(status) +
            ", reason " + std::to_string(diagnostic.reason));
    const uint64_t pixels = uint64_t(info.width) * info.height;
    require(pixels > kFormerCap, "gate photo must exceed the former 128 MP cap, got " + std::to_string(pixels));
    require(pixels <= sony2fuji::kMaxSourcePixels, "gate photo exceeds the current pixel cap");
    std::cout << "photo " << info.width << 'x' << info.height << " (" << pixels / 100000 / 10.0 << " MP)" << std::endl;
    return info;
}

void sdrNativeExport(const std::string& raw, const std::filesystem::path& directory, const char* step,
                     sony2fuji_session* session) {
    const auto output = (directory / (std::string(step) + ".jpg")).u8string();
    const auto request = nativeJpegRequest(raw, output);
    sony2fuji_buffer unused{};
    const auto start = Clock::now();
    const auto status = sony2fuji_process(session, &request, &unused);
    sony2fuji_release_buffer(&unused);
    require(status == SONY2FUJI_STATUS_OK, std::string(step) + " failed: status " + std::to_string(status) +
            (sony2fuji_session_get_ai_error(session)[0] ? std::string(", ") + sony2fuji_session_get_ai_error(session) : ""));
    const auto size = jpegSize(std::filesystem::u8path(output));
    // SDR 与 HDR 的默认裁切可能差几行，这里只确认输出仍是超过旧上限的原尺寸。
    require(uint64_t(size.first) * size.second > kFormerCap &&
            uint64_t(size.first) * size.second <= sony2fuji::kMaxSourcePixels,
            std::string(step) + " wrote " + std::to_string(size.first) + "x" + std::to_string(size.second));
    report(step, start, std::to_string(size.first) + "x" + std::to_string(size.second));
    std::filesystem::remove(std::filesystem::u8path(output));
}

int hdrGate(const std::string& raw) {
    const auto info = probeLarge(raw);
    TemporaryDirectory directory;
    Session session;
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    auto options = init<sony2fuji_hdr_decode_options_v1>();
    options.intent = SONY2FUJI_INTENT_FINAL;
    options.long_edge = 0;
    Pair source;
    auto start = Clock::now();
    auto status = sony2fuji_hdr_decode_camera_raw(session.value, raw.c_str(), &options, &source.value, &diagnostic);
    require(status == SONY2FUJI_STATUS_OK, "HDR decode failed: status " + std::to_string(status) +
            ", reason " + std::to_string(diagnostic.reason));
    require(source.value.hdr.width == info.width && source.value.hdr.height == info.height, "HDR decode changed the canvas");
    report("HDR decode", start, std::to_string(info.width) + "x" + std::to_string(info.height));

    auto request = init<sony2fuji_hdr_request_v1>();
    request.hdr_processing_version = 1;
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.temperature = 6500;
    request.exposure_ev = 0.3f;
    request.crop_width = request.crop_height = 1;
    Pair edited;
    start = Clock::now();
    status = sony2fuji_hdr_render(session.value, &source.value, &request, &edited.value, &diagnostic);
    require(status == SONY2FUJI_STATUS_OK, "HDR edit failed: status " + std::to_string(status) +
            ", reason " + std::to_string(diagnostic.reason));
    require(edited.value.hdr.width == info.width && edited.value.hdr.height == info.height, "HDR edit changed the canvas");
    report("HDR edit", start);
    sony2fuji_hdr_release_pair(&source.value);

    // 内存内 Ultra HDR JPEG 导出要过动态准入；内存不够的机器必须干净地报告内存不足（#933 H3 再接流式兜底）。
    const auto output = (directory.path / "large.jpg").u8string();
    auto exportConfig = init<sony2fuji_hdr_export_config_v1>();
    exportConfig.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    exportConfig.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    exportConfig.jpeg_quality = 90;
    start = Clock::now();
    status = sony2fuji_hdr_export_jpeg_with_session(session.value, &edited.value, &exportConfig, output.c_str(), &diagnostic);
    if (status == SONY2FUJI_STATUS_OK) {
        const auto size = jpegSize(std::filesystem::u8path(output));
        require(size.first == info.width && size.second == info.height, "Ultra HDR JPEG changed the canvas");
        report("HDR Ultra HDR JPEG export", start);
    } else {
        require(status == SONY2FUJI_STATUS_OUT_OF_MEMORY && diagnostic.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
                !std::filesystem::exists(std::filesystem::u8path(output)),
                "Ultra HDR JPEG export failed without a clean out-of-memory report: status " + std::to_string(status) +
                ", reason " + std::to_string(diagnostic.reason));
        std::cout << "REJECTED HDR Ultra HDR JPEG export: status " << status << " (OUT_OF_MEMORY), reason "
                  << diagnostic.reason << " (OUT_OF_MEMORY), no file written, " << elapsedMs(start) << " ms" << std::endl;
    }
    sony2fuji_hdr_release_pair(&edited.value);

    Session sdr;
    sdrNativeExport(raw, directory.path, "SDR native JPEG export", sdr.value);
    return 0;
}

int aiGate(const std::string& raw, const std::string& package) {
    require(sony2fuji_ai_available() != 0, "this build has no AI denoise runtime");
    require(sony2fuji_hdr_camera_ai_available() == 1, "AI hardware (Core ML or DirectML) is unavailable");
    const auto info = probeLarge(raw);
    TemporaryDirectory directory;
    const auto cache = (directory.path / "cache").u8string();
    std::filesystem::create_directories(std::filesystem::u8path(cache));
    auto config = init<sony2fuji_ai_denoise_config>();
    config.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    config.enabled = 1;
#if defined(_WIN32)
    config.backend = SONY2FUJI_AI_DIRECTML;
#else
    config.backend = SONY2FUJI_AI_COREML;
#endif
    config.model_directory = package.c_str();
    config.cache_directory = cache.c_str();

    {
        Session session;
        require(sony2fuji_session_set_ai_denoise(session.value, &config) == SONY2FUJI_STATUS_OK, "SDR AI configuration failed");
        const auto output = (directory.path / "sdr-ai.jpg").u8string();
        const auto request = nativeJpegRequest(raw, output);
        const auto start = Clock::now();
        const auto status = sony2fuji_session_prepare_ai(session.value, &request, nullptr, nullptr);
        require(status == SONY2FUJI_STATUS_OK, "SDR AI preparation failed: status " + std::to_string(status) + ", " +
                sony2fuji_session_get_ai_error(session.value));
        report("SDR AI preparation", start, std::string("backend ") + sony2fuji_session_get_ai_backend(session.value));
        sdrNativeExport(raw, directory.path, "SDR AI native JPEG export", session.value);
    }
    {
        Session preparation, renderer;
        for (auto* session : {preparation.value, renderer.value})
            require(sony2fuji_session_set_ai_denoise(session, &config) == SONY2FUJI_STATUS_OK, "HDR AI configuration failed");
        auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
        auto start = Clock::now();
        auto status = sony2fuji_hdr_prepare_camera_raw_ai(preparation.value, raw.c_str(), nullptr, nullptr, &diagnostic);
        require(status == SONY2FUJI_STATUS_OK, "HDR AI preparation failed: status " + std::to_string(status) +
                ", reason " + std::to_string(diagnostic.reason) + ", " + sony2fuji_session_get_ai_error(preparation.value));
        report("HDR AI preparation", start, std::string("backend ") + sony2fuji_session_get_ai_backend(preparation.value));
        auto options = init<sony2fuji_hdr_decode_options_v1>();
        options.intent = SONY2FUJI_INTENT_FINAL;
        options.long_edge = 0;
        Pair denoised;
        start = Clock::now();
        status = sony2fuji_hdr_decode_camera_raw_with_ai(renderer.value, raw.c_str(), &options, nullptr, &denoised.value, &diagnostic);
        require(status == SONY2FUJI_STATUS_OK, "HDR AI decode failed: status " + std::to_string(status) +
                ", reason " + std::to_string(diagnostic.reason));
        require(denoised.value.hdr.width == info.width && denoised.value.hdr.height == info.height,
                "HDR AI decode changed the canvas");
        report("HDR AI decode", start);
    }
    return 0;
}

// 通用 RAW 只有在相机 RAW HDR 能识别且超过旧上限时才拿来当门禁照片。
bool aboveFormerCap(const std::string& raw) {
    auto info = init<sony2fuji_hdr_source_info_v1>();
    auto diagnostic = init<sony2fuji_hdr_diagnostic_v1>();
    return !raw.empty() && sony2fuji_hdr_probe_camera_raw(raw.c_str(), &info, &diagnostic) == SONY2FUJI_STATUS_OK &&
           uint64_t(info.width) * info.height > kFormerCap;
}
}

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        const std::string large = argc > 2 ? argv[2] : "";
        const std::string fallback = argc > 3 ? argv[3] : "";
        const std::string package = argc > 4 ? argv[4] : "";
        if (mode != "hdr" && mode != "ai")
            throw std::invalid_argument("usage: large_photo_gate_tests hdr|ai <large RAW> <test RAW> [model package]");
        const std::string raw = !large.empty() ? large : (aboveFormerCap(fallback) ? fallback : "");
        if (raw.empty() || (mode == "ai" && package.empty())) {
            std::cout << "SKIP large photo " << mode << " gate: supply a RAW above 128 MP as SONY2FUJI_TEST_LARGE_RAW"
                      << " or SONY2FUJI_TEST_RAW" << (mode == "ai" ? ", and RAWLAB_DUALDN_TEST_PACKAGE" : "") << std::endl;
            return 77;
        }
        return mode == "hdr" ? hdrGate(raw) : aiGate(raw, package);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
