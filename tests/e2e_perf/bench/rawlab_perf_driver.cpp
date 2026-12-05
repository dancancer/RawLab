#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include <nlohmann/json.hpp>

#include <algorithm>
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
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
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

Json computeStats(const std::vector<double>& samples) {
    if (samples.empty()) {
        return Json{
            {"n", 0}, {"min_ms", 0.0}, {"median_ms", 0.0}, {"p95_ms", 0.0},
            {"max_ms", 0.0}, {"mean_ms", 0.0}, {"samples_ms", Json::array()}
        };
    }
    std::vector<double> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    const size_t n = sorted.size();
    const double median = (n % 2 == 1)
        ? sorted[n / 2]
        : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2]);
    const size_t p95Idx = std::min(n - 1, static_cast<size_t>(std::ceil(0.95 * static_cast<double>(n))) - 1);
    const double sum = std::accumulate(sorted.begin(), sorted.end(), 0.0);
    return Json{
        {"n", n},
        {"min_ms", sorted.front()},
        {"median_ms", median},
        {"p95_ms", sorted[p95Idx]},
        {"max_ms", sorted.back()},
        {"mean_ms", sum / static_cast<double>(n)},
        {"samples_ms", samples}
    };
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
    throw std::invalid_argument("Invalid --gpu mode: " + s);
}

uint64_t checksumBuffer(const sony2fuji_buffer& buf) {
    if (!buf.data || buf.size_bytes == 0) return 0;
    const auto* ptr = static_cast<const uint8_t*>(buf.data);
    uint64_t h = 14695981039346656037ULL;
    const size_t step = std::max<size_t>(1, buf.size_bytes / 4096);
    for (size_t i = 0; i < buf.size_bytes; i += step) {
        h = (h ^ ptr[i]) * 1099511628211ULL;
    }
    return h;
}

template <typename T>
T initHdrStruct() {
    T v{};
    v.version = SONY2FUJI_HDR_VERSION;
    v.struct_size = sizeof(T);
    return v;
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

void setGpu(sony2fuji_session* s, sony2fuji_gpu_mode mode) {
    sony2fuji_gpu_config cfg{};
    cfg.version = SONY2FUJI_GPU_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.mode = mode;
    if (sony2fuji_session_set_gpu_config(s, &cfg) != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error("sony2fuji_session_set_gpu_config failed");
    }
}

void setLensDbIfExists(sony2fuji_session* s, const std::string& repoRoot) {
    if (repoRoot.empty()) return;
    const fs::path p = fs::path(repoRoot) / "lutools/third_party/lensfun/version_1";
    if (fs::exists(p)) {
        sony2fuji_session_set_lens_database(s, p.string().c_str());
    }
}

std::string buildSdrJson(
    const std::string& inputPath,
    bool isRaster,
    const std::string& x3fModeStr,
    const std::string& lutPath,
    float exposureEv,
    float temperatureKelvin,
    float highlights,
    float shadows,
    float clarity,
    float dehaze,
    int chromaMode,
    bool waveletEnabled,
    const Json& customCurve,
    const std::string& outputFormatStr = "jpeg",
    uint32_t jpegQuality = 95
) {
    Json root;
    root["schema_version"] = 17;
    root["processing"] = {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}};
    if (!isRaster && !x3fModeStr.empty()) {
        root["x3f_mode"] = x3fModeStr;
    }
    root["input"] = {
        {"path", inputPath},
        {"type", isRaster ? "raster" : "raw"}
    };
    Json edits;
    edits["exposure"] = {
        {"mode", isRaster ? "sensor" : "preview"},
        {"ev", exposureEv},
        {"brightness", 1.0}
    };
    if (isRaster) {
        edits["white_balance"] = {{"mode", "none"}};
    } else {
        edits["white_balance"] = {
            {"mode", "temperature"},
            {"temperature_kelvin", temperatureKelvin},
            {"tint", 0.0}
        };
    }
    if (!lutPath.empty()) {
        edits["look"] = {{"path", lutPath}, {"strength", 1.0}};
    } else {
        edits["look"] = {{"path", nullptr}, {"strength", 1.0}};
    }
    Json tone = {
        {"contrast", 1.08},
        {"saturation", 1.05},
        {"highlights", highlights},
        {"shadows", shadows},
        {"s_curve", 0.0},
        {"black_point", 0.0},
        {"white_point", 0.0}
    };
    if (!customCurve.is_null()) {
        tone["curve"] = customCurve;
    }
    edits["tone"] = tone;
    if (clarity != 0.0f || dehaze != 0.0f) {
        edits["effects"] = {{"clarity", clarity}, {"dehaze", dehaze}};
    }
    if (chromaMode > 0 || waveletEnabled) {
        Json denoise;
        denoise["raw_level"] = 0;
        denoise["chroma_mode"] = chromaMode;
        if (waveletEnabled) {
            denoise["wavelet"] = {{"enabled", true}, {"luma", 35.0}, {"chroma", 46.0}, {"coarse", 50.0}};
        }
        edits["denoise"] = denoise;
    }
    root["edits"] = edits;
    root["output"] = {
        {"path", "out.jpg"},
        {"format", outputFormatStr},
        {"jpeg_quality", jpegQuality}
    };
    return root.dump();
}

