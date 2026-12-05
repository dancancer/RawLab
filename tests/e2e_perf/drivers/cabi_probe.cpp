#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "sony2fuji/gui_store.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

namespace {

double elapsedMs(Clock::time_point start, Clock::time_point end) {
    return std::chrono::duration<double, std::milli>(end - start).count();
}

double getMaxRssMiB() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
#elif defined(__APPLE__)
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        return static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0);
    }
    return 0.0;
#else
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        return static_cast<double>(ru.ru_maxrss) / 1024.0;
    }
    return 0.0;
#endif
}

double getCurrentFootprintMiB() {
#ifdef __APPLE__
    task_vm_info_data_t vm{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &count) == KERN_SUCCESS) {
        return static_cast<double>(vm.phys_footprint) / (1024.0 * 1024.0);
    }
#endif
    return getMaxRssMiB();
}

uint32_t getLiveThreadCount() {
#ifdef __APPLE__
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) == KERN_SUCCESS) {
        for (mach_msg_type_number_t i = 0; i < count; ++i) {
            mach_port_deallocate(mach_task_self(), list[i]);
        }
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), count * sizeof(thread_t));
        return static_cast<uint32_t>(count);
    }
#endif
    return 0;
}

uint64_t fnv1a64(const void* data, size_t sizeBytes) {
    if (!data || sizeBytes == 0) return 0;
    const auto* ptr = static_cast<const uint8_t*>(data);
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < sizeBytes; ++i) {
        h = (h ^ ptr[i]) * 1099511628211ULL;
    }
    return h;
}

const char* backendName(sony2fuji_render_backend b) {
    switch (b) {
        case SONY2FUJI_BACKEND_CPU: return "cpu";
        case SONY2FUJI_BACKEND_METAL: return "metal";
        case SONY2FUJI_BACKEND_GLES: return "gles";
        case SONY2FUJI_BACKEND_D3D11: return "d3d11";
        default: return "unknown";
    }
}

sony2fuji_gpu_mode parseGpuMode(const std::string& s) {
    if (s == "off") return SONY2FUJI_GPU_OFF;
    if (s == "auto") return SONY2FUJI_GPU_AUTO;
    if (s == "force") return SONY2FUJI_GPU_FORCE;
    throw std::invalid_argument("Invalid gpu mode: " + s);
}

struct SessionGuard {
    sony2fuji_session* s = nullptr;
    SessionGuard() {
        if (sony2fuji_session_create(&s) != SONY2FUJI_STATUS_OK || !s) {
            throw std::runtime_error("sony2fuji_session_create failed");
        }
    }
    ~SessionGuard() {
        if (s) sony2fuji_session_destroy(s);
    }
    SessionGuard(const SessionGuard&) = delete;
    SessionGuard& operator=(const SessionGuard&) = delete;
};

struct BufferGuard {
    sony2fuji_buffer buf{};
    ~BufferGuard() { sony2fuji_release_buffer(&buf); }
};

struct HdrPairGuard {
    sony2fuji_hdr_image_pair_v1 pair{};
    HdrPairGuard() {
        pair.version = SONY2FUJI_HDR_VERSION;
        pair.struct_size = sizeof(pair);
    }
    ~HdrPairGuard() { sony2fuji_hdr_release_pair(&pair); }
};

template <typename T>
T initHdrStruct() {
    T v{};
    v.version = SONY2FUJI_HDR_VERSION;
    v.struct_size = sizeof(T);
    return v;
}

void setGpu(sony2fuji_session* s, sony2fuji_gpu_mode mode) {
    sony2fuji_gpu_config cfg{};
    cfg.version = SONY2FUJI_GPU_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.mode = mode;
    if (sony2fuji_session_set_gpu_config(s, &cfg) != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error("sony2fuji_session_set_gpu_config failed");
    }
}

std::string readTextFile(const std::string& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) throw std::runtime_error("Cannot open file: " + p);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

void writeBinaryFile(const std::string& p, const void* data, size_t n) {
    fs::path outPath(p);
    if (outPath.has_parent_path()) {
        fs::create_directories(outPath.parent_path());
    }
    std::ofstream ofs(p, std::ios::binary);
    if (!ofs) throw std::runtime_error("Cannot open output file: " + p);
    if (data && n > 0) {
        ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(n));
    }
    if (!ofs) throw std::runtime_error("Failed writing output file: " + p);
}

Json statsFromSamples(const std::vector<double>& samples) {
    if (samples.empty()) {
        return Json{{"n", 0}, {"min_ms", 0.0}, {"median_ms", 0.0}, {"p95_ms", 0.0}, {"max_ms", 0.0}, {"samples_ms", Json::array()}};
    }
    std::vector<double> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    size_t n = sorted.size();
    double med = (n % 2 == 1) ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]);
    size_t p95Idx = std::min(n - 1, static_cast<size_t>(std::ceil(0.95 * static_cast<double>(n))) - 1);
    return Json{
        {"n", n},
        {"min_ms", sorted.front()},
        {"median_ms", med},
        {"p95_ms", sorted[p95Idx]},
        {"max_ms", sorted.back()},
        {"samples_ms", samples},
    };
}

struct CliArgs {
    std::string cmd;
    std::string input;
    std::string inputJson;
    std::string editJson;
    std::string editJsonFile;
    std::string output;
    std::string dumpRaw;
    std::string gpu = "auto";
    std::string intent = "preview";
    std::string inputType = "raw";
    std::string pixelFormat = "rgba8";
    std::string outputFormat = "rgba8";
    std::string lensDb;
    std::string modelDir;
    std::string cacheDir;
    std::string op;
    std::string mode;
    std::string kind = "auto";
    std::string switchGpu;
    std::vector<std::string> paths;
    uint32_t longEdge = 0;
    uint32_t previewEdge = 1280;
    uint32_t width = 64;
    uint32_t height = 64;
    uint32_t stridePad = 0;
    uint32_t repeats = 1;
    uint32_t threads = 4;
    uint32_t cycles = 10;
    uint32_t tileSize = 512;
    int version = 2;
    int fbdd = 0;
    int chromaMode = 0;
    float luma = 35.0f;
    float chroma = 46.0f;
    float coarse = 50.0f;
    double zoom = 1.0;
    double baseScale = 0.25;
    bool nullMask = false;
    bool useLegacyProcess = false;
    bool rgba16 = false;
    bool interactivePreview = false;
    bool viewportPreview = false;
    bool cancelImmediately = false;
    bool checkFastGpu = false;
    bool useAi = false;
    bool hasRoi = false;
    bool hasLongEdge = false;
    double roiX0 = 0.0, roiY0 = 0.0, roiX1 = 1.0, roiY1 = 1.0;
    uint32_t roiEdge = 1024;
    int fillR = 128, fillG = 128, fillB = 128;
};

CliArgs parseCliArgs(int argc, char** argv) {
    CliArgs a;
    if (argc < 2) {
        a.cmd = "--help";
        return a;
    }
    a.cmd = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string k = argv[i];
        auto needVal = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + k);
            return argv[++i];
        };
        if (k == "--input") a.input = needVal();
        else if (k == "--input-json") a.inputJson = needVal();
        else if (k == "--edit-json") a.editJson = needVal();
        else if (k == "--edit-json-file") a.editJsonFile = needVal();
        else if (k == "--output") a.output = needVal();
        else if (k == "--dump-raw") a.dumpRaw = needVal();
        else if (k == "--gpu") a.gpu = needVal();
        else if (k == "--intent") a.intent = needVal();
        else if (k == "--input-type") a.inputType = needVal();
        else if (k == "--pixel-format") a.pixelFormat = needVal();
        else if (k == "--output-format") a.outputFormat = needVal();
        else if (k == "--lens-db") a.lensDb = needVal();
        else if (k == "--model-dir") a.modelDir = needVal();
        else if (k == "--cache-dir") a.cacheDir = needVal();
        else if (k == "--op") a.op = needVal();
        else if (k == "--mode") a.mode = needVal();
        else if (k == "--kind") a.kind = needVal();
        else if (k == "--switch-gpu") a.switchGpu = needVal();
        else if (k == "--path") a.paths.push_back(needVal());
        else if (k == "--long-edge") { a.longEdge = static_cast<uint32_t>(std::stoul(needVal())); a.hasLongEdge = true; }
        else if (k == "--preview-edge") a.previewEdge = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--width") a.width = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--height") a.height = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--stride-pad") a.stridePad = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--repeats") a.repeats = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--threads") a.threads = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--cycles") a.cycles = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--tile-size") a.tileSize = static_cast<uint32_t>(std::stoul(needVal()));
        else if (k == "--version") a.version = std::stoi(needVal());
        else if (k == "--fbdd") a.fbdd = std::stoi(needVal());
        else if (k == "--chroma-mode") a.chromaMode = std::stoi(needVal());
        else if (k == "--luma") a.luma = std::stof(needVal());
        else if (k == "--chroma") a.chroma = std::stof(needVal());
        else if (k == "--coarse") a.coarse = std::stof(needVal());
        else if (k == "--zoom") a.zoom = std::stod(needVal());
        else if (k == "--base-scale") a.baseScale = std::stod(needVal());
        else if (k == "--null-mask") a.nullMask = true;
        else if (k == "--use-legacy-process") a.useLegacyProcess = true;
        else if (k == "--rgba16") a.rgba16 = true;
        else if (k == "--interactive-preview") a.interactivePreview = true;
        else if (k == "--viewport-preview") a.viewportPreview = true;
        else if (k == "--cancel-immediately") a.cancelImmediately = true;
        else if (k == "--check-fast-gpu") a.checkFastGpu = true;
        else if (k == "--use-ai") a.useAi = true;
        else if (k == "--roi") {
            std::string r = needVal();
            if (std::sscanf(r.c_str(), "%lf,%lf,%lf,%lf,%u", &a.roiX0, &a.roiY0, &a.roiX1, &a.roiY1, &a.roiEdge) < 4) {
                throw std::invalid_argument("Invalid --roi format");
            }
            a.hasRoi = true;
        } else if (k == "--fill") {
            std::string f = needVal();
            if (std::sscanf(f.c_str(), "%d,%d,%d", &a.fillR, &a.fillG, &a.fillB) != 3) {
                throw std::invalid_argument("Invalid --fill format");
            }
        } else {
            throw std::invalid_argument("Unknown flag: " + k);
        }
    }
    return a;
}

Json cmdHelp() {
    return Json{
        {"ok", true},
        {"commands", {
            "capabilities", "gpu-default", "render-sdr", "drag-loop", "analyze-image",
            "diagnose-image", "tone-curve", "inspect-lut", "hdr-probe", "hdr-display",
            "hdr-render", "pyramid", "inspection", "ptpip", "gui-store", "ai-probe",
            "wavelet-c5", "concurrent-sessions", "session-cycles", "binary-params",
            "unified-session"
        }}
    };
}

Json cmdCapabilities() {
    const char* devPtr = sony2fuji_ai_get_devices();
    Json aiDevices = Json::array();
    if (devPtr && devPtr[0] != '\0') {
        try {
            aiDevices = Json::parse(devPtr);
        } catch (...) {
            aiDevices = std::string(devPtr);
        }
    }
    // M4 F17 binary-params (sony2fuji_apply_params_binary / sony2fuji_session_render_committed)
    // and unified SDR/HDR session (sony2fuji_hdr_render_committed) are unconditionally declared
    // in the public C ABI headers linked into cabi_probe.
    const bool binaryParamsCompiled = true;
    const bool unifiedSessionCompiled = true;
    return Json{
        {"ok", true},
        {"x3f_available", sony2fuji_x3f_available() != 0},
        {"ai_available", sony2fuji_ai_available() != 0},
        {"ai_hardware_available", sony2fuji_ai_hardware_available() != 0},
        {"hdr_camera_ai_available", sony2fuji_hdr_camera_ai_available() != 0},
        {"hdr_heif_export_available", sony2fuji_hdr_heif_export_available() != 0},
        {"ai_devices", aiDevices},
        {"binary_params_compiled", binaryParamsCompiled},
        {"unified_session_compiled", unifiedSessionCompiled},
    };
}

Json cmdGpuDefault(const CliArgs& args) {
    SessionGuard sg;
    // Intentionally DO NOT call sony2fuji_session_set_gpu_config: probe session default!
    std::vector<uint8_t> synth;
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
    opts.long_edge = 128;
    opts.preview_long_edge = 128;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    std::string jsonStr;
    if (!args.input.empty()) {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = args.input.c_str();
        jsonStr = Json{
            {"schema_version", 5},
            {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
            {"input", {{"path", args.input}, {"type", "raw"}}},
            {"edits", {{"exposure", {{"mode", "preview"}, {"ev", 0.0}}}}},
            {"output", {{"path", "out.png"}, {"format", "png"}}},
        }.dump();
    } else {
        synth.assign(64 * 64 * 4, 128);
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_path = "synth.png";
        opts.input_pixels = synth.data();
        opts.input_width = 64;
        opts.input_height = 64;
        opts.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        opts.input_color_space = SONY2FUJI_COLOR_SRGB;
        opts.input_is_linear = 0;
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
        jsonStr = Json{
            {"schema_version", 5},
            {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
            {"input", {{"path", "synth.png"}, {"type", "raster"}}},
            {"edits", {{"exposure", {{"mode", "sensor"}, {"ev", 0.0}}}}},
            {"output", {{"path", "out.png"}, {"format", "png"}}},
        }.dump();
    }

    BufferGuard outBuf;
    const sony2fuji_status st = sony2fuji_session_render(sg.s, &opts, jsonStr.c_str(), &outBuf.buf, nullptr);
    const auto backend = sony2fuji_session_get_last_backend(sg.s);
    const auto fallback = sony2fuji_session_get_gpu_fallback_reason(sg.s);
    const auto unsup = sony2fuji_session_get_unsupported_reason(sg.s);
    const char* err = sony2fuji_session_get_gpu_error(sg.s);
    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"backend", backendName(backend)},
        {"fallback_reason", static_cast<int>(fallback)},
        {"unsupported_reason", static_cast<int>(unsup)},
        {"gpu_error", err ? std::string(err) : ""},
        {"width", outBuf.buf.width},
        {"height", outBuf.buf.height},
    };
}

