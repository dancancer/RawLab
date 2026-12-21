#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

namespace {

using Clock = std::chrono::steady_clock;

std::string escape(const std::string& text) {
    std::string out;
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c < 0x20) { char buffer[8]; std::snprintf(buffer, sizeof(buffer), "\\u%04x", c); out += buffer; }
        else out += char(c);
    }
    return out;
}

const char* backendName(sony2fuji_render_backend backend) {
    switch (backend) {
    case SONY2FUJI_BACKEND_D3D11: return "d3d11";
    case SONY2FUJI_BACKEND_METAL: return "metal";
    case SONY2FUJI_BACKEND_GLES: return "gles";
    default: return "cpu";
    }
}

const char* executionTierName(sony2fuji_gpu_execution_tier tier) {
    switch (tier) {
    case SONY2FUJI_GPU_TIER_RESIDENT: return "T0";
    case SONY2FUJI_GPU_TIER_PARTIAL_RESIDENT: return "T1";
    case SONY2FUJI_GPU_TIER_BANDED: return "T2";
    case SONY2FUJI_GPU_TIER_CPU: return "T3";
    case SONY2FUJI_GPU_TIER_NOT_PLANNED:
    default:
        return "not_planned";
    }
}

std::string text(const char* value) { return value ? value : ""; }

double since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

struct Report {
    std::string flow, stage = "start", error, aiBackend, aiDiagnostics = "null";
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    bool gpuExecuted = false;
    std::string backend = "none";
    int fallbackReason = -1;
    std::string gpuError;
    std::string executionTier = "not_planned";
    std::string plannedTier = "not_planned";
    uint32_t tierRetries = 0;
    uint32_t bandHeight = 0;
    uint32_t haloRows = 0;
    uint64_t plannedPeakBytes = 0;
    uint64_t budgetBytes = 0;
    double prepareSeconds = 0, renderSeconds = 0, totalSeconds = 0;
    long long outputBytes = -1;
    int outputWidth = 0, outputHeight = 0;

    void print() const {
        std::cout << "{\"flow\":\"" << flow << "\",\"ok\":" << (status == 0 && error.empty() ? "true" : "false")
                  << ",\"stage\":\"" << stage << "\",\"status\":" << status << ",\"error\":\"" << escape(error)
                  << "\",\"gpu_executed\":" << (gpuExecuted ? "true" : "false") << ",\"backend\":\"" << backend
                  << "\",\"gpu_fallback_reason\":" << fallbackReason << ",\"gpu_error\":\"" << escape(gpuError)
                  << "\",\"execution_tier\":\"" << executionTier << "\",\"planned_tier\":\"" << plannedTier
                  << "\",\"tier_retries\":" << tierRetries << ",\"band_height\":" << bandHeight
                  << ",\"halo_rows\":" << haloRows << ",\"planned_peak_bytes\":" << plannedPeakBytes
                  << ",\"budget_bytes\":" << budgetBytes
                  << ",\"ai_backend\":\"" << escape(aiBackend) << "\",\"ai_diagnostics\":" << aiDiagnostics
                  << ",\"prepare_seconds\":" << prepareSeconds << ",\"render_seconds\":" << renderSeconds
                  << ",\"total_seconds\":" << totalSeconds << ",\"output_bytes\":" << outputBytes
                  << ",\"output_width\":" << outputWidth << ",\"output_height\":" << outputHeight << "}" << std::endl;
    }
};

std::string readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

long long fileSize(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    return file ? static_cast<long long>(file.tellg()) : -1;
}

bool jpegSize(const std::string& path, int& width, int& height) {
    std::ifstream file(path, std::ios::binary);
    auto byte = [&file]() { return file.get(); };
    auto word = [&byte]() {
        const int high = byte();
        const int low = byte();
        return (high << 8) | low;
    };
    if (byte() != 0xFF || byte() != 0xD8) return false;
    while (file) {
        int marker = byte();
        if (marker != 0xFF) return false;
        while ((marker = byte()) == 0xFF) {}
        if (marker < 0 || marker == 0xD9 || marker == 0xDA) return false;
        const int length = word();
        if (length < 2) return false;
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            byte();
            height = word();
            width = word();
            return file.good();
        }
        file.seekg(length - 2, std::ios::cur);
    }
    return false;
}