std::string detectX3fMode(const std::string& path, bool isRaster) {
    if (isRaster) return "";
    sony2fuji_x3f_mode mode = SONY2FUJI_X3F_LEGACY;
    if (sony2fuji_x3f_default_mode(path.c_str(), &mode) == SONY2FUJI_STATUS_OK &&
        sony2fuji_is_normal_x3f(path.c_str(), mode)) {
        return mode == SONY2FUJI_X3F_NORMAL ? "normal-v1" : "legacy";
    }
    return "";
}

struct Args {
    std::string scenario;
    std::string repoRoot;
    std::string gpu = "auto";
    std::string mode = "baseline";
    std::string outDir;
    std::string jsonOut;
    std::string intent = "preview";
    std::string lut;
    std::string modelDir;
    std::string aiCacheDir;
    std::string format = "jpeg";
    uint32_t longEdge = 2048;
    int repeats = -1;
    bool isRaster = false;
    std::vector<std::string> inputs;
};

Args parseArgs(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + k);
            return argv[++i];
        };
        if (k == "--scenario") a.scenario = next();
        else if (k == "--repo-root") a.repoRoot = next();
        else if (k == "--gpu") a.gpu = next();
        else if (k == "--mode") a.mode = next();
        else if (k == "--out-dir") a.outDir = next();
        else if (k == "--json-out") a.jsonOut = next();
        else if (k == "--intent") a.intent = next();
        else if (k == "--lut") a.lut = next();
        else if (k == "--model-dir") a.modelDir = next();
        else if (k == "--ai-cache-dir") a.aiCacheDir = next();
        else if (k == "--format") a.format = next();
        else if (k == "--long-edge") a.longEdge = static_cast<uint32_t>(std::stoul(next()));
        else if (k == "--repeats") a.repeats = std::stoi(next());
        else if (k == "--raster") a.isRaster = true;
        else if (k == "--input") a.inputs.push_back(next());
        else throw std::invalid_argument("Unknown flag: " + k);
    }
    if (a.scenario.empty()) throw std::invalid_argument("--scenario is required");
    if (a.mode != "baseline" && a.mode != "strict") {
        throw std::invalid_argument("Invalid --mode: " + a.mode + " (expected baseline or strict)");
    }
    return a;
}

Json runB1Cold(const Args& args) {
    if (args.inputs.empty()) throw std::invalid_argument("--input required for b1_cold");
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 5;
    const auto gpuMode = parseGpuMode(args.gpu);
    const std::string x3fMode = detectX3fMode(inputPath, args.isRaster);
    const std::string json = buildSdrJson(
        inputPath, args.isRaster, x3fMode, args.lut,
        0.15f, 6200.0f, -0.25f, 0.25f, 0.0f, 0.0f, 0, false, nullptr
    );

    sony2fuji_buffer rasterSrc{};
    if (args.isRaster) {
        if (sony2fuji_load_display_image(inputPath.c_str(), &rasterSrc) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_load_display_image failed for " + inputPath);
        }
    }

    std::vector<double> samples;
    std::string lastBackend;
    uint32_t outW = 0, outH = 0;
    uint64_t lastChecksum = 0;
    uint64_t totalDecodes = 0;

    for (int i = 0; i < repeats; ++i) {
        SessionGuard sg;
        setGpu(sg.s, gpuMode);
        setLensDbIfExists(sg.s, args.repoRoot);

        sony2fuji_render_options_v1 opts{};
        opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        opts.struct_size = sizeof(opts);
        opts.input_type = args.isRaster ? SONY2FUJI_INPUT_DISPLAY_BUFFER : SONY2FUJI_INPUT_RAW;
        opts.input_path = inputPath.c_str();
        if (args.isRaster) {
            opts.input_pixels = rasterSrc.data;
            opts.input_width = rasterSrc.width;
            opts.input_height = rasterSrc.height;
            opts.input_pixel_format = rasterSrc.pixel_format;
            opts.input_color_space = SONY2FUJI_COLOR_SRGB;
            opts.input_is_linear = 0;
        }
        opts.intent = (args.intent == "final") ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW;
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
        opts.preview_long_edge = (opts.intent == SONY2FUJI_INTENT_PREVIEW) ? args.longEdge : 0;
        opts.output_target = SONY2FUJI_TARGET_BUFFER;
        opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

        sony2fuji_buffer outBuf{};
        const auto t0 = Clock::now();
        const auto st = sony2fuji_session_render(sg.s, &opts, json.c_str(), &outBuf, nullptr);
        const auto t1 = Clock::now();
        if (st != SONY2FUJI_STATUS_OK) {
            const std::string msg = sony2fuji_session_get_gpu_error(sg.s);
            sony2fuji_release_buffer(&outBuf);
            if (args.isRaster) sony2fuji_release_buffer(&rasterSrc);
            throw std::runtime_error("b1_cold sony2fuji_session_render failed status=" +
                                     std::to_string(st) + " gpu_err=" + msg);
        }
        samples.push_back(elapsedMs(t0, t1));
        outW = outBuf.width;
        outH = outBuf.height;
        lastChecksum = checksumBuffer(outBuf);
        lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));
        totalDecodes += sony2fuji_session_get_raw_decode_count(sg.s);
        sony2fuji_release_buffer(&outBuf);
    }
    if (args.isRaster) sony2fuji_release_buffer(&rasterSrc);

    return Json{
        {"scenario", "b1_cold"},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"intent", args.intent},
        {"long_edge", args.longEdge},
        {"width", outW},
        {"height", outH},
        {"raw_decode_count_total", totalDecodes},
        {"checksum", lastChecksum},
        {"max_rss_mib", getMaxRssMiB()},
        {"stats", computeStats(samples)}
    };
}