int32_t cancelAlwaysCallback(void*) { return 1; }

Json cmdRenderSdr(const CliArgs& args) {
    SessionGuard sg;
    if (args.gpu != "default") {
        setGpu(sg.s, parseGpuMode(args.gpu));
    }
    if (!args.lensDb.empty()) {
        sony2fuji_session_set_lens_database(sg.s, args.lensDb.c_str());
    }
    if (args.fbdd != 0) {
        sony2fuji_session_set_raw_noise_reduction(sg.s, args.fbdd);
    }
    if (args.chromaMode != 0) {
        sony2fuji_session_set_chroma_denoise(sg.s, args.chromaMode);
    }
    if (args.interactivePreview) {
        sony2fuji_session_set_interactive_preview(sg.s, 1);
    }
    if (args.viewportPreview) {
        sony2fuji_session_set_viewport_preview(sg.s, 1);
    }
    if (args.cancelImmediately) {
        sony2fuji_session_set_cancellation_callback(sg.s, cancelAlwaysCallback, nullptr);
    }

    std::string editJson = args.editJson;
    if (!args.editJsonFile.empty()) {
        editJson = readTextFile(args.editJsonFile);
    }

    if (!args.switchGpu.empty()) {
        std::stringstream ss(args.switchGpu);
        std::string item;
        std::vector<Json> steps;
        while (std::getline(ss, item, ',')) {
            setGpu(sg.s, parseGpuMode(item));
            sony2fuji_render_options_v1 opts{};
            opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            opts.struct_size = sizeof(opts);
            opts.input_type = SONY2FUJI_INPUT_RAW;
            opts.input_path = args.input.c_str();
            opts.intent = SONY2FUJI_INTENT_PREVIEW;
            opts.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
            opts.long_edge = 512;
            opts.preview_long_edge = 512;
            opts.output_target = SONY2FUJI_TARGET_BUFFER;
            opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
            BufferGuard bg;
            const auto st = sony2fuji_session_render(sg.s, &opts, editJson.empty() ? nullptr : editJson.c_str(), &bg.buf, nullptr);
            steps.push_back(Json{
                {"requested", item},
                {"status", static_cast<int>(st)},
                {"backend", backendName(sony2fuji_session_get_last_backend(sg.s))},
            });
        }
        return Json{
            {"ok", true},
            {"switch_steps", steps},
            {"max_rss_mib", getMaxRssMiB()},
        };
    }

    std::vector<uint8_t> synth;
    BufferGuard loadedInput;
    const void* inPixels = nullptr;
    uint32_t inWidth = args.width;
    uint32_t inHeight = args.height;
    sony2fuji_pixel_format inPixelFormat = SONY2FUJI_PIXEL_RGBA8;
    sony2fuji_input_type inType = SONY2FUJI_INPUT_RAW;
    if (args.inputType == "buffer") inType = SONY2FUJI_INPUT_BUFFER;
    else if (args.inputType == "display_buffer") inType = SONY2FUJI_INPUT_DISPLAY_BUFFER;

    if (inType != SONY2FUJI_INPUT_RAW) {
        if (!args.input.empty()) {
            const auto lst = sony2fuji_load_display_image(args.input.c_str(), &loadedInput.buf);
            if (lst != SONY2FUJI_STATUS_OK) {
                return Json{
                    {"ok", false},
                    {"status", static_cast<int>(lst)},
                    {"status_message", sony2fuji_status_message(lst)},
                    {"stage", "load_display_image"},
                };
            }
            inPixels = loadedInput.buf.data;
            inWidth = loadedInput.buf.width;
            inHeight = loadedInput.buf.height;
            inPixelFormat = loadedInput.buf.pixel_format;
        } else {
            synth.resize(static_cast<size_t>(args.width) * args.height * 4);
            for (size_t i = 0; i < synth.size(); i += 4) {
                synth[i] = static_cast<uint8_t>(args.fillR);
                synth[i + 1] = static_cast<uint8_t>(args.fillG);
                synth[i + 2] = static_cast<uint8_t>(args.fillB);
                synth[i + 3] = 255;
            }
            inPixels = synth.data();
        }
    }

    if (args.checkFastGpu) {
        sony2fuji_fast_gpu_query_v1 q{};
        q.version = SONY2FUJI_FAST_GPU_QUERY_V1_VERSION;
        q.struct_size = sizeof(q);
        q.input_type = inType;
        q.input_width = args.width;
        q.input_height = args.height;
        q.max_pixels = args.width * args.height;
        q.input_path = args.input.empty() ? nullptr : args.input.c_str();
        int32_t supported = 0;
        const auto st = sony2fuji_session_supports_fast_full_res_gpu(
            sg.s, &q, editJson.empty() ? nullptr : editJson.c_str(), &supported);
        return Json{
            {"ok", st == SONY2FUJI_STATUS_OK},
            {"status", static_cast<int>(st)},
            {"fast_full_res_gpu_supported", supported != 0},
        };
    }

    sony2fuji_viewport_roi roi{};
    if (args.hasRoi) {
        roi.struct_size = sizeof(roi);
        roi.enabled = 1;
        roi.norm_x0 = args.roiX0;
        roi.norm_y0 = args.roiY0;
        roi.norm_x1 = args.roiX1;
        roi.norm_y1 = args.roiY1;
        roi.max_output_long_edge = args.roiEdge;
    }

    const auto t0 = Clock::now();
    sony2fuji_status st = SONY2FUJI_STATUS_OK;
    BufferGuard outBuf;
    sony2fuji_viewport_roi_result roiOut{};
    roiOut.struct_size = sizeof(roiOut);

    if (args.useLegacyProcess) {
        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = inType;
        req.input_path = args.input.empty() ? nullptr : args.input.c_str();
        req.input_pixels = inPixels;
        req.input_width = inWidth;
        req.input_height = inHeight;
        req.input_pixel_format = inPixelFormat;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 0;
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.brightness = 1.0f;
        req.contrast = 1.0f;
        req.saturation = 1.0f;
        req.lut_strength = 1.0f;
        req.intent = (args.intent == "final") ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
        req.preview_long_edge = args.previewEdge;
        req.size_mode = args.longEdge > 0 ? SONY2FUJI_SIZE_FIT_LONG_EDGE : SONY2FUJI_SIZE_NATIVE;
        req.long_edge = args.longEdge;
        req.output_target = args.output.empty() ? SONY2FUJI_TARGET_BUFFER : SONY2FUJI_TARGET_FILE;
        req.output_path = args.output.empty() ? nullptr : args.output.c_str();
        req.output_format = SONY2FUJI_OUTPUT_RGBA8;
        if (args.outputFormat == "png") req.output_format = SONY2FUJI_OUTPUT_PNG;
        else if (args.outputFormat == "jpeg") req.output_format = SONY2FUJI_OUTPUT_JPEG;
        else if (args.outputFormat == "dng") req.output_format = SONY2FUJI_OUTPUT_DNG;
        req.jpeg_quality = 95;
        st = args.rgba16
            ? sony2fuji_session_render_rgba16(sg.s, &req, &outBuf.buf)
            : sony2fuji_process(sg.s, &req, &outBuf.buf);
    } else {
        sony2fuji_render_options_v1 opts{};
        opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        opts.struct_size = sizeof(opts);
        opts.input_type = inType;
        opts.input_path = args.input.empty() ? nullptr : args.input.c_str();
        opts.input_pixels = inPixels;
        opts.input_width = inWidth;
        opts.input_height = inHeight;
        opts.input_pixel_format = inPixelFormat;
        opts.input_color_space = SONY2FUJI_COLOR_SRGB;
        opts.input_is_linear = 0;
        opts.intent = (args.intent == "final") ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
        opts.preview_long_edge = args.previewEdge;
        opts.size_mode = args.longEdge > 0 ? SONY2FUJI_SIZE_FIT_LONG_EDGE : SONY2FUJI_SIZE_NATIVE;
        opts.long_edge = args.longEdge;
        opts.interactive_preview = args.interactivePreview ? 1 : 0;
        opts.viewport_preview = args.viewportPreview ? 1 : 0;
        opts.viewport_roi = args.hasRoi ? &roi : nullptr;
        opts.output_target = args.output.empty() ? SONY2FUJI_TARGET_BUFFER : SONY2FUJI_TARGET_FILE;
        opts.output_path = args.output.empty() ? nullptr : args.output.c_str();
        opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
        if (args.outputFormat == "rgb8") opts.output_format = SONY2FUJI_OUTPUT_RGB8;
        else if (args.outputFormat == "png") opts.output_format = SONY2FUJI_OUTPUT_PNG;
        else if (args.outputFormat == "jpeg") opts.output_format = SONY2FUJI_OUTPUT_JPEG;
        else if (args.outputFormat == "dng") opts.output_format = SONY2FUJI_OUTPUT_DNG;
        opts.jpeg_quality = 95;

        const char* jsonPtr = editJson.empty() ? nullptr : editJson.c_str();
        if (args.rgba16) {
            st = sony2fuji_session_render_rgba16_with_options(sg.s, &opts, jsonPtr, &outBuf.buf);
        } else {
            st = sony2fuji_session_render(sg.s, &opts, jsonPtr, &outBuf.buf, args.hasRoi ? &roiOut : nullptr);
        }
    }
    const double ms = elapsedMs(t0, Clock::now());

    if (st == SONY2FUJI_STATUS_OK && !args.dumpRaw.empty() && outBuf.buf.data && outBuf.buf.size_bytes > 0) {
        writeBinaryFile(args.dumpRaw, outBuf.buf.data, outBuf.buf.size_bytes);
    }

    uint32_t geoW = 0, geoH = 0;
    const auto geoSt = sony2fuji_session_get_geometry_size(sg.s, &geoW, &geoH);
    const char* err = sony2fuji_session_get_gpu_error(sg.s);

    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"status_message", sony2fuji_status_message(st)},
        {"backend", backendName(sony2fuji_session_get_last_backend(sg.s))},
        {"fallback_reason", static_cast<int>(sony2fuji_session_get_gpu_fallback_reason(sg.s))},
        {"unsupported_reason", static_cast<int>(sony2fuji_session_get_unsupported_reason(sg.s))},
        {"gpu_error", err ? std::string(err) : ""},
        {"raw_decode_count", sony2fuji_session_get_raw_decode_count(sg.s)},
        {"geometry_status", static_cast<int>(geoSt)},
        {"geometry_width", geoW},
        {"geometry_height", geoH},
        {"width", outBuf.buf.width},
        {"height", outBuf.buf.height},
        {"stride_bytes", outBuf.buf.stride_bytes},
        {"size_bytes", outBuf.buf.size_bytes},
        {"fnv1a64", fnv1a64(outBuf.buf.data, outBuf.buf.size_bytes)},
        {"elapsed_ms", ms},
        {"max_rss_mib", getMaxRssMiB()},
        {"roi_active", roiOut.active != 0},
        {"roi_full_native_width", roiOut.full_native_width},
        {"roi_full_native_height", roiOut.full_native_height},
    };
}

