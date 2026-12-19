// 发布门禁：逐个打开 tests/fixtures/raw-gate-samples.json 里的罕见格式与超大 RAW，
// 走与客户端相同的 C API 会话渲染预览并原尺寸导出 JPEG。样片不入库；未提供样片目录时跳过（77），
// 提供了目录却缺样片、大小或 SHA-256 不符时判失败，不静默跳过。
#include "base/sha256.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "stb_image.h"

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct GateFailure : std::runtime_error {
    std::string stage;
    GateFailure(std::string s, const std::string& message) : std::runtime_error(message), stage(std::move(s)) {}
};

const char* backendName(sony2fuji_render_backend backend) {
    switch (backend) {
    case SONY2FUJI_BACKEND_CPU: return "cpu";
    case SONY2FUJI_BACKEND_METAL: return "metal";
    case SONY2FUJI_BACKEND_GLES: return "gles";
    case SONY2FUJI_BACKEND_D3D11: return "d3d11";
    }
    return "unknown";
}

sony2fuji_gpu_mode gpuMode() {
    const char* value = std::getenv("RAWLAB_RAW_GATE_GPU");
    const std::string mode = value && *value ? value : "auto";
    if (mode == "auto") return SONY2FUJI_GPU_AUTO;
    if (mode == "force") return SONY2FUJI_GPU_FORCE;
    if (mode == "off") return SONY2FUJI_GPU_OFF;
    throw GateFailure("setup", "RAWLAB_RAW_GATE_GPU must be auto, force or off");
}