Json runB2Drag(const Args& args) {
    if (args.inputs.empty()) throw std::invalid_argument("--input required for b2_drag");
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 30;
    const int warmup = 3;
    const auto gpuMode = parseGpuMode(args.gpu);
    const std::string x3fMode = detectX3fMode(inputPath, args.isRaster);

    SessionGuard sg;
    setGpu(sg.s, gpuMode);
    setLensDbIfExists(sg.s, args.repoRoot);

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = inputPath.c_str();
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.preview_long_edge = args.longEdge;
    opts.interactive_preview = 1;
    opts.viewport_preview = 1;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    sony2fuji_viewport_roi roi{};
    roi.struct_size = sizeof(roi);
    roi.enabled = 1;
    roi.max_output_long_edge = args.longEdge;
    if (args.scenario == "b2_roi_pan") {
        opts.interactive_preview = 0;
        opts.viewport_preview = 0;
        opts.viewport_roi = &roi;
    }

    auto makeJson = [&](int idx, int total) -> std::string {
        const float frac = total > 1 ? static_cast<float>(idx) / static_cast<float>(total - 1) : 0.0f;
        if (args.scenario == "b2_drag_tone") {
            return buildSdrJson(
                inputPath, false, x3fMode, args.lut,
                -0.5f + 1.0f * frac, 5000.0f + 2000.0f * frac,
                -0.30f, 0.35f, 0.0f, 0.0f, 0, false, nullptr
            );
        } else if (args.scenario == "b2_drag_atmo") {
            return buildSdrJson(
                inputPath, false, x3fMode, args.lut,
                0.15f, 6200.0f,
                -0.20f, 0.25f, -0.25f + 0.85f * frac, -0.15f + 0.65f * frac, 1, false, nullptr
            );
        } else if (args.scenario == "b2_drag_curve") {
            const double d = 0.08 * static_cast<double>(frac);
            Json curve = {
                {"mode", "custom"},
                {"points", Json::array({
                    Json::array({0.0, 0.0}),
                    Json::array({0.25, 0.18 + d}),
                    Json::array({0.75, 0.82 - d}),
                    Json::array({1.0, 1.0})
                })}
            };
            return buildSdrJson(
                inputPath, false, x3fMode, args.lut,
                0.10f, 6200.0f,
                -0.20f, 0.20f, 0.0f, 0.0f, 0, true, curve
            );
        } else { // b2_roi_pan
            roi.norm_x0 = 0.10 + 0.45 * static_cast<double>(frac);
            roi.norm_y0 = 0.10 + 0.35 * static_cast<double>(frac);
            roi.norm_x1 = roi.norm_x0 + 0.25;
            roi.norm_y1 = roi.norm_y0 + 0.25;
            return buildSdrJson(
                inputPath, false, x3fMode, args.lut,
                0.15f, 6200.0f,
                -0.20f, 0.25f, 0.0f, 0.0f, 0, false, nullptr
            );
        }
    };

    for (int i = 0; i < warmup; ++i) {
        sony2fuji_buffer outBuf{};
        const std::string j = makeJson(i, warmup);
        if (sony2fuji_session_render(sg.s, &opts, j.c_str(), &outBuf, nullptr) != SONY2FUJI_STATUS_OK) {
            sony2fuji_release_buffer(&outBuf);
            throw std::runtime_error(args.scenario + " warmup failed");
        }
        sony2fuji_release_buffer(&outBuf);
    }

    const uint64_t decodesBefore = sony2fuji_session_get_raw_decode_count(sg.s);
    std::vector<double> samples;
    samples.reserve(repeats);
    std::string lastBackend;
    uint32_t outW = 0, outH = 0;
    uint64_t checksumAcc = 0;

    for (int i = 0; i < repeats; ++i) {
        const std::string j = makeJson(i, repeats);
        sony2fuji_buffer outBuf{};
        const auto t0 = Clock::now();
        const auto st = sony2fuji_session_render(sg.s, &opts, j.c_str(), &outBuf, nullptr);
        const auto t1 = Clock::now();
        if (st != SONY2FUJI_STATUS_OK) {
            sony2fuji_release_buffer(&outBuf);
            throw std::runtime_error(args.scenario + " render failed status=" + std::to_string(st));
        }
        samples.push_back(elapsedMs(t0, t1));
        outW = outBuf.width;
        outH = outBuf.height;
        checksumAcc ^= checksumBuffer(outBuf);
        lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));
        sony2fuji_release_buffer(&outBuf);
    }
    const uint64_t decodesAfter = sony2fuji_session_get_raw_decode_count(sg.s);

    return Json{
        {"scenario", args.scenario},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"width", outW},
        {"height", outH},
        {"raw_decode_count_during_drag", decodesAfter - decodesBefore},
        {"checksum_xor", checksumAcc},
        {"max_rss_mib", getMaxRssMiB()},
        {"stats", computeStats(samples)}
    };
}