Json cmdDragLoop(const CliArgs& args) {
    if (args.inputJson.empty()) throw std::invalid_argument("--input-json required");
    const Json cfg = Json::parse(readTextFile(args.inputJson));
    const std::string inputPath = cfg.at("input_path").get<std::string>();
    const std::string gpuStr = cfg.value("gpu", std::string("auto"));
    const uint32_t previewEdge = cfg.value("preview_long_edge", 1280u);
    const std::string lensDb = cfg.value("lens_db", std::string(""));
    const bool interactivePreview = cfg.value("interactive_preview", false);
    const bool viewportPreview = cfg.value("viewport_preview", false);

    SessionGuard sg;
    setGpu(sg.s, parseGpuMode(gpuStr));
    if (!lensDb.empty()) sony2fuji_session_set_lens_database(sg.s, lensDb.c_str());

    auto makeOpts = [&](const std::string& p) {
        sony2fuji_render_options_v1 opts{};
        opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        opts.struct_size = sizeof(opts);
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = p.c_str();
        opts.intent = SONY2FUJI_INTENT_PREVIEW;
        opts.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
        opts.long_edge = previewEdge;
        opts.preview_long_edge = previewEdge;
        opts.interactive_preview = interactivePreview ? 1 : 0;
        opts.viewport_preview = viewportPreview ? 1 : 0;
        opts.output_target = SONY2FUJI_TARGET_BUFFER;
        opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
        return opts;
    };

    if (cfg.contains("warmup_json") && !cfg["warmup_json"].is_null()) {
        std::string wJson = cfg["warmup_json"].is_string()
            ? cfg["warmup_json"].get<std::string>()
            : cfg["warmup_json"].dump();
        auto opts = makeOpts(inputPath);
        BufferGuard bg;
        const auto wst = sony2fuji_session_render(sg.s, &opts, wJson.c_str(), &bg.buf, nullptr);
        if (wst != SONY2FUJI_STATUS_OK) {
            return Json{{"ok", false}, {"status", static_cast<int>(wst)}, {"stage", "warmup"}};
        }
    }

    const uint64_t decodesBeforeDrag = sony2fuji_session_get_raw_decode_count(sg.s);
    std::vector<double> frameMs;
    Json stepResults = Json::array();
    int maxDiffOverall = 0;
    double maxRmseOverall = 0.0;

    const auto& steps = cfg.at("steps");
    for (size_t i = 0; i < steps.size(); ++i) {
        const auto& step = steps[i];
        const std::string stepInput = step.value("input_path", inputPath);
        const std::string stepJson = step["edit_json"].is_string()
            ? step["edit_json"].get<std::string>()
            : step["edit_json"].dump();
        const bool compareFresh = step.value("compare_fresh", false);
        const std::string refGpu = step.value("ref_gpu", std::string("off"));

        auto opts = makeOpts(stepInput);
        BufferGuard outBuf;
        const auto t0 = Clock::now();
        const auto st = sony2fuji_session_render(sg.s, &opts, stepJson.c_str(), &outBuf.buf, nullptr);
        const double dt = elapsedMs(t0, Clock::now());
        if (st == SONY2FUJI_STATUS_OK) {
            frameMs.push_back(dt);
        }

        int stepMaxDiff = 0;
        double stepRmse = 0.0;
        if (compareFresh && st == SONY2FUJI_STATUS_OK) {
            SessionGuard refSg;
            setGpu(refSg.s, parseGpuMode(refGpu));
            if (!lensDb.empty()) sony2fuji_session_set_lens_database(refSg.s, lensDb.c_str());
            BufferGuard refBuf;
            const auto rst = sony2fuji_session_render(refSg.s, &opts, stepJson.c_str(), &refBuf.buf, nullptr);
            if (rst == SONY2FUJI_STATUS_OK && refBuf.buf.size_bytes == outBuf.buf.size_bytes) {
                const auto* pa = static_cast<const uint8_t*>(outBuf.buf.data);
                const auto* pb = static_cast<const uint8_t*>(refBuf.buf.data);
                double sq = 0.0;
                for (size_t k = 0; k < outBuf.buf.size_bytes; ++k) {
                    int d = std::abs(static_cast<int>(pa[k]) - static_cast<int>(pb[k]));
                    if (d > stepMaxDiff) stepMaxDiff = d;
                    sq += static_cast<double>(d) * static_cast<double>(d);
                }
                stepRmse = std::sqrt(sq / static_cast<double>(outBuf.buf.size_bytes));
                maxDiffOverall = std::max(maxDiffOverall, stepMaxDiff);
                maxRmseOverall = std::max(maxRmseOverall, stepRmse);
            }
        }

        stepResults.push_back(Json{
            {"index", i},
            {"status", static_cast<int>(st)},
            {"elapsed_ms", dt},
            {"backend", backendName(sony2fuji_session_get_last_backend(sg.s))},
            {"fallback_reason", static_cast<int>(sony2fuji_session_get_gpu_fallback_reason(sg.s))},
            {"width", outBuf.buf.width},
            {"height", outBuf.buf.height},
            {"fnv1a64", fnv1a64(outBuf.buf.data, outBuf.buf.size_bytes)},
            {"max_diff_vs_ref", stepMaxDiff},
            {"rmse_u8_vs_ref", stepRmse},
        });
    }

    const uint64_t decodesAfterDrag = sony2fuji_session_get_raw_decode_count(sg.s);
    return Json{
        {"ok", true},
        {"stats", statsFromSamples(frameMs)},
        {"raw_decode_count_before", decodesBeforeDrag},
        {"raw_decode_count_after", decodesAfterDrag},
        {"raw_decode_delta", decodesAfterDrag - decodesBeforeDrag},
        {"max_diff_vs_ref", maxDiffOverall},
        {"max_rmse_u8_vs_ref", maxRmseOverall},
        {"steps", stepResults},
    };
}

Json cmdAnalyzeImage(const CliArgs& args) {
    sony2fuji_pixel_format fmt = SONY2FUJI_PIXEL_RGBA8;
    size_t bpp = 4;
    if (args.pixelFormat == "bgra8") fmt = SONY2FUJI_PIXEL_BGRA8;
    else if (args.pixelFormat == "rgb8") { fmt = SONY2FUJI_PIXEL_RGB8; bpp = 3; }

    std::vector<uint8_t> pixels;
    sony2fuji_buffer img{};
    BufferGuard loaded;

    if (!args.input.empty()) {
        const auto lst = sony2fuji_load_display_image(args.input.c_str(), &loaded.buf);
        if (lst != SONY2FUJI_STATUS_OK) {
            return Json{{"ok", false}, {"status", static_cast<int>(lst)}, {"stage", "load_display_image"}};
        }
        img = loaded.buf;
    } else if (args.width == 0 || args.height == 0) {
        img.data = nullptr;
        img.width = args.width;
        img.height = args.height;
        img.stride_bytes = 0;
        img.size_bytes = 0;
        img.pixel_format = fmt;
    } else {
        const uint32_t stride = args.width * static_cast<uint32_t>(bpp) + args.stridePad;
        pixels.assign(static_cast<size_t>(stride) * args.height, 0xA5);
        for (uint32_t y = 0; y < args.height; ++y) {
            for (uint32_t x = 0; x < args.width; ++x) {
                size_t off = static_cast<size_t>(y) * stride + static_cast<size_t>(x) * bpp;
                if (fmt == SONY2FUJI_PIXEL_BGRA8) {
                    pixels[off + 0] = static_cast<uint8_t>(args.fillB);
                    pixels[off + 1] = static_cast<uint8_t>(args.fillG);
                    pixels[off + 2] = static_cast<uint8_t>(args.fillR);
                    pixels[off + 3] = 255;
                } else if (fmt == SONY2FUJI_PIXEL_RGBA8) {
                    pixels[off + 0] = static_cast<uint8_t>(args.fillR);
                    pixels[off + 1] = static_cast<uint8_t>(args.fillG);
                    pixels[off + 2] = static_cast<uint8_t>(args.fillB);
                    pixels[off + 3] = 255;
                } else {
                    pixels[off + 0] = static_cast<uint8_t>(args.fillR);
                    pixels[off + 1] = static_cast<uint8_t>(args.fillG);
                    pixels[off + 2] = static_cast<uint8_t>(args.fillB);
                }
            }
        }
        img.data = pixels.data();
        img.width = args.width;
        img.height = args.height;
        img.stride_bytes = stride;
        img.size_bytes = pixels.size();
        img.pixel_format = fmt;
    }

    std::vector<uint32_t> bins(768, 999);
    uint32_t shadows = 777, highlights = 888;
    BufferGuard mask;
    const auto st = sony2fuji_analyze_image(
        &img,
        parseGpuMode(args.gpu),
        bins.data(),
        &shadows,
        &highlights,
        args.nullMask ? nullptr : &mask.buf);

    uint64_t sumR = 0, sumG = 0, sumB = 0;
    for (size_t i = 0; i < 256; ++i) {
        sumR += bins[i];
        sumG += bins[256 + i];
        sumB += bins[512 + i];
    }
    uint64_t alphaNonZero = 0;
    if (mask.buf.data && mask.buf.size_bytes > 0) {
        const auto* m = static_cast<const uint8_t*>(mask.buf.data);
        for (uint32_t y = 0; y < mask.buf.height; ++y) {
            const uint8_t* row = m + static_cast<size_t>(y) * mask.buf.stride_bytes;
            for (uint32_t x = 0; x < mask.buf.width; ++x) {
                if (row[x * 4 + 3] == 255) ++alphaNonZero;
            }
        }
        if (!args.dumpRaw.empty()) {
            writeBinaryFile(args.dumpRaw, mask.buf.data, mask.buf.size_bytes);
        }
    }

    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"width", img.width},
        {"height", img.height},
        {"shadows", shadows},
        {"highlights", highlights},
        {"bins_sum_r", sumR},
        {"bins_sum_g", sumG},
        {"bins_sum_b", sumB},
        {"bins_unchanged_sentinel", bins[0] == 999},
        {"mask_present", mask.buf.data != nullptr},
        {"mask_size_bytes", mask.buf.size_bytes},
        {"mask_stride_bytes", mask.buf.stride_bytes},
        {"mask_alpha_255_count", alphaNonZero},
        {"mask_fnv1a64", fnv1a64(mask.buf.data, mask.buf.size_bytes)},
    };
}

Json cmdDiagnoseImage(const CliArgs& args) {
    sony2fuji_buffer img{};
    BufferGuard loaded;
    std::vector<uint8_t> synth;
    if (!args.input.empty()) {
        const auto lst = sony2fuji_load_display_image(args.input.c_str(), &loaded.buf);
        if (lst != SONY2FUJI_STATUS_OK) {
            return Json{{"ok", false}, {"status", static_cast<int>(lst)}};
        }
        img = loaded.buf;
    } else {
        synth.resize(static_cast<size_t>(args.width) * args.height * 4);
        for (size_t i = 0; i < synth.size(); i += 4) {
            synth[i] = static_cast<uint8_t>(args.fillR);
            synth[i + 1] = static_cast<uint8_t>(args.fillG);
            synth[i + 2] = static_cast<uint8_t>(args.fillB);
            synth[i + 3] = 255;
        }
        img.data = synth.data();
        img.width = args.width;
        img.height = args.height;
        img.stride_bytes = args.width * 4;
        img.size_bytes = synth.size();
        img.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    }

    sony2fuji_bsh_diagnose_options opts{};
    opts.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    opts.struct_size = sizeof(opts);
    opts.sample_stride = 1;
    sony2fuji_bsh_diagnosis diag{};
    diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    diag.struct_size = sizeof(diag);

    const auto t0 = Clock::now();
    const auto st = sony2fuji_diagnose_image(&img, &opts, &diag);
    const double ms = elapsedMs(t0, Clock::now());

    sony2fuji_bsh_sample_query sq{};
    sq.version = SONY2FUJI_BSH_SAMPLE_VERSION;
    sq.struct_size = sizeof(sq);
    sq.norm_x = 0.5f;
    sq.norm_y = 0.5f;
    sq.radius_norm = 0.01f;
    sony2fuji_bsh_sample_result sr{};
    sr.version = SONY2FUJI_BSH_SAMPLE_VERSION;
    sr.struct_size = sizeof(sr);
    const auto sst = sony2fuji_sample_region_bsh(&img, &sq, &sr);

    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK && sst == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"sample_status", static_cast<int>(sst)},
        {"elapsed_ms", ms},
        {"width", diag.width},
        {"height", diag.height},
        {"sampled_pixels", diag.sampled_pixels},
        {"mean_luma_0_1", diag.mean_luma_0_1},
        {"shadow_crush_pct", diag.shadow_crush_pct},
        {"white_blowout_pct", diag.white_blowout_pct},
        {"cast_hint", static_cast<int>(diag.cast_hint)},
        {"sample_rgb_8bit", {sr.rgb_8bit[0], sr.rgb_8bit[1], sr.rgb_8bit[2]}},
    };
}

Json cmdToneCurve(const CliArgs& args) {
    if (!args.inputJson.empty()) {
        const Json cfgJson = Json::parse(readTextFile(args.inputJson));
        sony2fuji_tone_curve_config c{};
        c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
        c.struct_size = sizeof(c);
        c.mode = SONY2FUJI_CURVE_CUSTOM;
        const auto& pts = cfgJson.at("points");
        c.count = static_cast<uint32_t>(std::min<size_t>(pts.size(), SONY2FUJI_TONE_CURVE_MAX_POINTS));
        for (uint32_t i = 0; i < c.count; ++i) {
            c.points[i] = {pts[i][0].get<double>(), pts[i][1].get<double>()};
        }
        std::vector<double> xs, ys;
        for (const auto& v : cfgJson.at("xs")) xs.push_back(v.get<double>());
        ys.resize(xs.size(), 0.0);
        const auto st = sony2fuji_sample_tone_curve_v2(&c, nullptr, xs.data(), ys.data(), static_cast<uint32_t>(xs.size()));
        return Json{{"ok", st == SONY2FUJI_STATUS_OK}, {"status", static_cast<int>(st)}, {"ys", ys}};
    }

    sony2fuji_tone_curve_config c{};
    c.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
    c.struct_size = sizeof(c);
    c.mode = SONY2FUJI_CURVE_CUSTOM;
    if (args.mode == "invalid_dup_x") {
        c.count = 4;
        c.points[0] = {0.0, 0.0}; c.points[1] = {0.5, 0.4}; c.points[2] = {0.5, 0.6}; c.points[3] = {1.0, 1.0};
    } else if (args.mode == "invalid_dec_x") {
        c.count = 4;
        c.points[0] = {0.0, 0.0}; c.points[1] = {0.6, 0.4}; c.points[2] = {0.4, 0.6}; c.points[3] = {1.0, 1.0};
    } else if (args.mode == "invalid_count34") {
        c.count = 34;
    } else {
        c.count = 3;
        c.points[0] = {0.0, 0.1}; c.points[1] = {0.5, 0.55}; c.points[2] = {1.0, 0.9};
    }
    std::vector<double> xs(256), ys(256, 0.0);
    for (size_t i = 0; i < 256; ++i) xs[i] = static_cast<double>(i) / 255.0;
    const auto st = sony2fuji_sample_tone_curve_v2(&c, nullptr, xs.data(), ys.data(), 256);
    return Json{{"ok", st == SONY2FUJI_STATUS_OK}, {"status", static_cast<int>(st)}, {"ys", ys}};
}