sony2fuji_render_options_v1 exportOptions(const std::string& input, const std::string& output) {
    sony2fuji_render_options_v1 options{};
    options.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    options.struct_size = sizeof(options);
    options.input_type = SONY2FUJI_INPUT_RAW;
    options.input_path = input.c_str();
    options.intent = SONY2FUJI_INTENT_FINAL;
    options.size_mode = SONY2FUJI_SIZE_NATIVE;
    options.output_target = SONY2FUJI_TARGET_FILE;
    options.output_format = SONY2FUJI_OUTPUT_JPEG;
    options.output_path = output.c_str();
    options.jpeg_quality = 90;
    return options;
}

void renderSdr(sony2fuji_session* session, const std::string& recipe, const std::string& input,
    const std::string& output, Report& report) {
    report.stage = "apply_params";
    report.status = sony2fuji_apply_params_json(session, recipe.c_str());
    if (report.status != SONY2FUJI_STATUS_OK) return;
    report.stage = "render";
    const auto options = exportOptions(input, output);
    const auto start = Clock::now();
    report.status = sony2fuji_session_render_committed(session, &options, nullptr, nullptr);
    report.renderSeconds = since(start);
    const auto backend = sony2fuji_session_get_last_backend(session);
    report.backend = backendName(backend);
    report.fallbackReason = static_cast<int>(sony2fuji_session_get_gpu_fallback_reason(session));
    report.gpuError = text(sony2fuji_session_get_gpu_error(session));
    sony2fuji_gpu_execution_report_v1 execReport{};
    execReport.version = SONY2FUJI_GPU_EXECUTION_REPORT_V1_VERSION;
    execReport.struct_size = sizeof(execReport);
    if (sony2fuji_session_get_gpu_execution_report(session, &execReport) == SONY2FUJI_STATUS_OK) {
        report.executionTier = executionTierName(execReport.tier);
        report.plannedTier = executionTierName(execReport.planned_tier);
        report.tierRetries = execReport.retries;
        report.bandHeight = execReport.band_height;
        report.haloRows = execReport.halo_rows;
        report.plannedPeakBytes = execReport.planned_peak_bytes;
        report.budgetBytes = execReport.budget_bytes;
    }
    report.gpuExecuted = report.status == SONY2FUJI_STATUS_OK && backend == SONY2FUJI_BACKEND_D3D11 &&
        report.fallbackReason == SONY2FUJI_GPU_FALLBACK_NONE;
    if (report.status != SONY2FUJI_STATUS_OK) report.error = text(sony2fuji_status_message(report.status));
}

int progress(void*, int32_t, uint64_t, uint64_t) { return 1; }

void runAi(sony2fuji_session* session, const std::string& recipe, const std::string& input,
    const std::string& output, const std::string& model, const std::string& cache, Report& report) {
    report.stage = "configure_ai";
    sony2fuji_ai_denoise_config config{};
    config.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    config.struct_size = sizeof(config);
    config.enabled = 1;
    config.backend = SONY2FUJI_AI_DIRECTML;
    config.model_directory = model.c_str();
    config.cache_directory = cache.c_str();
    report.status = sony2fuji_session_set_ai_denoise(session, &config);
    if (report.status == SONY2FUJI_STATUS_OK) report.status = sony2fuji_session_set_ai_device(session, "");
    if (report.status != SONY2FUJI_STATUS_OK) { report.error = text(sony2fuji_session_get_ai_error(session)); return; }
    report.stage = "prepare_ai";
    const auto options = exportOptions(input, output);
    const auto start = Clock::now();
    report.status = sony2fuji_session_prepare_ai_json(session, &options, recipe.c_str(), progress, nullptr);
    report.prepareSeconds = since(start);
    report.aiBackend = text(sony2fuji_session_get_ai_backend(session));
    const std::string diagnostics = text(sony2fuji_session_get_ai_diagnostics(session));
    if (!diagnostics.empty()) report.aiDiagnostics = diagnostics;
    if (report.status != SONY2FUJI_STATUS_OK) { report.error = text(sony2fuji_session_get_ai_error(session)); return; }
    renderSdr(session, recipe, input, output, report);
    report.gpuExecuted = report.gpuExecuted && report.aiBackend.find("DirectML") != std::string::npos &&
        report.aiBackend.find("CPU") == std::string::npos;
}