Json runB4Batch(const Args& args) {
    if (args.inputs.empty() || args.outDir.empty()) {
        throw std::invalid_argument("--input (1+) and --out-dir required for b4_batch");
    }
    fs::create_directories(args.outDir);
    const int repeats = args.repeats > 0 ? args.repeats : 3;
    const auto gpuMode = parseGpuMode(args.gpu);
    const bool isPng = (args.format == "png" || args.format == "png16");
    const sony2fuji_output_format outFmt = isPng ? SONY2FUJI_OUTPUT_PNG : SONY2FUJI_OUTPUT_JPEG;
    const std::string ext = isPng ? ".png" : ".jpg";
    const std::string fmtStr = isPng ? "png" : "jpeg";

    std::vector<double> batchSamples;
    std::string lastBackend;
    std::vector<Json> perPhotoBackends;

    for (int r = 0; r < repeats; ++r) {
        SessionGuard sg;
        setGpu(sg.s, gpuMode);
        setLensDbIfExists(sg.s, args.repoRoot);
        if (r == repeats - 1) {
            perPhotoBackends.clear();
        }
        const auto t0 = Clock::now();
        for (size_t idx = 0; idx < args.inputs.size(); ++idx) {
            const std::string& inputPath = args.inputs[idx];
            const std::string x3fMode = detectX3fMode(inputPath, false);
            std::string extLower = fs::path(inputPath).extension().string();
            std::transform(extLower.begin(), extLower.end(), extLower.begin(), ::tolower);
            const bool isX3f = (extLower == ".x3f") || !x3fMode.empty();
            const std::string json = buildSdrJson(
                inputPath, false, x3fMode, args.lut,
                0.15f, 6200.0f, -0.20f, 0.20f, 0.0f, 0.0f, 0, false, nullptr, fmtStr, 95
            );
            const fs::path outPath = fs::path(args.outDir) / ("batch_" + std::to_string(r) + "_" + std::to_string(idx) + ext);
            sony2fuji_render_options_v1 opts{};
            opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
            opts.struct_size = sizeof(opts);
            opts.input_type = SONY2FUJI_INPUT_RAW;
            opts.input_path = inputPath.c_str();
            opts.intent = SONY2FUJI_INTENT_FINAL;
            opts.size_mode = SONY2FUJI_SIZE_NATIVE;
            opts.output_target = SONY2FUJI_TARGET_FILE;
            opts.output_format = outFmt;
            const std::string outPathStr = outPath.string();
            opts.output_path = outPathStr.c_str();
            opts.jpeg_quality = 95;

            const auto st = sony2fuji_session_render(sg.s, &opts, json.c_str(), nullptr, nullptr);
            if (st != SONY2FUJI_STATUS_OK || !fs::exists(outPath) || fs::file_size(outPath) == 0) {
                throw std::runtime_error("b4_batch failed on " + inputPath + " status=" + std::to_string(st));
            }
            lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));
            if (r == repeats - 1) {
                perPhotoBackends.push_back(Json{
                    {"input", inputPath},
                    {"is_x3f", isX3f},
                    {"backend", lastBackend},
                });
            }
            fs::remove(outPath);
        }
        const auto t1 = Clock::now();
        batchSamples.push_back(elapsedMs(t0, t1));
    }

    return Json{
        {"scenario", "b4_batch"},
        {"photo_count", args.inputs.size()},
        {"format", args.format},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"per_photo_backends", perPhotoBackends},
        {"max_rss_mib", getMaxRssMiB()},
        {"stats", computeStats(batchSamples)}
    };
}

std::string buildHdrJson(float exposureEv, float highlights, float shadows, bool isCameraRaw) {
    Json root;
    root["schema_version"] = 16;
    root["processing"] = {{"family", "rawlab_hdr"}, {"version", 9}, {"quality", "standard"}};
    root["input"] = {{"path", "input.dng"}, {"type", isCameraRaw ? "raw" : "proraw"}};
    if (isCameraRaw) {
        root["input"]["camera_development"] = {
            {"white_balance_mode", "as_shot"},
            {"exposure_reference", "metadata"},
            {"fbdd_level", 0}
        };
    }
    root["edits"] = {
        {"exposure", {{"ev", exposureEv}}},
        {"white_balance", {{"mode", "relative"}, {"relative_temperature", 6500.0}, {"relative_tint", 0.0}}},
        {"tone", {
            {"contrast", 1.15}, {"saturation", 1.05},
            {"highlights", highlights}, {"shadows", shadows},
            {"s_curve", 0.0}, {"black_point", 0.0}, {"white_point", 0.0}
        }},
        {"rendition", {{"peak_limit_ev", 0.0}, {"sdr_exposure_ev", 0.0}, {"sdr_contrast", 0.0}, {"sdr_saturation", 0.0}}},
        {"detail", {{"sharpening", 0.3}, {"clarity", 0.08}, {"dehaze", 0.05}, {"denoise", 0.0}}}
    };
    root["output"] = {{"path", "out.jpg"}, {"format", "hdr_jpeg"}, {"base_color", "display_p3"}, {"jpeg_quality", 93}};
    return root.dump();
}