long long millisecondsSince(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

struct Session {
    sony2fuji_session* value = nullptr;
    explicit Session(sony2fuji_gpu_mode mode) {
        if (sony2fuji_session_create(&value) != SONY2FUJI_STATUS_OK) throw GateFailure("setup", "create session");
        sony2fuji_gpu_config config{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(config), mode};
        if (sony2fuji_session_set_gpu_config(value, &config) != SONY2FUJI_STATUS_OK ||
            sony2fuji_session_set_processing_version(value, SONY2FUJI_PROCESSING_FRONTEND_V4) != SONY2FUJI_STATUS_OK)
            throw GateFailure("setup", "configure session");
    }
    ~Session() { sony2fuji_session_destroy(value); }
    void process(const char* stage, const sony2fuji_request& request, sony2fuji_buffer* buffer) {
        const auto status = sony2fuji_process(value, &request, buffer);
        if (status == SONY2FUJI_STATUS_OK) return;
        std::ostringstream message;
        message << "status=" << status << " (" << sony2fuji_status_message(status) << ") gpu_error='"
                << sony2fuji_session_get_gpu_error(value) << "' unsupported_reason="
                << sony2fuji_session_get_unsupported_reason(value);
        throw GateFailure(stage, message.str());
    }
    std::string backend() const {
        std::ostringstream text;
        text << backendName(sony2fuji_session_get_last_backend(value));
        if (const auto reason = sony2fuji_session_get_gpu_fallback_reason(value)) text << "(fallback=" << reason << ')';
        return text.str();
    }
};

struct RemoveOnExit {
    fs::path path;
    ~RemoveOnExit() {
        std::error_code ignored;
        if (!path.empty()) fs::remove(path, ignored);
    }
};

// 抽样检查画面不是常数（全黑、全白或未写入）。
int sampledRange(const unsigned char* pixels, size_t pixelCount, int channels) {
    int lo = 255, hi = 0;
    const size_t step = std::max<size_t>(1, pixelCount / 65536);
    for (size_t i = 0; i < pixelCount; i += step)
        for (int c = 0; c < 3; ++c) {
            lo = std::min<int>(lo, pixels[i * channels + c]);
            hi = std::max<int>(hi, pixels[i * channels + c]);
        }
    return hi - lo;
}

sony2fuji_request baseRequest(const std::string& path) {
    sony2fuji_request request{};
    request.version = SONY2FUJI_REQUEST_VERSION; request.struct_size = sizeof(request);
    request.input_type = SONY2FUJI_INPUT_RAW; request.input_path = path.c_str();
    request.wb_mode = SONY2FUJI_WB_CAMERA; request.temperature = 6500;
    request.brightness = request.contrast = request.saturation = 1;
    request.size_mode = SONY2FUJI_SIZE_NATIVE;
    return request;
}

// 结果攒成一行最后输出：核心库会往 stdout 打印保存提示，逐段输出会把门禁行拆开。
void runSample(const nlohmann::json& sample, const fs::path& raw, sony2fuji_gpu_mode mode, std::ostringstream& line) {
    line << "RAW_GATE id=" << sample["id"] << " camera=\"" << sample["camera"].get<std::string>() << "\"";
    if (fs::file_size(raw) != sample["bytes"].get<uintmax_t>()) throw GateFailure("sample", "size differs from manifest");
    if (sony2fuji::hash::sha256File(raw.u8string()) != sample["sha256"].get<std::string>())
        throw GateFailure("sample", "SHA-256 differs from manifest");
    const auto rawPath = raw.u8string();
    Session session(mode);

    auto request = baseRequest(rawPath);
    request.intent = SONY2FUJI_INTENT_PREVIEW; request.preview_long_edge = 1280;
    request.output_target = SONY2FUJI_TARGET_BUFFER; request.output_format = SONY2FUJI_OUTPUT_RGBA8;
    sony2fuji_buffer preview{};
    auto started = Clock::now();
    session.process("preview", request, &preview);
    const auto previewMs = millisecondsSince(started);
    std::unique_ptr<sony2fuji_buffer, void (*)(sony2fuji_buffer*)> previewOwner(&preview, sony2fuji_release_buffer);
    const auto previewBackend = session.backend();
    if (std::max(preview.width, preview.height) != 1280)
        throw GateFailure("preview", "long edge " + std::to_string(std::max(preview.width, preview.height)) + " != 1280");
    if (sampledRange(static_cast<const unsigned char*>(preview.data), size_t(preview.width) * preview.height, 4) < 16)
        throw GateFailure("preview", "preview is flat");
    line << " preview=" << preview.width << 'x' << preview.height << " preview_backend=" << previewBackend
              << " preview_ms=" << previewMs;

    const char* keepDirectory = std::getenv("RAWLAB_RAW_GATE_OUTPUT");
    const fs::path outputDir = keepDirectory ? fs::u8path(keepDirectory) : fs::temp_directory_path();
    const auto output = outputDir / ("raw-gate-" + sample["id"].dump() + ".jpg");
    const auto outputPath = output.u8string();
    fs::remove(output);
    // 导出失败或后续核对抛出时也要删掉临时 JPEG（超大样片单张可达数十 MB）；指定了输出目录则保留供排查。
    const RemoveOnExit cleanup{keepDirectory ? fs::path() : output};
    request = baseRequest(rawPath);
    request.intent = SONY2FUJI_INTENT_FINAL;
    request.output_target = SONY2FUJI_TARGET_FILE; request.output_format = SONY2FUJI_OUTPUT_JPEG;
    request.output_path = outputPath.c_str(); request.jpeg_quality = 90;
    started = Clock::now();
    session.process("export", request, nullptr);
    const auto exportMs = millisecondsSince(started);
    const auto exportBackend = session.backend();
    int width = 0, height = 0, channels = 0;
    std::unique_ptr<unsigned char, void (*)(void*)> pixels(
        stbi_load(outputPath.c_str(), &width, &height, &channels, 3), stbi_image_free);
    if (!pixels) throw GateFailure("export", "JPEG does not decode");
    // 原尺寸导出须与预览同宽高比，且像素数接近 raw.pixls.us 登记的百万像素（防止误走半尺寸解码）。
    const double aspect = double(width) / height, previewAspect = double(preview.width) / preview.height;
    const double megapixels = double(width) * height / 1e6;
    const double ratio = megapixels / sample["megapixels"].get<double>();
    line << " export=" << width << 'x' << height << " export_mp=" << std::round(megapixels * 10) / 10
              << " mp_ratio=" << std::round(ratio * 100) / 100 << " export_backend=" << exportBackend
              << " export_ms=" << exportMs;
    if (std::abs(aspect / previewAspect - 1) > 0.01) throw GateFailure("export", "aspect differs from preview");
    if (ratio < 0.8) throw GateFailure("export", "export is not full size");
    if (sampledRange(pixels.get(), size_t(width) * height, 3) < 16) throw GateFailure("export", "export is flat");
    line << " result=PASS";
}
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: raw_gate_tests <raw-gate-samples.json> <sample-directory> <file>\n";
        return 2;
    }
    try {
        std::ifstream manifestFile(fs::u8path(argv[1]));
        const auto manifest = nlohmann::json::parse(manifestFile);
        const auto& samples = manifest.at("samples");
        const auto sample = std::find_if(samples.begin(), samples.end(),
            [&](const nlohmann::json& entry) { return entry.at("file") == argv[3]; });
        if (sample == samples.end()) throw GateFailure("setup", std::string("not in manifest: ") + argv[3]);
        const char* envDirectory = std::getenv("RAWLAB_TEST_RAW_GATE_DIRECTORY");
        const std::string directory = *argv[2] ? argv[2] : envDirectory ? envDirectory : "";
        if (directory.empty()) {
            std::cout << "SKIP raw_gate: supply SONY2FUJI_TEST_RAW_GATE_DIRECTORY or RAWLAB_TEST_RAW_GATE_DIRECTORY\n";
            return 77;
        }
        const auto raw = fs::u8path(directory) / fs::u8path(argv[3]);
        if (!fs::is_regular_file(raw)) {
            std::cout << "RAW_GATE id=" << (*sample)["id"] << " result=FAIL stage=sample reason=\"missing " << raw.u8string() << "\"\n";
            return 1;
        }
        std::ostringstream line;
        try {
            runSample(*sample, raw, gpuMode(), line);
        } catch (const GateFailure& failure) {
            std::cout << line.str() << " result=FAIL stage=" << failure.stage << " reason=\"" << failure.what() << "\"\n";
            return 1;
        } catch (const std::exception& error) {
            std::cout << line.str() << " result=FAIL stage=unexpected reason=\"" << error.what() << "\"\n";
            return 1;
        }
        std::cout << line.str() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL raw_gate: " << error.what() << '\n';
        return 1;
    }
}