std::string utf8(const wchar_t* wide) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) return {};
    std::string out(static_cast<size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), bytes, nullptr, nullptr);
    return out;
}

// Same order as the D3D11 photo context: hardware adapters by dedicated memory, the first one that
// creates a feature level 11.0 device is the one RawLab plans against. Budget is this process's
// DXGI local-segment budget, read before RawLab allocates anything.
int listAdapters() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) {
        std::cout << "{\"ok\":false,\"error\":\"CreateDXGIFactory1 failed\",\"adapters\":[]}" << std::endl;
        return 1;
    }
    std::vector<std::pair<ComPtr<IDXGIAdapter1>, DXGI_ADAPTER_DESC1>> adapters;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (!adapter || FAILED(adapter->GetDesc1(&desc))) continue;
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || (desc.VendorId == 0x1414 && desc.DeviceId == 0x008c)) continue;
        adapters.emplace_back(adapter, desc);
    }
    std::stable_sort(adapters.begin(), adapters.end(),
        [](const auto& a, const auto& b) { return a.second.DedicatedVideoMemory > b.second.DedicatedVideoMemory; });
    std::cout << "{\"ok\":true,\"adapters\":[";
    bool selected = false;
    for (size_t i = 0; i < adapters.size(); ++i) {
        const auto& [adapter, desc] = adapters[i];
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        ComPtr<ID3D11Device> device;
        const bool d3d11 = SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 1,
            D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr));
        device.Reset();
        ComPtr<IDXGIAdapter3> adapter3;
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        const bool hasInfo = SUCCEEDED(adapter.As(&adapter3)) &&
            SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info));
        const bool isSelected = d3d11 && !selected;
        selected = selected || isSelected;
        std::cout << (i ? "," : "") << "{\"name\":\"" << escape(utf8(desc.Description)) << "\",\"vendor_id\":" << desc.VendorId
                  << ",\"device_id\":" << desc.DeviceId << ",\"luid_high\":" << static_cast<uint32_t>(desc.AdapterLuid.HighPart)
                  << ",\"luid_low\":" << static_cast<uint32_t>(desc.AdapterLuid.LowPart) << ",\"dedicated_bytes\":" << static_cast<unsigned long long>(desc.DedicatedVideoMemory)
                  << ",\"shared_bytes\":" << static_cast<unsigned long long>(desc.SharedSystemMemory)
                  << ",\"d3d11\":" << (d3d11 ? "true" : "false") << ",\"has_budget\":" << (hasInfo ? "true" : "false")
                  << ",\"budget_bytes\":" << info.Budget << ",\"current_usage_bytes\":" << info.CurrentUsage
                  << ",\"selected\":" << (isSelected ? "true" : "false") << "}";
    }
    std::cout << "]}" << std::endl;
    return selected ? 0 : 1;
}

template <class T> T hdrStruct() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(T);
    return value;
}

sony2fuji_status setGpuMode(sony2fuji_session* session, sony2fuji_gpu_mode mode) {
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), mode};
    return sony2fuji_session_set_gpu_config(session, &gpu);
}