Json runB6HdrProraw(const Args& args) {
    if (args.inputs.empty() || args.outDir.empty()) {
        throw std::invalid_argument("--input and --out-dir required for b6_hdr_proraw");
    }
    fs::create_directories(args.outDir);
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 5;
    const auto gpuMode = parseGpuMode(args.gpu);
    const std::string hdrJson = buildHdrJson(0.35f, -0.20f, 0.25f, false);

    std::vector<double> decodeSamples, renderSamples, exportJpegSamples, exportStreamSamples, totalSamples;
    std::string lastBackend;
    uint32_t outW = 0, outH = 0;

    for (int i = 0; i < repeats; ++i) {
        SessionGuard sg;
        setGpu(sg.s, gpuMode);
        auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
        auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;

        auto sourcePair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
        auto editedPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();

        const auto t0 = Clock::now();
        if (sony2fuji_hdr_decode_proraw(sg.s, inputPath.c_str(), &decOpts, args.outDir.c_str(), &sourcePair, &diag) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_hdr_decode_proraw failed reason=" + std::to_string(diag.reason));
        }
        const auto t1 = Clock::now();

        auto renderOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
        renderOpts.version = SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION;
        renderOpts.intent = SONY2FUJI_INTENT_FINAL;
        if (sony2fuji_hdr_render_json(sg.s, &sourcePair, &renderOpts, hdrJson.c_str(), &editedPair, &diag) != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("sony2fuji_hdr_render_json failed reason=" + std::to_string(diag.reason));
        }
        const auto t2 = Clock::now();
        outW = editedPair.hdr.width;
        outH = editedPair.hdr.height;
        lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));

        auto expCfg = initHdrStruct<sony2fuji_hdr_export_config_v1>();
        expCfg.jpeg_quality = 93;
        expCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
        expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        expCfg.metadata_source_path = inputPath.c_str();
        std::copy_n(sourcePair.source_sha256, 32, expCfg.source_sha256);

        const fs::path jpegPath = fs::path(args.outDir) / ("proraw_" + std::to_string(i) + ".jpg");
        if (sony2fuji_hdr_export_jpeg_with_session(sg.s, &editedPair, &expCfg, jpegPath.string().c_str(), &diag) != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&editedPair);
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("sony2fuji_hdr_export_jpeg_with_session failed");
        }
        const auto t3 = Clock::now();
        fs::remove(jpegPath);

        sony2fuji_hdr_release_pair(&editedPair);
        sony2fuji_hdr_release_pair(&sourcePair);

        // Also benchmark streaming ProRAW export
        auto streamCfg = initHdrStruct<sony2fuji_hdr_export_config_v1>();
        streamCfg.jpeg_quality = 93;
        streamCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
        streamCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        streamCfg.metadata_source_path = inputPath.c_str();
        auto streamRes = initHdrStruct<sony2fuji_hdr_stream_result_v1>();
        const fs::path streamPath = fs::path(args.outDir) / ("proraw_stream_" + std::to_string(i) + ".jpg");
        const auto t4 = Clock::now();
        if (sony2fuji_hdr_export_proraw_json(sg.s, inputPath.c_str(), &renderOpts, hdrJson.c_str(), &streamCfg, 1,
                                             args.outDir.c_str(), streamPath.string().c_str(), &streamRes, &diag) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_hdr_export_proraw_json failed reason=" + std::to_string(diag.reason));
        }
        const auto t5 = Clock::now();
        fs::remove(streamPath);

        decodeSamples.push_back(elapsedMs(t0, t1));
        renderSamples.push_back(elapsedMs(t1, t2));
        exportJpegSamples.push_back(elapsedMs(t2, t3));
        exportStreamSamples.push_back(elapsedMs(t4, t5));
        totalSamples.push_back(elapsedMs(t0, t3));
    }

    return Json{
        {"scenario", "b6_hdr_proraw"},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"width", outW},
        {"height", outH},
        {"max_rss_mib", getMaxRssMiB()},
        {"decode", computeStats(decodeSamples)},
        {"render", computeStats(renderSamples)},
        {"export_jpeg", computeStats(exportJpegSamples)},
        {"export_stream", computeStats(exportStreamSamples)},
        {"stats", computeStats(totalSamples)}
    };
}

Json runB6HdrCamraw(const Args& args) {
    if (args.inputs.empty() || args.outDir.empty()) {
        throw std::invalid_argument("--input and --out-dir required for b6_hdr_camraw");
    }
    fs::create_directories(args.outDir);
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 5;
    const auto gpuMode = parseGpuMode(args.gpu);
    const std::string hdrJson = buildHdrJson(0.35f, -0.20f, 0.25f, true);

    std::vector<double> decodeSamples, renderSamples, exportJpegSamples, totalSamples;
    std::string lastBackend;
    uint32_t outW = 0, outH = 0;

    for (int i = 0; i < repeats; ++i) {
        SessionGuard sg;
        setGpu(sg.s, gpuMode);
        setLensDbIfExists(sg.s, args.repoRoot);
        auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
        auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;

        auto sourcePair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
        auto editedPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();

        const auto t0 = Clock::now();
        if (sony2fuji_hdr_decode_camera_raw_json(sg.s, inputPath.c_str(), &decOpts, hdrJson.c_str(), &sourcePair, &diag) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_hdr_decode_camera_raw_json failed reason=" + std::to_string(diag.reason));
        }
        const auto t1 = Clock::now();

        auto renderOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
        renderOpts.version = SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION;
        renderOpts.intent = SONY2FUJI_INTENT_FINAL;
        if (sony2fuji_hdr_render_json(sg.s, &sourcePair, &renderOpts, hdrJson.c_str(), &editedPair, &diag) != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("sony2fuji_hdr_render_json failed reason=" + std::to_string(diag.reason));
        }
        const auto t2 = Clock::now();
        outW = editedPair.hdr.width;
        outH = editedPair.hdr.height;
        lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));

        auto expCfg = initHdrStruct<sony2fuji_hdr_export_config_v1>();
        expCfg.jpeg_quality = 93;
        expCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
        expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        expCfg.metadata_source_path = nullptr;

        const fs::path jpegPath = fs::path(args.outDir) / ("camraw_hdr_" + std::to_string(i) + ".jpg");
        if (sony2fuji_hdr_export_jpeg_with_session(sg.s, &editedPair, &expCfg, jpegPath.string().c_str(), &diag) != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&editedPair);
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("sony2fuji_hdr_export_jpeg_with_session failed");
        }
        const auto t3 = Clock::now();
        fs::remove(jpegPath);

        sony2fuji_hdr_release_pair(&editedPair);
        sony2fuji_hdr_release_pair(&sourcePair);

        decodeSamples.push_back(elapsedMs(t0, t1));
        renderSamples.push_back(elapsedMs(t1, t2));
        exportJpegSamples.push_back(elapsedMs(t2, t3));
        totalSamples.push_back(elapsedMs(t0, t3));
    }

    return Json{
        {"scenario", "b6_hdr_camraw"},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"width", outW},
        {"height", outH},
        {"max_rss_mib", getMaxRssMiB()},
        {"decode", computeStats(decodeSamples)},
        {"render", computeStats(renderSamples)},
        {"export_jpeg", computeStats(exportJpegSamples)},
        {"stats", computeStats(totalSamples)}
    };
}