Json cmdInspectLut(const CliArgs& args) {
    Json items = Json::array();
    for (const auto& p : args.paths) {
        const auto colorState = sony2fuji_inspect_lut_color(p.c_str());
        sony2fuji_look_format fmt = SONY2FUJI_LOOK_UNKNOWN;
        uint32_t fmtVer = 0;
        const auto vst = sony2fuji_validate_look(p.c_str(), &fmt, &fmtVer);
        items.push_back(Json{
            {"path", p},
            {"color_state", static_cast<int>(colorState)},
            {"validate_status", static_cast<int>(vst)},
            {"format", static_cast<int>(fmt)},
            {"format_version", fmtVer},
        });
    }
    return Json{{"ok", true}, {"items", items}};
}

Json cmdHdrProbe(const CliArgs& args) {
    if (args.input.empty()) throw std::invalid_argument("--input required");
    auto info = initHdrStruct<sony2fuji_hdr_source_info_v1>();
    auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    sony2fuji_status st = SONY2FUJI_STATUS_UNSUPPORTED;
    if (args.kind == "camera_raw") {
        st = sony2fuji_hdr_probe_camera_raw(args.input.c_str(), &info, &diag);
    } else if (args.kind == "proraw") {
        st = sony2fuji_hdr_probe_proraw(args.input.c_str(), &info, &diag);
    } else {
        st = sony2fuji_hdr_probe(args.input.c_str(), &info, &diag);
    }
    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"reason", diag.reason},
        {"field", diag.field},
        {"width", info.width},
        {"height", info.height},
        {"orientation", info.orientation},
        {"container", info.container},
        {"protocol", info.protocol},
        {"color_description", info.color_description},
        {"content_headroom", info.content_headroom},
        {"headroom_kind", info.headroom_kind},
    };
}

Json cmdHdrDisplay(const CliArgs& args) {
    if (args.inputJson.empty()) throw std::invalid_argument("--input-json required");
    const Json cfg = Json::parse(readTextFile(args.inputJson));
    const uint32_t w = cfg.at("width").get<uint32_t>();
    const uint32_t h = cfg.at("height").get<uint32_t>();
    std::vector<float> hdrData = cfg.at("hdr").get<std::vector<float>>();
    std::vector<float> sdrData = cfg.at("sdr").get<std::vector<float>>();
    const float displayHeadroom = cfg.value("display_headroom", 4.0f);
    const float contentHeadroom = cfg.value("content_headroom", 4.0f);
    const uint32_t flags = cfg.value("flags", 0u);
    const bool undersize = cfg.value("undersized_dst", false);

    auto hdrBuf = initHdrStruct<sony2fuji_hdr_buffer_v1>();
    hdrBuf.data = hdrData.data();
    hdrBuf.size_bytes = hdrData.size() * sizeof(float);
    hdrBuf.width = w;
    hdrBuf.height = h;
    hdrBuf.stride_bytes = static_cast<uint64_t>(w) * 3 * sizeof(float);
    hdrBuf.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
    hdrBuf.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
    hdrBuf.content_headroom = contentHeadroom;
    hdrBuf.headroom_kind = SONY2FUJI_HDR_HEADROOM_DECLARED;

    auto sdrBuf = initHdrStruct<sony2fuji_hdr_buffer_v1>();
    sdrBuf.data = sdrData.data();
    sdrBuf.size_bytes = sdrData.size() * sizeof(float);
    sdrBuf.width = w;
    sdrBuf.height = h;
    sdrBuf.stride_bytes = static_cast<uint64_t>(w) * 3 * sizeof(float);
    sdrBuf.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
    sdrBuf.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
    sdrBuf.content_headroom = 1.0f;
    sdrBuf.headroom_kind = SONY2FUJI_HDR_HEADROOM_DECLARED;

    std::vector<uint32_t> evBins(SONY2FUJI_HDR_LUMINANCE_BINS, 0);
    uint32_t aboveWhite = 0;
    float peakLuma = 0.0f;
    const auto lumSt = sony2fuji_hdr_analyze_luminance(&hdrBuf, evBins.data(), &aboveWhite, &peakLuma);

    const bool isBgra8 = (flags & SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB) != 0;
    const uint64_t bpp = isBgra8 ? 4ULL : 8ULL;
    const uint64_t stride = static_cast<uint64_t>(w) * bpp;
    uint64_t dstSize = stride * h;
    std::vector<uint8_t> dst(dstSize, 0);
    if (undersize && dstSize > 0) dstSize -= 1;

    const auto t0 = Clock::now();
    const auto dispSt = sony2fuji_hdr_display_into(
        &hdrBuf, &sdrBuf, displayHeadroom, contentHeadroom, flags, dst.data(), dstSize, stride);
    const double ms = elapsedMs(t0, Clock::now());

    Json halvesHex = Json::array();
    if (dispSt == SONY2FUJI_STATUS_OK && !isBgra8) {
        const auto* u16 = reinterpret_cast<const uint16_t*>(dst.data());
        const size_t count = static_cast<size_t>(w) * h * 4;
        for (size_t i = 0; i < count; ++i) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "0x%04x", u16[i]);
            halvesHex.push_back(std::string(buf));
        }
    }
    uint64_t evSum = 0;
    for (uint32_t v : evBins) evSum += v;

    return Json{
        {"ok", dispSt == SONY2FUJI_STATUS_OK},
        {"luminance_status", static_cast<int>(lumSt)},
        {"display_status", static_cast<int>(dispSt)},
        {"ev_bins_sum", evSum},
        {"above_white", aboveWhite},
        {"peak_luminance", peakLuma},
        {"halves_hex", halvesHex},
        {"elapsed_ms", ms},
    };
}

Json cmdHdrRender(const CliArgs& args) {
    if (args.input.empty()) throw std::invalid_argument("--input required");
    SessionGuard sg;
    const sony2fuji_gpu_mode requestedGpu = parseGpuMode(args.gpu);
    // Decode stages (ProRAW DNG SDK / HDR raster / camera RAW decode) execute on CPU and reject
    // SONY2FUJI_GPU_FORCE; run decode under AUTO when Force is requested, then switch to FORCE
    // strictly before sony2fuji_hdr_render_json so the GPU HDR render stage is verified under Force.
    setGpu(sg.s, requestedGpu == SONY2FUJI_GPU_FORCE ? SONY2FUJI_GPU_AUTO : requestedGpu);

    std::string editJson = args.editJson;
    if (!args.editJsonFile.empty()) editJson = readTextFile(args.editJsonFile);
    if (editJson.empty()) {
        editJson = Json{
            {"schema_version", 16},
            {"processing", {{"family", "rawlab_hdr"}, {"version", 9}, {"quality", "standard"}}},
            {"input", {{"path", args.input}, {"type", args.kind == "camera_raw" ? "raw" : (args.kind == "proraw" ? "proraw" : "hdr_raster")}}},
            {"edits", {
                {"exposure", {{"ev", 0.25}}},
                {"white_balance", {{"mode", "relative"}, {"relative_temperature", 6500.0}, {"relative_tint", 0.0}}},
                {"tone", {{"contrast", 1.1}, {"saturation", 1.05}, {"highlights", -0.2}, {"shadows", 0.2}}},
            }},
            {"output", {{"path", "out.jpg"}, {"format", "hdr_jpeg"}, {"base_color", "display_p3"}, {"jpeg_quality", 93}}},
        }.dump();
    }

    HdrPairGuard source;
    auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = (args.intent == "final") ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
    decOpts.long_edge = (decOpts.intent == SONY2FUJI_INTENT_FINAL)
        ? 0u
        : (args.longEdge > 0 ? args.longEdge : 1280u);

    sony2fuji_status decSt = SONY2FUJI_STATUS_UNSUPPORTED;
    if (args.kind == "camera_raw") {
        decSt = sony2fuji_hdr_decode_camera_raw_json(sg.s, args.input.c_str(), &decOpts, editJson.c_str(), &source.pair, &diag);
    } else if (args.kind == "proraw") {
        const fs::path tmpDir = fs::temp_directory_path();
        decSt = sony2fuji_hdr_decode_proraw(sg.s, args.input.c_str(), &decOpts, tmpDir.string().c_str(), &source.pair, &diag);
    } else {
        decSt = sony2fuji_hdr_decode_with_session(sg.s, args.input.c_str(), &decOpts, &source.pair, &diag);
    }
    if (decSt != SONY2FUJI_STATUS_OK) {
        return Json{
            {"ok", false},
            {"stage", "decode"},
            {"status", static_cast<int>(decSt)},
            {"reason", diag.reason},
            {"field", diag.field},
            {"raw_decode_count", sony2fuji_session_get_raw_decode_count(sg.s)},
        };
    }

    const uint64_t srcHdrHashBefore = fnv1a64(source.pair.hdr.data, source.pair.hdr.size_bytes);
    const uint64_t srcSdrHashBefore = fnv1a64(source.pair.sdr.data, source.pair.sdr.size_bytes);
    std::vector<uint8_t> srcShaBefore(source.pair.source_sha256, source.pair.source_sha256 + 32);

    auto renderOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
    renderOpts.intent = decOpts.intent;
    renderOpts.long_edge = (decOpts.intent == SONY2FUJI_INTENT_FINAL)
        ? args.longEdge
        : decOpts.long_edge;

    if (requestedGpu == SONY2FUJI_GPU_FORCE) {
        setGpu(sg.s, SONY2FUJI_GPU_FORCE);
    }

    sony2fuji_status rendSt = SONY2FUJI_STATUS_OK;
    double lastMs = 0.0;
    uint32_t outW = 0, outH = 0;
    uint64_t outSdrHash = 0, outHdrHash = 0;
    std::string backend;

    for (uint32_t r = 0; r < std::max(1u, args.repeats); ++r) {
        HdrPairGuard edited;
        const auto t0 = Clock::now();
        rendSt = sony2fuji_hdr_render_json(sg.s, &source.pair, &renderOpts, editJson.c_str(), &edited.pair, &diag);
        lastMs = elapsedMs(t0, Clock::now());
        if (rendSt != SONY2FUJI_STATUS_OK) break;
        outW = edited.pair.hdr.width;
        outH = edited.pair.hdr.height;
        outSdrHash = fnv1a64(edited.pair.sdr.data, edited.pair.sdr.size_bytes);
        outHdrHash = fnv1a64(edited.pair.hdr.data, edited.pair.hdr.size_bytes);
        backend = backendName(sony2fuji_session_get_last_backend(sg.s));
        if (r == 0 && !args.output.empty()) {
            auto expCfg = initHdrStruct<sony2fuji_hdr_export_config_v1>();
            expCfg.jpeg_quality = 93;
            expCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
            expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
            expCfg.metadata_source_path = (args.kind == "camera_raw") ? nullptr : args.input.c_str();
            std::memcpy(expCfg.source_sha256, edited.pair.source_sha256, 32);
            const auto est = sony2fuji_hdr_export_jpeg_with_session(sg.s, &edited.pair, &expCfg, args.output.c_str(), &diag);
            if (est != SONY2FUJI_STATUS_OK) {
                return Json{{"ok", false}, {"stage", "export_jpeg"}, {"status", static_cast<int>(est)}, {"reason", diag.reason}};
            }
        }
    }

    const uint64_t srcHdrHashAfter = fnv1a64(source.pair.hdr.data, source.pair.hdr.size_bytes);
    const uint64_t srcSdrHashAfter = fnv1a64(source.pair.sdr.data, source.pair.sdr.size_bytes);
    const bool immutable = (srcHdrHashBefore == srcHdrHashAfter) && (srcSdrHashBefore == srcSdrHashAfter) &&
                           std::equal(srcShaBefore.begin(), srcShaBefore.end(), source.pair.source_sha256);

    return Json{
        {"ok", rendSt == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(rendSt)},
        {"reason", diag.reason},
        {"field", diag.field},
        {"backend", backend},
        {"raw_decode_count", sony2fuji_session_get_raw_decode_count(sg.s)},
        {"source_immutability_ok", immutable},
        {"elapsed_ms", lastMs},
        {"width", outW},
        {"height", outH},
        {"sdr_fnv1a64", outSdrHash},
        {"hdr_fnv1a64", outHdrHash},
    };
}