void runHdr(sony2fuji_session* session, const std::string& recipe, const std::string& input,
    const std::string& output, Report& report) {
    auto diagnostic = hdrStruct<sony2fuji_hdr_diagnostic_v1>();
    auto source = hdrStruct<sony2fuji_hdr_image_pair_v1>();
    auto edited = hdrStruct<sony2fuji_hdr_image_pair_v1>();
    auto decode = hdrStruct<sony2fuji_hdr_decode_options_v1>();
    decode.intent = SONY2FUJI_INTENT_FINAL;
    report.stage = "hdr_decode";
    report.status = setGpuMode(session, SONY2FUJI_GPU_AUTO);
    const auto start = Clock::now();
    if (report.status == SONY2FUJI_STATUS_OK)
        report.status = sony2fuji_hdr_decode_camera_raw_json(session, input.c_str(), &decode, recipe.c_str(), &source, &diagnostic);
    report.prepareSeconds = since(start);
    if (report.status == SONY2FUJI_STATUS_OK) {
        report.stage = "hdr_render";
        report.status = setGpuMode(session, SONY2FUJI_GPU_FORCE);
        auto render = hdrStruct<sony2fuji_hdr_render_options_v1>();
        render.intent = SONY2FUJI_INTENT_FINAL;
        const auto renderStart = Clock::now();
        if (report.status == SONY2FUJI_STATUS_OK)
            report.status = sony2fuji_hdr_render_json(session, &source, &render, recipe.c_str(), &edited, &diagnostic);
        report.renderSeconds = since(renderStart);
        const auto backend = sony2fuji_session_get_last_backend(session);
        report.backend = backendName(backend);
        report.gpuExecuted = report.status == SONY2FUJI_STATUS_OK && backend == SONY2FUJI_BACKEND_D3D11;
    }
    if (report.status == SONY2FUJI_STATUS_OK) {
        report.stage = "hdr_export";
        auto config = hdrStruct<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality = 90;
        config.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
        config.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        std::copy_n(source.source_sha256, 32, config.source_sha256);
        sony2fuji_hdr_release_pair(&source);
        report.status = sony2fuji_hdr_export_jpeg(&edited, &config, output.c_str(), &diagnostic);
    }
    if (report.status != SONY2FUJI_STATUS_OK) {
        report.error = text(sony2fuji_status_message(report.status)) + "; hdr reason=" +
            std::to_string(diagnostic.reason) + " field=" + std::to_string(diagnostic.field);
        report.gpuError = text(sony2fuji_session_get_gpu_error(session));
    }
    sony2fuji_hdr_release_pair(&edited);
    sony2fuji_hdr_release_pair(&source);
}

}

int main(int argc, char** argv) {
    Report report;
    const std::string flow = argc > 1 ? argv[1] : "";
    const bool ai = flow == "ai";
    if (flow == "adapters" && argc == 2) return listAdapters();
    const bool autoMode = flow == "photo-auto";
    const bool cpuMode = flow == "photo-cpu";
    if (!((flow == "photo" || autoMode || cpuMode || flow == "hdr") && argc == 5) && !(ai && argc == 7)) {
        std::cerr << "usage: vram_gate_host photo|photo-auto|photo-cpu|hdr RECIPE INPUT OUTPUT | ai RECIPE INPUT OUTPUT MODEL_DIR CACHE_DIR"
                     " | adapters\n";
        return 2;
    }
    report.flow = flow;
    const std::string recipe = readFile(argv[2]), input = argv[3], output = argv[4];
    const auto start = Clock::now();
    sony2fuji_session* session = nullptr;
    report.stage = "session";
    report.status = sony2fuji_session_create(&session);
    if (report.status == SONY2FUJI_STATUS_OK)
        report.status = setGpuMode(session, cpuMode ? SONY2FUJI_GPU_OFF : autoMode ? SONY2FUJI_GPU_AUTO : SONY2FUJI_GPU_FORCE);
    if (report.status != SONY2FUJI_STATUS_OK) report.error = text(sony2fuji_status_message(report.status));
    else if (recipe.empty()) report.error = "empty recipe";
    else if (flow == "photo" || autoMode || cpuMode) renderSdr(session, recipe, input, output, report);
    else if (flow == "hdr") runHdr(session, recipe, input, output, report);
    else runAi(session, recipe, input, output, argv[5], argv[6], report);
    if (session) sony2fuji_session_destroy(session);
    report.totalSeconds = since(start);
    if (report.status == SONY2FUJI_STATUS_OK && report.error.empty()) {
        report.stage = "done";
        report.outputBytes = fileSize(output);
        if (report.outputBytes <= 0) report.error = "output file missing or empty";
        else if (!jpegSize(output, report.outputWidth, report.outputHeight)) report.error = "output is not a readable JPEG";
    }
    report.print();
    return report.status == SONY2FUJI_STATUS_OK && report.error.empty() ? 0 : 1;
}