Json runB6HdrDisplay(const Args& args) {
    if (args.inputs.empty() || args.outDir.empty()) {
        throw std::invalid_argument("--input and --out-dir required for b6_hdr_display");
    }
    fs::create_directories(args.outDir);
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 20;
    const int warmup = 3;

    SessionGuard sg;
    setGpu(sg.s, SONY2FUJI_GPU_AUTO);
    auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    decOpts.long_edge = args.longEdge;

    auto sourcePair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
    if (sony2fuji_hdr_decode_proraw(sg.s, inputPath.c_str(), &decOpts, args.outDir.c_str(), &sourcePair, &diag) != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error("b6_hdr_display decode_proraw failed");
    }
    const std::string hdrJson = buildHdrJson(0.25f, -0.15f, 0.20f, false);
    auto renderOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
    renderOpts.version = SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION;
    renderOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    renderOpts.long_edge = args.longEdge;
    auto editedPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
    if (sony2fuji_hdr_render_json(sg.s, &sourcePair, &renderOpts, hdrJson.c_str(), &editedPair, &diag) != SONY2FUJI_STATUS_OK) {
        sony2fuji_hdr_release_pair(&sourcePair);
        throw std::runtime_error("b6_hdr_display render_json failed");
    }

    const uint32_t w = editedPair.hdr.width;
    const uint32_t h = editedPair.hdr.height;
    std::vector<uint8_t> rgba16fBuf(static_cast<size_t>(w) * h * 8);
    std::vector<uint8_t> bgra8Buf(static_cast<size_t>(w) * h * 4);

    for (int i = 0; i < warmup; ++i) {
        sony2fuji_hdr_display_into(&editedPair.hdr, &editedPair.sdr, 4.0f, editedPair.hdr.content_headroom,
                                   SONY2FUJI_HDR_DISPLAY_P3, rgba16fBuf.data(), rgba16fBuf.size(), static_cast<uint64_t>(w) * 8);
        sony2fuji_hdr_display_into(&editedPair.hdr, &editedPair.sdr, 1.0f, editedPair.hdr.content_headroom,
                                   SONY2FUJI_HDR_DISPLAY_SDR | SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB, bgra8Buf.data(), bgra8Buf.size(), static_cast<uint64_t>(w) * 4);
    }

    std::vector<double> p3Samples, bgraSamples;
    for (int i = 0; i < repeats; ++i) {
        const auto t0 = Clock::now();
        if (sony2fuji_hdr_display_into(&editedPair.hdr, &editedPair.sdr, 4.0f, editedPair.hdr.content_headroom,
                                       SONY2FUJI_HDR_DISPLAY_P3, rgba16fBuf.data(), rgba16fBuf.size(), static_cast<uint64_t>(w) * 8) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_hdr_display_into P3 RGBA16F failed");
        }
        const auto t1 = Clock::now();
        if (sony2fuji_hdr_display_into(&editedPair.hdr, &editedPair.sdr, 1.0f, editedPair.hdr.content_headroom,
                                       SONY2FUJI_HDR_DISPLAY_SDR | SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB, bgra8Buf.data(), bgra8Buf.size(), static_cast<uint64_t>(w) * 4) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_hdr_display_into BGRA8_SRGB failed");
        }
        const auto t2 = Clock::now();
        p3Samples.push_back(elapsedMs(t0, t1));
        bgraSamples.push_back(elapsedMs(t1, t2));
    }

    sony2fuji_hdr_release_pair(&editedPair);
    sony2fuji_hdr_release_pair(&sourcePair);

    return Json{
        {"scenario", "b6_hdr_display"},
        {"width", w},
        {"height", h},
        {"max_rss_mib", getMaxRssMiB()},
        {"rgba16f_p3", computeStats(p3Samples)},
        {"bgra8_srgb", computeStats(bgraSamples)}
    };
}