Json cmdPyramid(const CliArgs& args) {
    int32_t level = -1;
    const auto stLevel = sony2fuji_pyramid_level(args.zoom, args.baseScale, &level);

    sony2fuji_pyramid_config_v1 cfg{};
    cfg.version = SONY2FUJI_PYRAMID_CONFIG_V1_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.full_width = args.width > 64 ? args.width : 6000;
    cfg.full_height = args.height > 64 ? args.height : 4000;
    cfg.tile_size = args.tileSize;
    cfg.overscan_ring = 1;
    cfg.zoom_scale = args.zoom;
    cfg.base_scale = args.baseScale;
    cfg.visible_x0 = 0.25; cfg.visible_y0 = 0.25; cfg.visible_x1 = 0.75; cfg.visible_y1 = 0.75;

    std::vector<sony2fuji_pyramid_tile_v1> tiles(256);
    uint32_t tileCount = 0;
    const auto stTiles = sony2fuji_pyramid_tiles(&cfg, tiles.data(), static_cast<uint32_t>(tiles.size()), &tileCount);

    std::vector<sony2fuji_pyramid_tile_v1> grid(512);
    uint32_t gridCount = 0;
    const auto stGrid = sony2fuji_pyramid_level0_grid(cfg.full_width, cfg.full_height, cfg.tile_size, grid.data(), static_cast<uint32_t>(grid.size()), &gridCount);

    sony2fuji_detail_coverage_query_v1 dq{};
    dq.version = SONY2FUJI_DETAIL_COVERAGE_QUERY_V1_VERSION;
    dq.struct_size = sizeof(dq);
    dq.tile_pixel_width = 1024;
    dq.tile_pixel_height = 1024;
    dq.full_width = cfg.full_width;
    dq.full_height = cfg.full_height;
    dq.max_output_long_edge = 1024;
    dq.tile_norm_x0 = 0.0; dq.tile_norm_y0 = 0.0; dq.tile_norm_x1 = 0.5; dq.tile_norm_y1 = 0.5;
    dq.visible_norm_x0 = 0.1; dq.visible_norm_y0 = 0.1; dq.visible_norm_x1 = 0.4; dq.visible_norm_y1 = 0.4;
    dq.required_zoom_scale = args.zoom;
    int32_t covers = 0;
    const auto stCovers = sony2fuji_detail_overlay_covers(&dq, &covers);

    return Json{
        {"ok", stLevel == SONY2FUJI_STATUS_OK && stTiles == SONY2FUJI_STATUS_OK && stGrid == SONY2FUJI_STATUS_OK && stCovers == SONY2FUJI_STATUS_OK},
        {"level", level},
        {"tile_count", tileCount},
        {"level0_grid_count", gridCount},
        {"detail_overlay_covers", covers != 0},
    };
}

Json cmdInspection(const CliArgs& args) {
    sony2fuji_inspection_sample s{};
    s.version = SONY2FUJI_INSPECTION_SAMPLE_VERSION;
    s.struct_size = sizeof(s);
    const auto stColor = sony2fuji_inspection_color_from_rgb(200, 120, 80, &s);

    uint8_t or_ = 0, og_ = 0, ob_ = 0;
    const auto stPx = sony2fuji_inspection_overlay_pixel(200, 120, 80, SONY2FUJI_INSPECTION_OVERLAY_SKETCH_LUMINANCE, &or_, &og_, &ob_);

    std::vector<uint8_t> srcData(32 * 32 * 4, 160);
    sony2fuji_buffer src{};
    src.data = srcData.data();
    src.size_bytes = srcData.size();
    src.width = 32;
    src.height = 32;
    src.stride_bytes = 32 * 4;
    src.pixel_format = SONY2FUJI_PIXEL_RGBA8;

    sony2fuji_inspection_sample patch{};
    patch.version = SONY2FUJI_INSPECTION_SAMPLE_VERSION;
    patch.struct_size = sizeof(patch);
    const auto stPatch = sony2fuji_inspection_sample_patch(&src, 0.5, 0.5, 2, &patch);

    std::vector<uint8_t> dstData(32 * 32 * 4, 0);
    sony2fuji_buffer dst{dstData.data(), dstData.size(), 32, 32, 32 * 4, SONY2FUJI_PIXEL_RGBA8};
    const auto stRender = sony2fuji_inspection_render_overlay(&src, SONY2FUJI_INSPECTION_OVERLAY_WARM_COOL_BW, &dst);

    return Json{
        {"ok", stColor == SONY2FUJI_STATUS_OK && stPx == SONY2FUJI_STATUS_OK && stPatch == SONY2FUJI_STATUS_OK && stRender == SONY2FUJI_STATUS_OK},
        {"sample_hue_deg", s.hue_deg},
        {"overlay_pixel", {or_, og_, ob_}},
        {"patch_luminance", patch.luminance},
        {"rendered_size_bytes", dst.size_bytes},
        {"rendered_fnv1a64", fnv1a64(dst.data, dst.size_bytes)},
    };
}

Json cmdPtpip() {
    uint8_t guid[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t buf[256] = {};
    size_t outLen = 0;
    const auto stBuild = sony2fuji_sony_ptpip_build_init_cmd(guid, "RawLabE2E", 0x00010000u, buf, sizeof(buf), &outLen);

    sony2fuji_sony_ptpip_header hdr{};
    const auto stHdr = sony2fuji_sony_ptpip_parse_header(buf, 8, 4096, &hdr);

    // Negative check: truncated buffer
    sony2fuji_sony_ptpip_response resp{};
    uint8_t badPayload[3] = {0x01, 0x20, 0x00};
    const auto stBadResp = sony2fuji_sony_ptpip_parse_response(badPayload, sizeof(badPayload), &resp);

    // Negative check: oversized payload header
    uint8_t bigHdr[8] = {0xff, 0xff, 0xff, 0x7f, 0x01, 0x00, 0x00, 0x00};
    const auto stBigHdr = sony2fuji_sony_ptpip_parse_header(bigHdr, sizeof(bigHdr), 4096, &hdr);

    return Json{
        {"ok", stBuild == SONY2FUJI_STATUS_OK && stHdr == SONY2FUJI_STATUS_OK && stBadResp != SONY2FUJI_STATUS_OK && stBigHdr != SONY2FUJI_STATUS_OK},
        {"init_cmd_len", outLen},
        {"bad_response_status", static_cast<int>(stBadResp)},
        {"oversized_header_status", static_cast<int>(stBigHdr)},
    };
}

Json cmdGuiStore(const CliArgs& args) {
    if (args.inputJson.empty()) throw std::invalid_argument("--input-json required");
    const std::string reqStr = readTextFile(args.inputJson);
    const uint32_t count = std::max(1u, args.repeats);
    std::vector<double> samples;
    samples.reserve(count);
    sony2fuji::gui_store::GuiStoreResult lastRes;

    for (uint32_t i = 0; i < count; ++i) {
        const auto t0 = Clock::now();
        if (args.op == "save_preset") {
            lastRes = sony2fuji::gui_store::savePresetFromRequestJson(reqStr);
        } else {
            lastRes = sony2fuji::gui_store::syncPhotoEditFromRequestJson(reqStr);
        }
        samples.push_back(elapsedMs(t0, Clock::now()));
        if (!lastRes.ok) break;
    }

    Json parsedResult = nullptr;
    if (!lastRes.resultJson.empty()) {
        try { parsedResult = Json::parse(lastRes.resultJson); } catch (...) {}
    }
    return Json{
        {"ok", lastRes.ok},
        {"status", static_cast<int>(lastRes.status)},
        {"code", lastRes.code},
        {"message", lastRes.message},
        {"result", parsedResult},
        {"stats", statsFromSamples(samples)},
    };
}

Json cmdAiProbe(const CliArgs& args) {
    const int32_t hw = sony2fuji_ai_hardware_available();
    const int32_t avail = sony2fuji_ai_available();
    SessionGuard sg;

    if (args.op == "invalid_blend") {
        const auto stNeg = sony2fuji_session_set_ai_denoise_blend(sg.s, -0.1f);
        const auto stOver = sony2fuji_session_set_ai_denoise_blend(sg.s, 1.5f);
        const auto stNan = sony2fuji_session_set_ai_denoise_blend(sg.s, std::numeric_limits<float>::quiet_NaN());
        return Json{
            {"ok", stNeg == SONY2FUJI_STATUS_INVALID_ARGUMENT && stOver == SONY2FUJI_STATUS_INVALID_ARGUMENT && stNan == SONY2FUJI_STATUS_INVALID_ARGUMENT},
            {"status_neg", static_cast<int>(stNeg)},
            {"status_over", static_cast<int>(stOver)},
            {"status_nan", static_cast<int>(stNan)},
        };
    }

    sony2fuji_ai_denoise_config aiCfg{};
    aiCfg.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    aiCfg.struct_size = sizeof(aiCfg);
    aiCfg.enabled = 1;
#ifdef __APPLE__
    aiCfg.backend = SONY2FUJI_AI_COREML;
#elif defined(_WIN32)
    aiCfg.backend = SONY2FUJI_AI_DIRECTML;
#else
    aiCfg.backend = SONY2FUJI_AI_AUTO;
#endif
    aiCfg.model_directory = args.modelDir.empty() ? nullptr : args.modelDir.c_str();
    aiCfg.cache_directory = args.cacheDir.empty() ? nullptr : args.cacheDir.c_str();
    const auto stSet = sony2fuji_session_set_ai_denoise(sg.s, &aiCfg);
    if (stSet != SONY2FUJI_STATUS_OK) {
        return Json{
            {"ok", false},
            {"stage", "set_ai_denoise"},
            {"status", static_cast<int>(stSet)},
            {"ai_available", avail != 0},
            {"ai_hardware_available", hw != 0},
            {"ai_error", sony2fuji_session_get_ai_error(sg.s)},
        };
    }

    sony2fuji_request req{};
    req.version = SONY2FUJI_REQUEST_VERSION;
    req.struct_size = sizeof(req);
    req.input_type = (args.inputType == "display_buffer") ? SONY2FUJI_INPUT_DISPLAY_BUFFER : SONY2FUJI_INPUT_RAW;
    req.input_path = args.input.empty() ? nullptr : args.input.c_str();
    req.wb_mode = SONY2FUJI_WB_CAMERA;
    req.brightness = 1.0f; req.contrast = 1.0f; req.saturation = 1.0f; req.lut_strength = 1.0f;
    req.intent = SONY2FUJI_INTENT_PREVIEW;
    req.preview_long_edge = 1280;
    req.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
    req.long_edge = 1280;
    req.output_target = SONY2FUJI_TARGET_BUFFER;
    req.output_format = SONY2FUJI_OUTPUT_RGBA8;

    if (args.op == "no_prepare") {
        BufferGuard outBuf;
        const auto stProc = sony2fuji_process(sg.s, &req, &outBuf.buf);
        return Json{
            {"ok", stProc == SONY2FUJI_STATUS_AI_NOT_READY},
            {"status", static_cast<int>(stProc)},
        };
    }

    if (args.op == "cancel_prepare") {
        auto cancelCb = [](void*, int32_t, uint64_t, uint64_t) -> int32_t { return 0; };
        const auto stPrep = sony2fuji_session_prepare_ai(sg.s, &req, cancelCb, nullptr);
        BufferGuard outBuf;
        const auto stProc = sony2fuji_process(sg.s, &req, &outBuf.buf);
        return Json{
            {"ok", stPrep == SONY2FUJI_STATUS_CANCELLED && stProc == SONY2FUJI_STATUS_AI_NOT_READY},
            {"prepare_status", static_cast<int>(stPrep)},
            {"process_status", static_cast<int>(stProc)},
        };
    }

    const auto t0 = Clock::now();
    const auto stPrep = sony2fuji_session_prepare_ai(sg.s, &req, nullptr, nullptr);
    const double prepMs = elapsedMs(t0, Clock::now());
    if (stPrep != SONY2FUJI_STATUS_OK) {
        return Json{
            {"ok", false},
            {"stage", "prepare_ai"},
            {"status", static_cast<int>(stPrep)},
            {"ai_error", sony2fuji_session_get_ai_error(sg.s)},
        };
    }

    BufferGuard out1;
    const auto t1 = Clock::now();
    const auto stProc1 = sony2fuji_process(sg.s, &req, &out1.buf);
    const double proc1Ms = elapsedMs(t1, Clock::now());
    const uint64_t decodesBeforeBlend = sony2fuji_session_get_raw_decode_count(sg.s);

    const auto tSet = Clock::now();
    const auto stBlend = sony2fuji_session_set_ai_denoise_blend(sg.s, 0.5f);
    const double blendSetMs = elapsedMs(tSet, Clock::now());

    BufferGuard out2;
    const auto t2 = Clock::now();
    const auto stProc2 = sony2fuji_process(sg.s, &req, &out2.buf);
    const double proc2Ms = elapsedMs(t2, Clock::now());
    const uint64_t decodesAfterBlend = sony2fuji_session_get_raw_decode_count(sg.s);

    int blendMaxDiff = 0;
    double blendMeanAbsDiff = 0.0;
    if (stProc1 == SONY2FUJI_STATUS_OK && stProc2 == SONY2FUJI_STATUS_OK &&
        out1.buf.data && out2.buf.data && out1.buf.size_bytes == out2.buf.size_bytes &&
        out1.buf.size_bytes > 0) {
        const auto* p1 = static_cast<const uint8_t*>(out1.buf.data);
        const auto* p2 = static_cast<const uint8_t*>(out2.buf.data);
        uint64_t absSum = 0;
        for (size_t k = 0; k < out1.buf.size_bytes; ++k) {
            const int d = std::abs(static_cast<int>(p1[k]) - static_cast<int>(p2[k]));
            if (d > blendMaxDiff) blendMaxDiff = d;
            absSum += static_cast<uint64_t>(d);
        }
        blendMeanAbsDiff = static_cast<double>(absSum) / static_cast<double>(out1.buf.size_bytes);
    }

    const char* aiBackend = sony2fuji_session_get_ai_backend(sg.s);
    return Json{
        {"ok", stProc1 == SONY2FUJI_STATUS_OK && stBlend == SONY2FUJI_STATUS_OK && stProc2 == SONY2FUJI_STATUS_OK},
        {"ai_available", avail != 0},
        {"ai_hardware_available", hw != 0},
        {"ai_backend", aiBackend ? std::string(aiBackend) : ""},
        {"prepare_ms", prepMs},
        {"process_ms", proc1Ms},
        {"blend_set_ms", blendSetMs},
        {"blend_process_ms", proc2Ms},
        {"blend_raw_decode_delta", decodesAfterBlend - decodesBeforeBlend},
        {"blend_max_diff", blendMaxDiff},
        {"blend_mean_abs_diff", blendMeanAbsDiff},
        {"fnv1a64_blend_1_0", fnv1a64(out1.buf.data, out1.buf.size_bytes)},
        {"fnv1a64_blend_0_5", fnv1a64(out2.buf.data, out2.buf.size_bytes)},
        {"width", out1.buf.width},
        {"height", out1.buf.height},
    };
}

Json cmdWaveletC5(const CliArgs& args) {
    SessionGuard sg;
    setGpu(sg.s, parseGpuMode(args.gpu));
    sony2fuji_session_set_processing_version(
        sg.s, args.version == 1 ? SONY2FUJI_PROCESSING_LEGACY : SONY2FUJI_PROCESSING_C5_V2);

    sony2fuji_wavelet_denoise_config wc{};
    wc.version = SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION;
    wc.struct_size = sizeof(wc);
    wc.enabled = 1;
    wc.luma = args.luma;
    wc.chroma = args.chroma;
    wc.coarse = args.coarse;
    const auto stSet = sony2fuji_session_set_wavelet_denoise(sg.s, &wc);
    if (stSet != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"stage", "set_wavelet_denoise"}, {"status", static_cast<int>(stSet)}};
    }

    if (args.cancelImmediately) {
        sony2fuji_session_set_cancellation_callback(sg.s, cancelAlwaysCallback, nullptr);
    }

    std::vector<uint8_t> synth;
    sony2fuji_request req{};
    req.version = SONY2FUJI_REQUEST_VERSION;
    req.struct_size = sizeof(req);
    if (!args.input.empty()) {
        req.input_type = SONY2FUJI_INPUT_RAW;
        req.input_path = args.input.c_str();
    } else {
        synth.resize(static_cast<size_t>(args.width) * args.height * 4);
        for (uint32_t y = 0; y < args.height; ++y) {
            for (uint32_t x = 0; x < args.width; ++x) {
                size_t off = (static_cast<size_t>(y) * args.width + x) * 4;
                uint32_t v = ((x * 7 + y * 13) % 40) + 96;
                synth[off + 0] = static_cast<uint8_t>(v);
                synth[off + 1] = static_cast<uint8_t>((v + 17) & 0xFF);
                synth[off + 2] = static_cast<uint8_t>((v + 31) & 0xFF);
                synth[off + 3] = 255;
            }
        }
        req.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        req.input_pixels = synth.data();
        req.input_width = args.width;
        req.input_height = args.height;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
    }
    req.wb_mode = SONY2FUJI_WB_CAMERA;
    req.brightness = 1.0f; req.contrast = 1.0f; req.saturation = 1.0f; req.lut_strength = 1.0f;
    req.intent = (args.intent == "final") ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
    req.preview_long_edge = args.longEdge > 0 ? args.longEdge : 2048;
    req.size_mode = args.longEdge > 0 ? SONY2FUJI_SIZE_FIT_LONG_EDGE : SONY2FUJI_SIZE_NATIVE;
    req.long_edge = args.longEdge;
    req.output_target = SONY2FUJI_TARGET_BUFFER;
    req.output_format = SONY2FUJI_OUTPUT_RGBA8;

    BufferGuard outBuf;
    const auto t0 = Clock::now();
    const auto st = sony2fuji_process(sg.s, &req, &outBuf.buf);
    const double ms = elapsedMs(t0, Clock::now());
    return Json{
        {"ok", st == SONY2FUJI_STATUS_OK},
        {"status", static_cast<int>(st)},
        {"backend", backendName(sony2fuji_session_get_last_backend(sg.s))},
        {"fallback_reason", static_cast<int>(sony2fuji_session_get_gpu_fallback_reason(sg.s))},
        {"width", outBuf.buf.width},
        {"height", outBuf.buf.height},
        {"fnv1a64", fnv1a64(outBuf.buf.data, outBuf.buf.size_bytes)},
        {"elapsed_ms", ms},
        {"max_rss_mib", getMaxRssMiB()},
    };
}

Json cmdConcurrentSessions(const CliArgs& args) {
    const uint32_t baseThreads = getLiveThreadCount();
    std::atomic<uint32_t> peakThreads{baseThreads};
    std::atomic<bool> stopMonitor{false};
    std::thread monitor([&]() {
        while (!stopMonitor.load(std::memory_order_relaxed)) {
            uint32_t cur = getLiveThreadCount();
            uint32_t prev = peakThreads.load(std::memory_order_relaxed);
            while (cur > prev && !peakThreads.compare_exchange_weak(prev, cur)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    const auto t0 = Clock::now();
    std::vector<int> statuses;
    std::vector<uint32_t> widths;
    std::vector<uint32_t> heights;
    std::mutex mu;
    bool allOk = true;

    if (args.mode == "storm") {
        const uint32_t nThreads = std::max(1u, args.threads);
        std::vector<std::thread> workers;
        for (uint32_t t = 0; t < nThreads; ++t) {
            workers.emplace_back([&, t]() {
                for (uint32_t c = 0; c < args.cycles; ++c) {
                    SessionGuard sg;
                    setGpu(sg.s, parseGpuMode(args.gpu));
                    if ((c + t) % 3 == 0) {
                        sony2fuji_session_set_cancellation_callback(sg.s, cancelAlwaysCallback, nullptr);
                    }
                    std::vector<uint8_t> synth(32 * 32 * 4, 128);
                    sony2fuji_request req{};
                    req.version = SONY2FUJI_REQUEST_VERSION;
                    req.struct_size = sizeof(req);
                    req.input_type = SONY2FUJI_INPUT_BUFFER;
                    req.input_pixels = synth.data();
                    req.input_width = 32;
                    req.input_height = 32;
                    req.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
                    req.input_color_space = SONY2FUJI_COLOR_SRGB;
                    req.wb_mode = SONY2FUJI_WB_CAMERA;
                    req.brightness = 1.0f; req.contrast = 1.0f; req.saturation = 1.0f; req.lut_strength = 1.0f;
                    req.intent = SONY2FUJI_INTENT_PREVIEW;
                    req.preview_long_edge = 32;
                    req.size_mode = SONY2FUJI_SIZE_NATIVE;
                    req.output_target = SONY2FUJI_TARGET_BUFFER;
                    req.output_format = SONY2FUJI_OUTPUT_RGBA8;
                    BufferGuard bg;
                    const auto st = sony2fuji_process(sg.s, &req, &bg.buf);
                    std::lock_guard<std::mutex> lk(mu);
                    statuses.push_back(static_cast<int>(st));
                }
            });
        }
        for (auto& w : workers) w.join();
    } else {
        std::vector<std::string> inputs = args.paths;
        if (inputs.empty() && !args.input.empty()) inputs.push_back(args.input);
        std::vector<std::thread> workers;
        statuses.resize(inputs.size(), -1);
        widths.resize(inputs.size(), 0);
        heights.resize(inputs.size(), 0);
        const bool requestNative =
            (args.hasLongEdge && args.longEdge == 0) ||
            (args.intent == "final" && args.longEdge == 0);
        const uint32_t edge = requestNative ? 0u : (args.longEdge > 0 ? args.longEdge : 512u);
        const sony2fuji_intent intent =
            (requestNative || args.intent == "final")
                ? SONY2FUJI_INTENT_FINAL
                : SONY2FUJI_INTENT_PREVIEW;
        const sony2fuji_size_mode sizeMode =
            requestNative ? SONY2FUJI_SIZE_NATIVE : SONY2FUJI_SIZE_FIT_LONG_EDGE;
        for (size_t idx = 0; idx < inputs.size(); ++idx) {
            workers.emplace_back([&, idx]() {
                SessionGuard sg;
                setGpu(sg.s, parseGpuMode(args.gpu));
                if (args.mode == "cancel_one" && idx == 0) {
                    sony2fuji_session_set_cancellation_callback(sg.s, cancelAlwaysCallback, nullptr);
                }
                sony2fuji_render_options_v1 opts{};
                opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
                opts.struct_size = sizeof(opts);
                opts.input_type = SONY2FUJI_INPUT_RAW;
                opts.input_path = inputs[idx].c_str();
                opts.intent = intent;
                opts.size_mode = sizeMode;
                opts.long_edge = edge;
                opts.preview_long_edge = requestNative ? args.previewEdge : edge;
                opts.output_target = SONY2FUJI_TARGET_BUFFER;
                opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
                BufferGuard bg;
                const auto st = sony2fuji_session_render(sg.s, &opts, nullptr, &bg.buf, nullptr);
                statuses[idx] = static_cast<int>(st);
                widths[idx] = bg.buf.width;
                heights[idx] = bg.buf.height;
                if (args.mode == "cancel_one") {
                    if (idx == 0 && st != SONY2FUJI_STATUS_CANCELLED) allOk = false;
                    if (idx != 0 && st != SONY2FUJI_STATUS_OK) allOk = false;
                } else if (st != SONY2FUJI_STATUS_OK) {
                    allOk = false;
                }
            });
        }
        for (auto& w : workers) w.join();
    }

    const double ms = elapsedMs(t0, Clock::now());
    stopMonitor.store(true, std::memory_order_relaxed);
    monitor.join();
    const uint32_t endThreads = getLiveThreadCount();

    return Json{
        {"ok", allOk},
        {"statuses", statuses},
        {"widths", widths},
        {"heights", heights},
        {"elapsed_ms", ms},
        {"base_threads", baseThreads},
        {"peak_live_threads", peakThreads.load()},
        {"end_threads", endThreads},
        {"max_rss_mib", getMaxRssMiB()},
    };
}

Json cmdSessionCycles(const CliArgs& args) {
    if (args.input.empty()) throw std::invalid_argument("--input required");
    const std::string editJson = args.editJsonFile.empty() ? args.editJson : readTextFile(args.editJsonFile);
    const char* jsonPtr = editJson.empty() ? nullptr : editJson.c_str();
    const sony2fuji_gpu_mode gpuMode = parseGpuMode(args.gpu);
    const uint32_t edge = args.longEdge > 0 ? args.longEdge : 1024u;
    const uint32_t nCycles = std::max(1u, args.cycles);

    auto runOneCycle = [&](uint32_t idx, bool isWarmup) -> Json {
        const auto t0 = Clock::now();
        sony2fuji_status st = SONY2FUJI_STATUS_OK;
        std::string backend = "unknown";
        uint32_t w = 0, h = 0;
        {
            SessionGuard sg;
            setGpu(sg.s, gpuMode);
            sony2fuji_render_options_v1 opts{};
            opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            opts.struct_size = sizeof(opts);
            opts.input_type = SONY2FUJI_INPUT_RAW;
            opts.input_path = args.input.c_str();
            opts.intent = SONY2FUJI_INTENT_PREVIEW;
            opts.size_mode = SONY2FUJI_SIZE_FIT_LONG_EDGE;
            opts.long_edge = edge;
            opts.preview_long_edge = edge;
            opts.output_target = SONY2FUJI_TARGET_BUFFER;
            opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
            BufferGuard bg;
            st = sony2fuji_session_render(sg.s, &opts, jsonPtr, &bg.buf, nullptr);
            backend = backendName(sony2fuji_session_get_last_backend(sg.s));
            w = bg.buf.width;
            h = bg.buf.height;
        } // sg and bg destroyed here before sampling post-destroy memory
        const double dt = elapsedMs(t0, Clock::now());
        return Json{
            {"cycle", idx},
            {"warmup", isWarmup},
            {"status", static_cast<int>(st)},
            {"backend", backend},
            {"width", w},
            {"height", h},
            {"elapsed_ms", dt},
            {"footprint_mib", getCurrentFootprintMiB()},
            {"max_rss_mib", getMaxRssMiB()},
        };
    };

    const Json warmup = runOneCycle(0, true);
    if (warmup.at("status").get<int>() != 0) {
        return Json{{"ok", false}, {"stage", "warmup"}, {"warmup", warmup}};
    }
    const double baseFootprint = warmup.at("footprint_mib").get<double>();
    const double baseMaxRss = warmup.at("max_rss_mib").get<double>();

    Json steps = Json::array();
    bool allOk = true;
    double finalFootprint = baseFootprint;
    double finalMaxRss = baseMaxRss;
    for (uint32_t c = 0; c < nCycles; ++c) {
        Json s = runOneCycle(c, false);
        if (s.at("status").get<int>() != 0) allOk = false;
        finalFootprint = s.at("footprint_mib").get<double>();
        finalMaxRss = s.at("max_rss_mib").get<double>();
        steps.push_back(std::move(s));
    }

    return Json{
        {"ok", allOk},
        {"cycles", nCycles},
        {"baseline_footprint_mib", baseFootprint},
        {"final_footprint_mib", finalFootprint},
        {"footprint_delta_mib", finalFootprint - baseFootprint},
        {"baseline_max_rss_mib", baseMaxRss},
        {"final_max_rss_mib", finalMaxRss},
        {"max_rss_delta_mib", finalMaxRss - baseMaxRss},
        {"warmup", warmup},
        {"steps", steps},
    };
}

// Self-contained RFB1 TLV wire encoder matching the public M4 F17 binary-params
// wire format (no private lutools/src/ headers included).
class Rfb1FrameBuilder {
public:
    static constexpr uint16_t kWireVersion = 1u;
    static constexpr uint16_t kOpFullSnapshot = 0u;
    static constexpr uint16_t kOpIncrementalPatch = 1u;
    static constexpr uint16_t kModeHdrBit = 0x0004u;

    static constexpr uint8_t kTypeBool = 0u;
    static constexpr uint8_t kTypeU32 = 1u;
    static constexpr uint8_t kTypeF32 = 3u;

    static constexpr uint16_t kTagSchemaVersion = 0x0001u;
    static constexpr uint16_t kTagProcessingVersion = 0x0002u;
    static constexpr uint16_t kTagExposureEv = 0x0200u;
    static constexpr uint16_t kTagExposureMode = 0x0201u;
    static constexpr uint16_t kTagContrast = 0x0203u;
    static constexpr uint16_t kTagHighlights = 0x0204u;
    static constexpr uint16_t kTagShadows = 0x0205u;
    static constexpr uint16_t kTagSaturation = 0x0303u;
    static constexpr uint16_t kTagHdrProcessingVersion = 0x0700u;

    Rfb1FrameBuilder(uint16_t op, bool isHdr) : op_(op), isHdr_(isHdr) {}

    void addRawRecord(uint16_t tag, uint8_t valueType, uint8_t flags, const void* data, uint32_t len) {
        appendU16(payload_, tag);
        payload_.push_back(valueType);
        payload_.push_back(flags);
        appendU32(payload_, len);
        if (len > 0 && data != nullptr) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            payload_.insert(payload_.end(), bytes, bytes + len);
        }
        ++recordCount_;
    }

    void addU32(uint16_t tag, uint32_t value) {
        uint8_t buf[4];
        buf[0] = static_cast<uint8_t>(value & 0xFFu);
        buf[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
        buf[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
        buf[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        addRawRecord(tag, kTypeU32, 0u, buf, 4u);
    }

    void addF32(uint16_t tag, float value) {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        uint8_t buf[4];
        buf[0] = static_cast<uint8_t>(bits & 0xFFu);
        buf[1] = static_cast<uint8_t>((bits >> 8) & 0xFFu);
        buf[2] = static_cast<uint8_t>((bits >> 16) & 0xFFu);
        buf[3] = static_cast<uint8_t>((bits >> 24) & 0xFFu);
        addRawRecord(tag, kTypeF32, 0u, buf, 4u);
    }

    std::vector<uint8_t> build() const {
        std::vector<uint8_t> out;
        out.reserve(16u + payload_.size());
        out.push_back('R');
        out.push_back('F');
        out.push_back('B');
        out.push_back('1');
        appendU16(out, kWireVersion);
        const uint16_t modeFlags = static_cast<uint16_t>(op_ | (isHdr_ ? kModeHdrBit : 0u));
        appendU16(out, modeFlags);
        appendU32(out, recordCount_);
        appendU32(out, static_cast<uint32_t>(payload_.size()));
        out.insert(out.end(), payload_.begin(), payload_.end());
        return out;
    }

private:
    static void appendU16(std::vector<uint8_t>& dst, uint16_t v) {
        dst.push_back(static_cast<uint8_t>(v & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    }

    static void appendU32(std::vector<uint8_t>& dst, uint32_t v) {
        dst.push_back(static_cast<uint8_t>(v & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        dst.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    }

    uint16_t op_ = 0u;
    bool isHdr_ = false;
    uint32_t recordCount_ = 0u;
    std::vector<uint8_t> payload_;
};

std::vector<uint8_t> makeSyntheticSdrPixels(uint32_t w, uint32_t h) {
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4u, 255u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
            pixels[off + 0] = static_cast<uint8_t>(32u + (x * 6u) % 192u);
            pixels[off + 1] = static_cast<uint8_t>(40u + (y * 7u) % 192u);
            pixels[off + 2] = static_cast<uint8_t>(64u + ((x + y) * 3u) % 160u);
            pixels[off + 3] = 255u;
        }
    }
    return pixels;
}

sony2fuji_render_options_v1 makeSyntheticSdrOpts(const std::vector<uint8_t>& pixels, uint32_t w, uint32_t h) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
    opts.input_path = "synth.png";
    opts.input_pixels = pixels.data();
    opts.input_width = w;
    opts.input_height = h;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGBA8;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.input_is_linear = 0;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    return opts;
}

int maxAbsDiffBuffers(const sony2fuji_buffer& a, const sony2fuji_buffer& b) {
    if (!a.data || !b.data || a.size_bytes == 0 || a.size_bytes != b.size_bytes ||
        a.width != b.width || a.height != b.height) {
        return 255;
    }
    const auto* pa = static_cast<const uint8_t*>(a.data);
    const auto* pb = static_cast<const uint8_t*>(b.data);
    int maxDiff = 0;
    for (size_t i = 0; i < a.size_bytes; ++i) {
        const int d = std::abs(static_cast<int>(pa[i]) - static_cast<int>(pb[i]));
        if (d > maxDiff) maxDiff = d;
    }
    return maxDiff;
}

struct SyntheticHdrSourcePair {
    std::vector<float> hdr;
    std::vector<float> sdr;
    sony2fuji_hdr_image_pair_v1 pair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();

    explicit SyntheticHdrSourcePair(uint32_t w = 32, uint32_t h = 24) {
        hdr.resize(static_cast<size_t>(w) * h * 3u);
        sdr.resize(static_cast<size_t>(w) * h * 3u);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                const float r = 0.08f + 0.04f * static_cast<float>(x % 8u);
                const float g = 0.12f + 0.03f * static_cast<float>(y % 8u);
                const float b = 0.16f + 0.02f * static_cast<float>((x + y) % 8u);
                hdr[idx + 0] = r * 2.5f;
                hdr[idx + 1] = g * 2.0f;
                hdr[idx + 2] = b * 1.5f;
                sdr[idx + 0] = r;
                sdr[idx + 1] = g;
                sdr[idx + 2] = b;
            }
        }
        for (auto* buffer : {&pair.hdr, &pair.sdr}) {
            *buffer = initHdrStruct<sony2fuji_hdr_buffer_v1>();
            buffer->width = w;
            buffer->height = h;
            buffer->stride_bytes = static_cast<uint64_t>(w) * 3u * sizeof(float);
            buffer->size_bytes = hdr.size() * sizeof(float);
            buffer->pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
            buffer->color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
            buffer->headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
        }
        pair.hdr.content_headroom = 4.0f;
        pair.sdr.content_headroom = 1.0f;
        pair.hdr.data = hdr.data();
        pair.sdr.data = sdr.data();
        pair.native_width = w;
        pair.native_height = h;
        pair.orientation_applied = 1;
        pair.source_intent = SONY2FUJI_INTENT_FINAL;
        pair.render_intent = SONY2FUJI_INTENT_FINAL;
        pair.decode_revision = 101;
        pair.source_headroom = 4.0f;
        pair.source_headroom_kind = SONY2FUJI_HDR_HEADROOM_MEASURED;
    }
};

Json cmdBinaryParams() {
    constexpr uint32_t kW = 32;
    constexpr uint32_t kH = 24;
    const auto pixels = makeSyntheticSdrPixels(kW, kH);
    const auto opts = makeSyntheticSdrOpts(pixels, kW, kH);

    auto makeSdrJson = [](float ev, float contrast, float highlights, float shadows, float saturation) {
        return Json{
            {"schema_version", 20},
            {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
            {"edits", {
                {"exposure", {{"mode", "preview"}, {"ev", ev}}},
                {"tone", {
                    {"contrast", contrast},
                    {"saturation", saturation},
                    {"highlights", highlights},
                    {"shadows", shadows},
                }},
            }},
        }.dump();
    };

    SessionGuard sgBin;
    SessionGuard sgJson;
    setGpu(sgBin.s, SONY2FUJI_GPU_OFF);
    setGpu(sgJson.s, SONY2FUJI_GPU_OFF);

    // 1. FullSnapshot RFB1 commit + render_committed vs JSON sony2fuji_session_render parity.
    Rfb1FrameBuilder snapFb(Rfb1FrameBuilder::kOpFullSnapshot, false);
    snapFb.addU32(Rfb1FrameBuilder::kTagSchemaVersion, 20u);
    snapFb.addU32(Rfb1FrameBuilder::kTagProcessingVersion, 3u);
    snapFb.addF32(Rfb1FrameBuilder::kTagExposureEv, 0.25f);
    snapFb.addU32(Rfb1FrameBuilder::kTagExposureMode, 1u);
    snapFb.addF32(Rfb1FrameBuilder::kTagContrast, 1.12f);
    snapFb.addF32(Rfb1FrameBuilder::kTagHighlights, -0.20f);
    snapFb.addF32(Rfb1FrameBuilder::kTagShadows, 0.18f);
    snapFb.addF32(Rfb1FrameBuilder::kTagSaturation, 1.08f);
    const auto snapFrame = snapFb.build();

    const auto stSnapApply = sony2fuji_apply_params_binary(sgBin.s, snapFrame.data(), snapFrame.size());
    if (stSnapApply != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stSnapApply)}, {"reason", "snapshot_apply_failed"}};
    }

    BufferGuard binSnapBuf, jsonSnapBuf;
    const auto stBinSnap = sony2fuji_session_render_committed(sgBin.s, &opts, &binSnapBuf.buf, nullptr);
    const std::string snapJson = makeSdrJson(0.25f, 1.12f, -0.20f, 0.18f, 1.08f);
    const auto stJsonSnap = sony2fuji_session_render(sgJson.s, &opts, snapJson.c_str(), &jsonSnapBuf.buf, nullptr);
    if (stBinSnap != SONY2FUJI_STATUS_OK || stJsonSnap != SONY2FUJI_STATUS_OK) {
        return Json{
            {"ok", false}, {"supported", true},
            {"status", static_cast<int>(stBinSnap != SONY2FUJI_STATUS_OK ? stBinSnap : stJsonSnap)},
            {"reason", "snapshot_render_failed"},
        };
    }
    const int snapshotMaxDiff = maxAbsDiffBuffers(binSnapBuf.buf, jsonSnapBuf.buf);
    const uint64_t snapHash = fnv1a64(binSnapBuf.buf.data, binSnapBuf.buf.size_bytes);

    // 2. IncrementalPatch RFB1 updating EV + contrast while preserving highlights/shadows/saturation.
    Rfb1FrameBuilder patchFb(Rfb1FrameBuilder::kOpIncrementalPatch, false);
    patchFb.addF32(Rfb1FrameBuilder::kTagExposureEv, 0.60f);
    patchFb.addF32(Rfb1FrameBuilder::kTagContrast, 1.24f);
    const auto patchFrame = patchFb.build();

    const auto stPatchApply = sony2fuji_apply_params_binary(sgBin.s, patchFrame.data(), patchFrame.size());
    if (stPatchApply != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stPatchApply)}, {"reason", "patch_apply_failed"}};
    }

    BufferGuard binPatchBuf, jsonPatchBuf;
    const auto stBinPatch = sony2fuji_session_render_committed(sgBin.s, &opts, &binPatchBuf.buf, nullptr);
    const std::string patchJson = makeSdrJson(0.60f, 1.24f, -0.20f, 0.18f, 1.08f);
    const auto stJsonPatch = sony2fuji_session_render(sgJson.s, &opts, patchJson.c_str(), &jsonPatchBuf.buf, nullptr);
    if (stBinPatch != SONY2FUJI_STATUS_OK || stJsonPatch != SONY2FUJI_STATUS_OK) {
        return Json{
            {"ok", false}, {"supported", true},
            {"status", static_cast<int>(stBinPatch != SONY2FUJI_STATUS_OK ? stBinPatch : stJsonPatch)},
            {"reason", "patch_render_failed"},
        };
    }
    const int patchMaxDiff = maxAbsDiffBuffers(binPatchBuf.buf, jsonPatchBuf.buf);
    const uint64_t patchHash = fnv1a64(binPatchBuf.buf.data, binPatchBuf.buf.size_bytes);
    const bool patchChangedPixels = (patchHash != snapHash);

    // 3. Atomic transactional rollback on truncated, unknown-tag, NaN, and bad-magic frames.
    auto truncatedFrame = patchFrame;
    truncatedFrame.pop_back();

    Rfb1FrameBuilder unknownTagFb(Rfb1FrameBuilder::kOpIncrementalPatch, false);
    unknownTagFb.addF32(0x7FFFu, 1.0f);
    const auto unknownTagFrame = unknownTagFb.build();

    Rfb1FrameBuilder nanFb(Rfb1FrameBuilder::kOpIncrementalPatch, false);
    nanFb.addF32(Rfb1FrameBuilder::kTagExposureEv, std::numeric_limits<float>::quiet_NaN());
    const auto nanFrame = nanFb.build();

    auto badMagicFrame = patchFrame;
    badMagicFrame[3] = '2';

    const auto stTrunc = sony2fuji_apply_params_binary(sgBin.s, truncatedFrame.data(), truncatedFrame.size());
    const auto stUnknown = sony2fuji_apply_params_binary(sgBin.s, unknownTagFrame.data(), unknownTagFrame.size());
    const auto stNan = sony2fuji_apply_params_binary(sgBin.s, nanFrame.data(), nanFrame.size());
    const auto stBadMagic = sony2fuji_apply_params_binary(sgBin.s, badMagicFrame.data(), badMagicFrame.size());
    const bool invalidRejected =
        stTrunc == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        stUnknown == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        stNan == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        stBadMagic == SONY2FUJI_STATUS_INVALID_ARGUMENT;

    BufferGuard postRollbackBuf;
    const auto stPostRollback = sony2fuji_session_render_committed(sgBin.s, &opts, &postRollbackBuf.buf, nullptr);
    const int rollbackMaxDiff = (stPostRollback == SONY2FUJI_STATUS_OK)
        ? maxAbsDiffBuffers(binPatchBuf.buf, postRollbackBuf.buf)
        : 255;

    // 4. Binary apply latency benchmark (120 incremental EV/contrast frames).
    constexpr int kFrames = 120;
    std::vector<std::vector<uint8_t>> dragFrames;
    dragFrames.reserve(4);
    constexpr float kEvs[4] = {0.10f, 0.25f, 0.40f, 0.55f};
    constexpr float kContrasts[4] = {1.05f, 1.10f, 1.15f, 1.20f};
    for (int j = 0; j < 4; ++j) {
        Rfb1FrameBuilder fb(Rfb1FrameBuilder::kOpIncrementalPatch, false);
        fb.addF32(Rfb1FrameBuilder::kTagExposureEv, kEvs[j]);
        fb.addF32(Rfb1FrameBuilder::kTagContrast, kContrasts[j]);
        dragFrames.push_back(fb.build());
    }
    if (sony2fuji_apply_params_binary(sgBin.s, dragFrames[0].data(), dragFrames[0].size()) != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"supported", true}, {"status", 1}, {"reason", "bench_warmup_failed"}};
    }

    std::vector<double> samplesMs;
    samplesMs.reserve(kFrames);
    const auto tTotal0 = Clock::now();
    for (int i = 0; i < kFrames; ++i) {
        const auto& frame = dragFrames[static_cast<size_t>(i & 3)];
        const auto t0 = Clock::now();
        const auto st = sony2fuji_apply_params_binary(sgBin.s, frame.data(), frame.size());
        const double dt = elapsedMs(t0, Clock::now());
        if (st != SONY2FUJI_STATUS_OK) {
            return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(st)}, {"frame", i}, {"reason", "bench_apply_failed"}};
        }
        samplesMs.push_back(dt);
    }
    const double totalMs = elapsedMs(tTotal0, Clock::now());
    const double perFrameMs = totalMs / static_cast<double>(kFrames);
    const Json latencyStats = statsFromSamples(samplesMs);

    const int maxDiff = std::max(snapshotMaxDiff, patchMaxDiff);
    const bool allOk =
        snapshotMaxDiff == 0 &&
        patchMaxDiff == 0 &&
        patchChangedPixels &&
        invalidRejected &&
        stPostRollback == SONY2FUJI_STATUS_OK &&
        rollbackMaxDiff == 0;

    return Json{
        {"ok", allOk},
        {"supported", true},
        {"status", allOk ? 0 : 1},
        {"max_diff", maxDiff},
        {"snapshot_max_diff", snapshotMaxDiff},
        {"patch_max_diff", patchMaxDiff},
        {"patch_changed_pixels", patchChangedPixels},
        {"invalid_rejected", invalidRejected},
        {"invalid_statuses", {
            static_cast<int>(stTrunc),
            static_cast<int>(stUnknown),
            static_cast<int>(stNan),
            static_cast<int>(stBadMagic),
        }},
        {"rollback_max_diff", rollbackMaxDiff},
        {"frames", kFrames},
        {"total_ms", totalMs},
        {"per_frame_ms", perFrameMs},
        {"median_ms", latencyStats["median_ms"]},
        {"p95_ms", latencyStats["p95_ms"]},
        {"max_ms", latencyStats["max_ms"]},
    };
}