Json runB6HdrProrawDrag(const Args& args) {
    if (args.inputs.empty() || args.outDir.empty()) {
        throw std::invalid_argument("--input and --out-dir required for b6_hdr_proraw_drag");
    }
    fs::create_directories(args.outDir);
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 30;
    const int warmup = 3;
    const auto gpuMode = parseGpuMode(args.gpu);

    SessionGuard sg;
    setGpu(sg.s, gpuMode);
    auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
    auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
    decOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    decOpts.long_edge = args.longEdge;

    auto sourcePair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
    if (sony2fuji_hdr_decode_proraw(sg.s, inputPath.c_str(), &decOpts, args.outDir.c_str(), &sourcePair, &diag) != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error("b6_hdr_proraw_drag decode_proraw failed");
    }

    auto renderOpts = initHdrStruct<sony2fuji_hdr_render_options_v1>();
    renderOpts.version = SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION;
    renderOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    renderOpts.long_edge = args.longEdge;

    for (int i = 0; i < warmup; ++i) {
        const std::string j = buildHdrJson(-0.2f + 0.1f * static_cast<float>(i), -0.2f, 0.25f, false);
        auto editedPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
        if (sony2fuji_hdr_render_json(sg.s, &sourcePair, &renderOpts, j.c_str(), &editedPair, &diag) != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("b6_hdr_proraw_drag warmup failed");
        }
        sony2fuji_hdr_release_pair(&editedPair);
    }

    std::vector<double> samples;
    std::string lastBackend;
    uint32_t outW = 0, outH = 0;
    for (int i = 0; i < repeats; ++i) {
        const float frac = repeats > 1 ? static_cast<float>(i) / static_cast<float>(repeats - 1) : 0.0f;
        const std::string j = buildHdrJson(-0.5f + 1.0f * frac, -0.3f + 0.2f * frac, 0.2f + 0.2f * frac, false);
        auto editedPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
        const auto t0 = Clock::now();
        const auto st = sony2fuji_hdr_render_json(sg.s, &sourcePair, &renderOpts, j.c_str(), &editedPair, &diag);
        const auto t1 = Clock::now();
        if (st != SONY2FUJI_STATUS_OK) {
            sony2fuji_hdr_release_pair(&sourcePair);
            throw std::runtime_error("b6_hdr_proraw_drag render_json failed");
        }
        samples.push_back(elapsedMs(t0, t1));
        outW = editedPair.hdr.width;
        outH = editedPair.hdr.height;
        lastBackend = backendName(sony2fuji_session_get_last_backend(sg.s));
        sony2fuji_hdr_release_pair(&editedPair);
    }

    sony2fuji_hdr_release_pair(&sourcePair);

    return Json{
        {"scenario", "b6_hdr_proraw_drag"},
        {"gpu_requested", args.gpu},
        {"backend", lastBackend},
        {"width", outW},
        {"height", outH},
        {"max_rss_mib", getMaxRssMiB()},
        {"stats", computeStats(samples)}
    };
}

Json runB7AiDualDn(const Args& args) {
    if (args.inputs.empty() || args.modelDir.empty() || args.aiCacheDir.empty()) {
        throw std::invalid_argument("--input, --model-dir, --ai-cache-dir required for b7_ai_dualdn");
    }
    if (!sony2fuji_ai_available() || !sony2fuji_ai_hardware_available()) {
        throw std::runtime_error("AI DualDn hardware runtime is not available on this build/host");
    }
    const std::string& inputPath = args.inputs[0];
    const int repeats = args.repeats > 0 ? args.repeats : 3;
    const auto gpuMode = parseGpuMode(args.gpu);

    std::vector<double> sdrPrepSamples, sdrRenderSamples, hdrPrepSamples, hdrDecodeSamples;
    std::string aiBackendStr;
    std::string renderBackend;
    uint32_t outW = 0, outH = 0;

    for (int i = 0; i < repeats; ++i) {
        const fs::path iterCache = fs::path(args.aiCacheDir) / ("iter_" + std::to_string(i));
        std::error_code ec;
        fs::remove_all(iterCache, ec);
        fs::create_directories(iterCache);

        SessionGuard sg;
        setGpu(sg.s, gpuMode);
        setLensDbIfExists(sg.s, args.repoRoot);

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
        aiCfg.model_directory = args.modelDir.c_str();
        const std::string cacheStr = iterCache.string();
        aiCfg.cache_directory = cacheStr.c_str();
        if (sony2fuji_session_set_ai_denoise(sg.s, &aiCfg) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_session_set_ai_denoise failed: " +
                                     std::string(sony2fuji_session_get_ai_error(sg.s)));
        }

        const std::string sdrJson = buildSdrJson(
            inputPath, false, "", args.lut, 0.1f, 6200.0f, -0.15f, 0.2f, 0.0f, 0.0f, 0, false, nullptr
        );
        sony2fuji_render_options_v1 opts{};
        opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        opts.struct_size = sizeof(opts);
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = inputPath.c_str();
        opts.intent = SONY2FUJI_INTENT_FINAL;
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
        opts.output_target = SONY2FUJI_TARGET_BUFFER;
        opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

        const auto t0 = Clock::now();
        if (sony2fuji_session_prepare_ai_json(sg.s, &opts, sdrJson.c_str(), nullptr, nullptr) != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_session_prepare_ai_json failed: " +
                                     std::string(sony2fuji_session_get_ai_error(sg.s)));
        }
        const auto t1 = Clock::now();
        aiBackendStr = sony2fuji_session_get_ai_backend(sg.s);

        sony2fuji_buffer outBuf{};
        const auto t2 = Clock::now();
        if (sony2fuji_session_render(sg.s, &opts, sdrJson.c_str(), &outBuf, nullptr) != SONY2FUJI_STATUS_OK) {
            sony2fuji_release_buffer(&outBuf);
            throw std::runtime_error("AI SDR sony2fuji_session_render failed");
        }
        const auto t3 = Clock::now();
        outW = outBuf.width;
        outH = outBuf.height;
        renderBackend = backendName(sony2fuji_session_get_last_backend(sg.s));
        sony2fuji_release_buffer(&outBuf);

        sdrPrepSamples.push_back(elapsedMs(t0, t1));
        sdrRenderSamples.push_back(elapsedMs(t2, t3));

        if (sony2fuji_hdr_camera_ai_available()) {
            auto diag = initHdrStruct<sony2fuji_hdr_diagnostic_v1>();
            const auto t4 = Clock::now();
            if (sony2fuji_hdr_prepare_camera_raw_ai(sg.s, inputPath.c_str(), nullptr, nullptr, &diag) != SONY2FUJI_STATUS_OK) {
                throw std::runtime_error("sony2fuji_hdr_prepare_camera_raw_ai failed: " +
                                         std::string(sony2fuji_session_get_ai_error(sg.s)));
            }
            const auto t5 = Clock::now();
            auto decOpts = initHdrStruct<sony2fuji_hdr_decode_options_v1>();
            decOpts.intent = SONY2FUJI_INTENT_PREVIEW;
            decOpts.long_edge = 2000;
            auto hdrPair = initHdrStruct<sony2fuji_hdr_image_pair_v1>();
            const auto t6 = Clock::now();
            if (sony2fuji_hdr_decode_camera_raw_with_ai(sg.s, inputPath.c_str(), &decOpts, nullptr, &hdrPair, &diag) != SONY2FUJI_STATUS_OK) {
                sony2fuji_hdr_release_pair(&hdrPair);
                throw std::runtime_error("sony2fuji_hdr_decode_camera_raw_with_ai failed");
            }
            const auto t7 = Clock::now();
            sony2fuji_hdr_release_pair(&hdrPair);
            hdrPrepSamples.push_back(elapsedMs(t4, t5));
            hdrDecodeSamples.push_back(elapsedMs(t6, t7));
        }
        fs::remove_all(iterCache, ec);
    }

    return Json{
        {"scenario", "b7_ai_dualdn"},
        {"ai_backend", aiBackendStr},
        {"render_backend", renderBackend},
        {"width", outW},
        {"height", outH},
        {"max_rss_mib", getMaxRssMiB()},
        {"sdr_prepare", computeStats(sdrPrepSamples)},
        {"sdr_render_hit", computeStats(sdrRenderSamples)},
        {"hdr_prepare", computeStats(hdrPrepSamples)},
        {"hdr_decode_hit", computeStats(hdrDecodeSamples)}
    };
}

} // namespace