Json cmdUnifiedSession() {
    constexpr uint32_t kW = 32;
    constexpr uint32_t kH = 24;
    const auto sdrPixels = makeSyntheticSdrPixels(kW, kH);
    const auto sdrOpts = makeSyntheticSdrOpts(sdrPixels, kW, kH);
    SyntheticHdrSourcePair hdrSrc(kW, kH);

    auto hdrOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
    hdrOpts.intent = SONY2FUJI_INTENT_FINAL;

    const std::string sdrJson = Json{
        {"schema_version", 20},
        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
        {"edits", {
            {"exposure", {{"mode", "preview"}, {"ev", 0.25}}},
            {"tone", {{"contrast", 1.10}}},
        }},
    }.dump();

    const std::string hdrJson = Json{
        {"schema_version", 19},
        {"processing", {{"family", "rawlab_hdr"}, {"version", 10}, {"quality", "standard"}}},
        {"edits", {
            {"exposure", {{"ev", 0.35}}},
            {"tone", {{"contrast", 1.15}}},
        }},
    }.dump();

    // Single unified sony2fuji_session* handle exercised across SDR -> HDR -> SDR.
    SessionGuard sg;
    setGpu(sg.s, SONY2FUJI_GPU_AUTO);

    // Phase 1: Commit SDR RFB1 snapshot and render SDR on the session.
    Rfb1FrameBuilder sdrFb(Rfb1FrameBuilder::kOpFullSnapshot, false);
    sdrFb.addU32(Rfb1FrameBuilder::kTagSchemaVersion, 20u);
    sdrFb.addU32(Rfb1FrameBuilder::kTagProcessingVersion, 3u);
    sdrFb.addF32(Rfb1FrameBuilder::kTagExposureEv, 0.25f);
    sdrFb.addU32(Rfb1FrameBuilder::kTagExposureMode, 1u);
    sdrFb.addF32(Rfb1FrameBuilder::kTagContrast, 1.10f);
    const auto sdrFrame = sdrFb.build();

    const auto stSdrApply = sony2fuji_apply_params_binary(sg.s, sdrFrame.data(), sdrFrame.size());
    if (stSdrApply != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stSdrApply)}, {"reason", "sdr_apply_failed"}};
    }

    BufferGuard sdrBefore;
    const auto stSdr1 = sony2fuji_session_render_committed(sg.s, &sdrOpts, &sdrBefore.buf, nullptr);
    if (stSdr1 != SONY2FUJI_STATUS_OK || sdrBefore.buf.size_bytes == 0) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stSdr1)}, {"reason", "sdr_render_1_failed"}};
    }

    // Mode isolation: SDR-committed session must reject sony2fuji_hdr_render_committed with NOT_HDR.
    HdrPairGuard hdrReject;
    auto diagIsoHdr = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    const auto stIsoHdr = sony2fuji_hdr_render_committed(sg.s, &hdrSrc.pair, &hdrOpts, &hdrReject.pair, &diagIsoHdr);
    const bool sdrBlocksHdrCommitted =
        stIsoHdr == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
        diagIsoHdr.reason == SONY2FUJI_HDR_REASON_NOT_HDR;

    // Phase 2: Switch SAME session handle to HDR via render_json + RFB1 HDR render_committed.
    HdrPairGuard hdrJsonOut;
    auto diagHdrJson = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    const auto stHdrJson = sony2fuji_hdr_render_json(
        sg.s, &hdrSrc.pair, &hdrOpts, hdrJson.c_str(), &hdrJsonOut.pair, &diagHdrJson);
    if (stHdrJson != SONY2FUJI_STATUS_OK || hdrJsonOut.pair.hdr.size_bytes == 0) {
        return Json{
            {"ok", false}, {"supported", true},
            {"status", static_cast<int>(stHdrJson)},
            {"hdr_reason", diagHdrJson.reason},
            {"reason", "hdr_render_json_failed"},
        };
    }

    Rfb1FrameBuilder hdrFb(Rfb1FrameBuilder::kOpFullSnapshot, true);
    hdrFb.addU32(Rfb1FrameBuilder::kTagSchemaVersion, 19u);
    hdrFb.addU32(Rfb1FrameBuilder::kTagHdrProcessingVersion, 10u);
    hdrFb.addF32(Rfb1FrameBuilder::kTagExposureEv, 0.35f);
    hdrFb.addF32(Rfb1FrameBuilder::kTagContrast, 1.15f);
    const auto hdrFrame = hdrFb.build();

    const auto stHdrApply = sony2fuji_apply_params_binary(sg.s, hdrFrame.data(), hdrFrame.size());
    if (stHdrApply != SONY2FUJI_STATUS_OK) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stHdrApply)}, {"reason", "hdr_apply_failed"}};
    }

    HdrPairGuard hdrBinOut;
    auto diagHdrBin = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    const auto stHdrBin = sony2fuji_hdr_render_committed(
        sg.s, &hdrSrc.pair, &hdrOpts, &hdrBinOut.pair, &diagHdrBin);
    if (stHdrBin != SONY2FUJI_STATUS_OK || hdrBinOut.pair.hdr.size_bytes == 0) {
        return Json{
            {"ok", false}, {"supported", true},
            {"status", static_cast<int>(stHdrBin)},
            {"hdr_reason", diagHdrBin.reason},
            {"reason", "hdr_render_committed_failed"},
        };
    }
    const bool hdrBinaryParityOk =
        hdrBinOut.pair.hdr.data != nullptr &&
        hdrJsonOut.pair.hdr.data != nullptr &&
        hdrBinOut.pair.sdr.data != nullptr &&
        hdrJsonOut.pair.sdr.data != nullptr &&
        hdrBinOut.pair.hdr.size_bytes > 0 &&
        hdrBinOut.pair.sdr.size_bytes > 0 &&
        hdrBinOut.pair.hdr.size_bytes == hdrJsonOut.pair.hdr.size_bytes &&
        hdrBinOut.pair.sdr.size_bytes == hdrJsonOut.pair.sdr.size_bytes &&
        std::memcmp(hdrBinOut.pair.hdr.data, hdrJsonOut.pair.hdr.data, hdrBinOut.pair.hdr.size_bytes) == 0 &&
        std::memcmp(hdrBinOut.pair.sdr.data, hdrJsonOut.pair.sdr.data, hdrBinOut.pair.sdr.size_bytes) == 0;

    // Mode isolation: HDR-committed session must reject sony2fuji_session_render_committed.
    BufferGuard sdrReject;
    const auto stIsoSdr = sony2fuji_session_render_committed(sg.s, &sdrOpts, &sdrReject.buf, nullptr);
    const bool hdrBlocksSdrCommitted = (stIsoSdr == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    // Phase 3: Switch SAME session handle back to SDR via sony2fuji_session_render and confirm parity.
    BufferGuard sdrAfter;
    const auto stSdr2 = sony2fuji_session_render(sg.s, &sdrOpts, sdrJson.c_str(), &sdrAfter.buf, nullptr);
    if (stSdr2 != SONY2FUJI_STATUS_OK || sdrAfter.buf.size_bytes == 0) {
        return Json{{"ok", false}, {"supported", true}, {"status", static_cast<int>(stSdr2)}, {"reason", "sdr_render_2_failed"}};
    }
    const int sdrRoundtripMaxDiff = maxAbsDiffBuffers(sdrBefore.buf, sdrAfter.buf);

    const bool allOk =
        sdrBlocksHdrCommitted &&
        hdrBinaryParityOk &&
        hdrBlocksSdrCommitted &&
        sdrRoundtripMaxDiff == 0;

    return Json{
        {"ok", allOk},
        {"supported", true},
        {"status", allOk ? 0 : 1},
        {"sdr_blocks_hdr_committed_not_hdr", sdrBlocksHdrCommitted},
        {"hdr_blocks_sdr_committed", hdrBlocksSdrCommitted},
        {"hdr_binary_parity_ok", hdrBinaryParityOk},
        {"sdr_roundtrip_max_diff", sdrRoundtripMaxDiff},
        {"sdr_before_fnv1a64", fnv1a64(sdrBefore.buf.data, sdrBefore.buf.size_bytes)},
        {"sdr_after_fnv1a64", fnv1a64(sdrAfter.buf.data, sdrAfter.buf.size_bytes)},
        {"hdr_fnv1a64", fnv1a64(hdrBinOut.pair.hdr.data, hdrBinOut.pair.hdr.size_bytes)},
    };
}

} // namespace