int main(int argc, char** argv) {
    try {
        const Args args = parseArgs(argc, argv);
        Json result;
        if (args.scenario == "b1_cold") result = runB1Cold(args);
        else if (args.scenario == "b2_drag_tone" || args.scenario == "b2_drag_atmo" ||
                 args.scenario == "b2_drag_curve" || args.scenario == "b2_roi_pan") result = runB2Drag(args);
        else if (args.scenario == "b4_batch") result = runB4Batch(args);
        else if (args.scenario == "b6_hdr_proraw") result = runB6HdrProraw(args);
        else if (args.scenario == "b6_hdr_camraw") result = runB6HdrCamraw(args);
        else if (args.scenario == "b6_hdr_display") result = runB6HdrDisplay(args);
        else if (args.scenario == "b6_hdr_proraw_drag") result = runB6HdrProrawDrag(args);
        else if (args.scenario == "b7_ai_dualdn") result = runB7AiDualDn(args);
        else throw std::invalid_argument("Unsupported --scenario: " + args.scenario);

        result["mode"] = args.mode;
        if (args.mode == "strict") {
            const std::string observedBackend = result.value("backend", "");
            if ((args.scenario == "b6_hdr_proraw" || args.scenario == "b6_hdr_camraw" ||
                 args.scenario == "b6_hdr_proraw_drag") &&
                args.gpu != "off" && observedBackend == "cpu") {
                std::cerr << "STRICT FAILURE: " << args.scenario << " still running on cpu\n";
                return 1;
            }
            if (args.scenario == "b4_batch" && args.gpu != "off") {
                bool anyNonX3fCpu = false;
                if (result.contains("per_photo_backends") && result["per_photo_backends"].is_array()) {
                    for (const auto& item : result["per_photo_backends"]) {
                        const bool isX3f = item.value("is_x3f", false);
                        const std::string b = item.value("backend", "");
                        if (!isX3f && b == "cpu") {
                            anyNonX3fCpu = true;
                            break;
                        }
                    }
                } else if (observedBackend == "cpu") {
                    anyNonX3fCpu = true;
                }
                if (anyNonX3fCpu) {
                    std::cerr << "STRICT FAILURE: b4_batch ran a non-X3F input on cpu\n";
                    return 1;
                }
            }
            if ((args.scenario == "b2_drag_tone" || args.scenario == "b2_drag_atmo" ||
                 args.scenario == "b2_drag_curve" || args.scenario == "b2_roi_pan") &&
                result.value("raw_decode_count_during_drag", uint64_t{0}) > 0) {
                std::cerr << "STRICT FAILURE: " << args.scenario << " re-decoded RAW during slider drag\n";
                return 1;
            }
        }
        const std::string outText = result.dump(2);
        if (!args.jsonOut.empty()) {
            fs::create_directories(fs::path(args.jsonOut).parent_path());
            std::ofstream ofs(args.jsonOut);
            ofs << outText << '\n';
        }
        std::cout << outText << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << '\n';
        return 1;
    }
}