int main(int argc, char** argv) {
    try {
        const CliArgs args = parseCliArgs(argc, argv);
        Json out;
        if (args.cmd == "--help" || args.cmd == "help") out = cmdHelp();
        else if (args.cmd == "capabilities") out = cmdCapabilities();
        else if (args.cmd == "gpu-default") out = cmdGpuDefault(args);
        else if (args.cmd == "render-sdr") out = cmdRenderSdr(args);
        else if (args.cmd == "drag-loop") out = cmdDragLoop(args);
        else if (args.cmd == "analyze-image") out = cmdAnalyzeImage(args);
        else if (args.cmd == "diagnose-image") out = cmdDiagnoseImage(args);
        else if (args.cmd == "tone-curve") out = cmdToneCurve(args);
        else if (args.cmd == "inspect-lut") out = cmdInspectLut(args);
        else if (args.cmd == "hdr-probe") out = cmdHdrProbe(args);
        else if (args.cmd == "hdr-display") out = cmdHdrDisplay(args);
        else if (args.cmd == "hdr-render") out = cmdHdrRender(args);
        else if (args.cmd == "pyramid") out = cmdPyramid(args);
        else if (args.cmd == "inspection") out = cmdInspection(args);
        else if (args.cmd == "ptpip") out = cmdPtpip();
        else if (args.cmd == "gui-store") out = cmdGuiStore(args);
        else if (args.cmd == "ai-probe") out = cmdAiProbe(args);
        else if (args.cmd == "wavelet-c5") out = cmdWaveletC5(args);
        else if (args.cmd == "concurrent-sessions") out = cmdConcurrentSessions(args);
        else if (args.cmd == "session-cycles") out = cmdSessionCycles(args);
        else if (args.cmd == "binary-params") out = cmdBinaryParams();
        else if (args.cmd == "unified-session") out = cmdUnifiedSession();
        else throw std::invalid_argument("Unknown cabi_probe subcommand: " + args.cmd);

        std::cout << out.dump(2) << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cout << Json{{"ok", false}, {"error", e.what()}}.dump(2) << '\n';
        return 1;
    }
}
