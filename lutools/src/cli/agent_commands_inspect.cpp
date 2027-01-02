#include "agent_commands_internal.h"
#include "bsh_cli_report.h"
#include "raw_info.h"
#include "sony2fuji/pixel_limits.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace sony2fuji {
namespace cli_detail {
namespace {

Json optionalFeatures() {
    sony2fuji_session* session = nullptr;
    if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK) throw std::bad_alloc();
    const auto destroy = [](sony2fuji_session* value) { sony2fuji_session_destroy(value); };
    const std::unique_ptr<sony2fuji_session, decltype(destroy)> owned(session, destroy);
    auto probe = [&](const char* editsJson) {
        const std::string doc = std::string(
            R"({"schema_version":4,"input":{"path":"probe.dng"},"edits":{"exposure":{"mode":"scene"},)") +
            editsJson + R"(},"output":{"path":"probe.jpg","format":"jpeg"}})";
        return sony2fuji_apply_params(session, doc.c_str()) == SONY2FUJI_STATUS_OK;
    };
    return {{"wavelet_denoise", probe(R"("denoise":{"wavelet":{"enabled":true}})")},
        {"chroma_denoise", probe(R"("denoise":{"chroma_mode":1})")},
        {"lens_correction", probe(R"("lens_correction":{"distortion":true})")}};
}

Json buildHdrCapabilitiesJson(const char* gpuBackend, const char* gpuForce) {
    Json hdr = {{"processing_version", 1}, {"recipe_min_version", 6}, {"probe", true}, {"decode", true},
        {"processing_versions", {1, 2, 3, 4, 5, 6, 7, 8, 9, 10}},
        {"tone_recipe_version", 8}, {"color_recipe_version", 9}, {"rendition_recipe_version", 10},
        {"effects_recipe_version", 11}, {"detail_recipe_version", 12},
        {"look_recipe_version", 13}, {"look_profile", "display-linear-srgb-v1"},
        {"channel_curve_recipe_version", 15}, {"source_recipe_version", 14},
        {"input_types", {"hdr_raster", "raw"}},
        {"output_formats", {"hdr_jpeg", "jpeg", "png", "dng"}},
        {"minimum_system", {{"macos", "15.0"}, {"ios", "18.0"}, {"android", "26"}, {"windows", "10"}}},
        {"protocols", {"apple_gain_map", "iso_21496", "ultra_hdr"}},
        {"working_format", "rgb32f_extended_linear_srgb"},
        {"backend", gpuBackend}, {"gpu_force", gpuForce},
        {"adjustments", {"exposure", "relative_white_balance", "contrast", "highlights", "shadows", "saturation", "geometry"}},
        {"tone_adjustments", {"black_point", "white_point", "s_curve", "curve"}},
        {"color_adjustments", {"vibrance", "hsl", "color_grading"}},
        {"detail_adjustments", {"sharpening", "clarity", "dehaze", "denoise"}},
        {"rendition_adjustments", {"peak_limit_ev", "sdr_exposure_ev", "sdr_contrast", "sdr_saturation"}},
        {"effects_adjustments", {"vignette", "grain"}},
        {"jpeg_export", {{"metadata", {"iso", "xmp"}}, {"base_colors", {"srgb", "display_p3"}}}},
        {"display", false}, {"preview_rendition", "sdr"}};
#if defined(SONY2FUJI_ENABLE_DNGSDK)
    hdr["input_types"].push_back("proraw");
#endif
    return hdr;
}

Json buildV25CapabilitiesJson() {
    return {
        {"recipe_schema_version", 25},
        {"ipc_protocol_version", 1},
        {"total_parameters", 120},
        {"transferable_parameters", 117},
        {"local_only_parameters", 3},
        {"groups", {"looks", "light", "color", "detail", "effects", "geometry"}},
        {"supported_modes", {"sdr", "hdr"}},
        {"provenance_sources", {"user", "agent_mcp", "agent_cli", "agent_assistant"}},
        {"guardrails", {
            {"clamp_non_finite", true},
            {"jump_confirm_exposure_ev", 2.0},
            {"jump_confirm_shadows", 55.0}
        }},
        {"takeover", {
            {"supported", true},
            {"protocol", "jsonrpc-2.0"},
            {"ipc_protocol_version", 1},
#if defined(_WIN32)
            {"transport", "named_pipe"},
#else
            {"transport", "unix_domain_socket"},
#endif
            {"modes", {"batch", "window_takeover"}}
        }}
    };
}

}

int handleCapabilitiesCommand(const AgentCommandOptions& opts) {
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer ||
        opts.info || opts.preview || opts.analyze || !opts.rawSamples.empty() || opts.seenEdge ||
        !opts.lensDatabase.empty() || opts.savePreset || opts.syncPhotoEdit || opts.takeover ||
        opts.isSnapshotCommand || !opts.requestFile.empty() || opts.seenGpu || opts.isImportXmp ||
        !opts.outputLookFile.empty() || !opts.xmpName.empty() || !opts.xmpDataDir.empty() || opts.xmpOverwrite) {
        return failCommand(opts, "invalid_argument", "Capabilities cannot be combined with another command");
    }
#if defined(SONY2FUJI_ENABLE_METAL)
    constexpr const char* kCompiledGpuBackend = "metal";
    constexpr const char* kCompiledGpuForce = "supported";
#elif defined(SONY2FUJI_ENABLE_D3D11)
    constexpr const char* kCompiledGpuBackend = "d3d11";
    constexpr const char* kCompiledGpuForce = "supported";
#elif defined(SONY2FUJI_ENABLE_GLES)
    constexpr const char* kCompiledGpuBackend = "gles";
    constexpr const char* kCompiledGpuForce = "supported";
#else
    constexpr const char* kCompiledGpuBackend = "cpu";
    constexpr const char* kCompiledGpuForce = "unsupported";
#endif
    Json inputs = {"raw"};
    Json raster = nullptr;
    Json versions = {1, 2, 3, 4, 5}, formats = {"jpeg", "png", "dng", "tiff"}, hdr = nullptr;
    if (hdrAvailable()) {
        versions.push_back(6);
        formats.push_back("hdr_jpeg");
        hdr = buildHdrCapabilitiesJson(kCompiledGpuBackend, kCompiledGpuForce);
    }
#if defined(__APPLE__) || defined(_WIN32)
    inputs.push_back("raster");
    raster = {{"formats", {"jpeg", "png", "tiff", "heif"}}, {"bits_per_component", {8, 16}},
        {"tiff_bits_per_component", {8, 16}}, {"white_balance_modes", {"none", "relative"}},
        {"alpha", "opaque_only"}, {"dynamic_range", "sdr"}, {"color_space", "srgb"},
        {"backend", "cpu"}, {"max_pixels", kMaxSourcePixels}};
#endif
    if (hdrAvailable()) {
        inputs.push_back("hdr_raster");
#if defined(SONY2FUJI_ENABLE_DNGSDK)
        inputs.push_back("proraw");
#endif
    }
    versions.push_back(7);
    if (hdrAvailable()) for (int version : {8, 9, 10, 11, 12, 13, 14, 15, 16}) versions.push_back(version);
    versions.push_back(17);
    versions.push_back(18);
    if (hdrAvailable()) versions.push_back(19);
    for (int version : {20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30}) versions.push_back(version);
    const char* defaultNewCurveAlgo =
        (sony2fuji_default_new_tone_curve_algorithm() == SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING)
            ? "hue_preserving"
            : "per_channel";
    std::cout << machineJson(envelope(opts.command, {{"recipe_versions", versions},
        {"commands", {"capabilities", "validate_recipe", "info", "preview", "export", "analyze", "auto_adjust", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles", "save_preset", "sync_photo_edit", "takeover", "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete"}},
        {"worker_protocol", 1}, {"v25_capabilities", buildV25CapabilitiesJson()},
        {"input_types", inputs}, {"raster_input", raster}, {"hdr", hdr},
        {"x3f", {{"normal_available", sony2fuji_x3f_available() != 0},
            {"recipe_min_version", 7}, {"modes", {"legacy", "normal-v1"}}}},
        {"ai_denoise", {{"available", sony2fuji_ai_available() != 0},
            {"hardware_available", sony2fuji_ai_hardware_available() != 0},
            {"modes", {"fast", "quality"}}, {"strength_range", {0.0, 1.0}}}},
        {"raw_detail", {{"recipe_min_version", 23}, {"processing_version", 4}, {"modes", {"on", "off"}},
            {"default", "on"}}},
        {"capture_sharpening", {{"recipe_min_version", 27}, {"processing_version", 4},
            {"radius_modes", {"v4_legacy", "auto", "manual"}}, {"radius_range", {0.4, 1.5}},
            {"threshold_modes", {"auto", "manual"}}, {"threshold_range", {0.0, 100.0}},
            {"iterations_range", {1, 10}}, {"anti_ringing_default", true},
            {"corner_boost_range", {0.0, 0.5}}, {"mask_preview", true}, {"report", true}}},
        {"tiff_export", {{"recipe_min_version", 24}, {"bits_per_component", 16},
            {"compressions", {"deflate", "lzw"}},
            {"color_spaces", {"srgb", "display_p3", "adobe_rgb", "prophoto_rgb"}}}},
        {"export_color_spaces", {"srgb", "display_p3", "adobe_rgb", "prophoto_rgb"}},
        {"camera_input_profile", {{"recipe_min_version", 25}, {"processing_version", 4},
            {"sources", {"dcp_file", "dng_embedded"}},
            {"options", {"hue_sat_map", "look_table", "tone_curve"}}}},
        {"output_formats", formats}, {"exposure_modes", {"scene", "preview", "sensor", "preview_display"}},
        {"geometry_operations", {"crop", "quarter_turns", "flip_horizontal", "flip_vertical", "straighten", "perspective"}},
        {"edit_groups", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "local_masks", "spot_heal"}},
        {"tone_controls", {{"version", 1}, {"recipe_min_version", 5}, {"range", {-1, 1}},
            {"fields", {"tone.black_point", "tone.white_point", "color.vibrance"}}}},
        {"color_grading", {{"version", 2}, {"recipe_min_version", 5}, {"v2_recipe_min_version", 17},
            {"zones", {"shadows", "midtones", "highlights", "global"}},
            {"hue_degrees", {{"minimum", 0}, {"exclusive_maximum", 360}}}, {"saturation_range", {0, 100}},
            {"luminance_range", {-100, 100}}, {"blending_range", {0, 100}}, {"balance_range", {-100, 100}}}},
        {"tone_curve", {{"version", 2}, {"recipe_min_version", 5}, {"v2_recipe_min_version", 17},
            {"v30_recipe_min_version", 30},
            {"modes", {"legacy", "custom"}},
            {"channels", {"red", "green", "blue"}}, {"max_points", 33}, {"interpolation", "pchip"},
            {"fixed_endpoints", false}, {"monotone", true}, {"apply_to_luminosity", true},
            {"fields", {"algorithm", "refine_saturation"}},
            {"algorithms", {"per_channel", "hue_preserving"}},
            {"default_new_algorithm", defaultNewCurveAlgo},
            {"refine_saturation_range", {0, 100}},
            {"parametric", {"highlights", "lights", "darks", "shadows", "split_shadow", "split_midtone", "split_highlight"}},
            {"by_algorithm", {
                {"per_channel", {
                    {"recipe_min_version", 5},
                    {"interpolation", "pchip"},
                    {"monotone", true},
                    {"allows_decreasing", false},
                    {"apply_to_luminosity", true},
                    {"refine_saturation", false},
                }},
                {"hue_preserving", {
                    {"recipe_min_version", 30},
                    {"interpolation", "natural_cubic_spline"},
                    {"monotone", false},
                    {"allows_decreasing", true},
                    {"apply_to_luminosity", false},
                    {"refine_saturation", true},
                    {"refine_saturation_range", {0, 100}},
                }},
            }}}},
        {"output_sharpening", {"off", "low", "standard", "high"}},
        {"atmosphere", {{"version", 1}, {"recipe_min_version", 5}, {"range", {-1, 1}},
            {"fields", {"effects.clarity", "effects.dehaze"}}, {"backend", kCompiledGpuBackend},
            {"gpu_force", kCompiledGpuForce}, {"preview", "complete_source"}}},
        {"xmp_import", {{"version", 1}, {"read_only", true},
            {"formats", {"enhanced_profile", "parametric_preset"}}, {"sidecar_writes", false}}},
        {"optional_features", optionalFeatures()}})) << '\n';
    return 0;
}

int handleProbeInputProfileCommand(const AgentCommandOptions& opts) {
    if (opts.probeInputProfileFile.empty()) {
        return failCommand(opts, "invalid_argument", "--probe-input-profile requires a .dcp file path", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    if (!opts.recipeFile.empty() || opts.printRecipe || opts.printTransfer || opts.info || opts.preview || opts.analyze ||
        opts.isListDngProfiles || opts.isImportXmp || opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand || !opts.requestFile.empty()) {
        return failCommand(opts, "invalid_argument", "--probe-input-profile cannot be combined with other commands", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    sony2fuji_camera_input_profile_info profInfo{};
    profInfo.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
    profInfo.struct_size = sizeof(profInfo);
    const sony2fuji_status st = sony2fuji_probe_camera_input_profile(
        opts.probeInputProfileFile.c_str(),
        opts.inputFile.empty() ? nullptr : opts.inputFile.c_str(),
        &profInfo);
    if (st != SONY2FUJI_STATUS_OK) {
        return failCommand(opts, statusCode(st),
            "Camera input profile probe failed (error_code=" + std::to_string(profInfo.error_code) + ")",
            static_cast<int>(st));
    }
    Json result = {
        {"dcp_path", opts.probeInputProfileFile},
        {"error_code", profInfo.error_code},
        {"sha256", std::string(profInfo.sha256_hex)},
        {"unique_camera_model", std::string(profInfo.unique_camera_model)},
        {"profile_name", std::string(profInfo.profile_name)},
        {"calibration_count", profInfo.calibration_count},
        {"illuminant_1", profInfo.illuminant_1},
        {"illuminant_2", profInfo.illuminant_2},
        {"has_forward_matrix", (profInfo.flags & SONY2FUJI_INPUT_PROFILE_FLAG_FORWARD_MATRIX) != 0u},
        {"has_hue_sat_map", (profInfo.flags & SONY2FUJI_INPUT_PROFILE_FLAG_HUE_SAT_MAP) != 0u},
        {"has_look_table", (profInfo.flags & SONY2FUJI_INPUT_PROFILE_FLAG_LOOK_TABLE) != 0u},
        {"has_tone_curve", (profInfo.flags & SONY2FUJI_INPUT_PROFILE_FLAG_TONE_CURVE) != 0u},
        {"baseline_exposure_offset", profInfo.baseline_exposure_offset},
        {"default_black_render", profInfo.default_black_render},
    };
    if (!opts.inputFile.empty()) {
        result["raw_path"] = opts.inputFile;
        result["matches_raw"] = profInfo.matches_raw != 0u;
        result["raw_error_code"] = profInfo.raw_error_code;
    }
    std::cout << (opts.jsonOutput ? machineJson(envelope(opts.command, result)) + "\n" : result.dump(2) + "\n");
    return 0;
}

int handleListDngProfilesCommand(const AgentCommandOptions& opts) {
    if (opts.listDngProfilesFile.empty()) {
        return failCommand(opts, "invalid_argument", "--list-dng-profiles requires a DNG file path", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer || opts.info || opts.preview || opts.analyze ||
        opts.isProbeInputProfile || opts.isImportXmp || opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand || !opts.requestFile.empty()) {
        return failCommand(opts, "invalid_argument", "--list-dng-profiles cannot be combined with other commands", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    sony2fuji_blob blob{};
    const sony2fuji_status st = sony2fuji_list_dng_embedded_profiles(opts.listDngProfilesFile.c_str(), &blob);
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&blob);
        return failCommand(opts, statusCode(st), std::string(sony2fuji_status_message(st)), static_cast<int>(st));
    }
    const std::string textBlob = blob.data ? std::string(static_cast<const char*>(blob.data), blob.size_bytes) : "[]";
    sony2fuji_release_blob(&blob);
    Json result = {
        {"dng_path", opts.listDngProfilesFile},
        {"profiles", Json::parse(textBlob)},
    };
    std::cout << (opts.jsonOutput ? machineJson(envelope(opts.command, result)) + "\n" : result.dump(2) + "\n");
    return 0;
}

void detectRasterOrHdrCandidate(
    const std::string& absolute,
    bool& knownRaster,
    bool& rasterCandidate,
    bool& hdrCandidate
) {
    knownRaster = false;
    rasterCandidate = false;
    hdrCandidate = false;
    sony2fuji_file_kind detectedKind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container detectedContainer = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (sony2fuji_detect_file_kind(absolute.c_str(), nullptr, nullptr, &detectedKind, &detectedContainer) == SONY2FUJI_STATUS_OK) {
        if (detectedKind == SONY2FUJI_FILE_KIND_RASTER) {
            rasterCandidate = true;
            knownRaster = (detectedContainer != SONY2FUJI_FILE_CONTAINER_UNKNOWN) || rasterPath(absolute);
            hdrCandidate = (detectedContainer == SONY2FUJI_FILE_CONTAINER_JPEG ||
                            detectedContainer == SONY2FUJI_FILE_CONTAINER_HEIF) ||
                           (detectedContainer == SONY2FUJI_FILE_CONTAINER_UNKNOWN && hdrCandidatePath(absolute));
        } else if (detectedKind == SONY2FUJI_FILE_KIND_UNKNOWN) {
            if (detectedContainer == SONY2FUJI_FILE_CONTAINER_TIFF) {
                rasterCandidate = true;
            } else if (!rawPath(absolute)) {
                sniffImageSignature(absolute, rasterCandidate, hdrCandidate);
            }
        }
    } else {
        knownRaster = rasterPath(absolute);
        rasterCandidate = knownRaster;
        hdrCandidate = hdrCandidatePath(absolute);
    }
}

int handleInfoCommand(const AgentCommandOptions& opts) {
    if (opts.infoFile.empty() || !opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer ||
        opts.preview || opts.analyze || !opts.rawSamples.empty() || opts.seenEdge || !opts.lensDatabase.empty()) {
        return failCommand(opts, "invalid_argument", "--info <image> requires one input and no recipe");
    }
    const auto absolute = std::filesystem::absolute(std::filesystem::u8path(opts.infoFile)).lexically_normal().u8string();
    bool knownRaster = false, rasterCandidate = false, hdrCandidate = false;
    detectRasterOrHdrCandidate(absolute, knownRaster, rasterCandidate, hdrCandidate);
    if (rasterCandidate) {
        if (hdrCandidate) {
            auto hdr = hdrInitial<sony2fuji_hdr_source_info_v1>();
            auto diagnostic = hdrInitial<sony2fuji_hdr_diagnostic_v1>();
            const auto status = sony2fuji_hdr_probe(absolute.c_str(), &hdr, &diagnostic);
            if (status == SONY2FUJI_STATUS_OK) {
                static const char hex[] = "0123456789abcdef";
                std::string sha;
                sha.reserve(64);
                for (uint8_t byte : hdr.source_sha256) {
                    sha.push_back(hex[byte >> 4]);
                    sha.push_back(hex[byte & 15]);
                }
                Json result = {{"input_path", absolute}, {"input_type", "hdr_raster"},
                    {"identified_size", {{"width", hdr.width}, {"height", hdr.height}, {"orientation", hdr.orientation}}},
                    {"rendered_size", nullptr}, {"color_space", "extended_linear_srgb"}, {"bits_per_component", 32},
                    {"hdr_protocol", hdr.protocol}, {"content_headroom", hdr.content_headroom},
                    {"headroom_kind", hdr.headroom_kind}, {"source_sha256", sha},
                    {"camera", nullptr}, {"lens", nullptr}, {"capture", nullptr}, {"as_shot_white_balance", nullptr},
                    {"focus_point", {{"available", false}, {"status", "not_raw"}, {"source", "none"}, {"focus_mode", "unknown"},
                        {"oriented_source_size", (hdr.width > 0 && hdr.height > 0) ? Json{{"width", hdr.width}, {"height", hdr.height}} : Json(nullptr)},
                        {"point", nullptr}, {"box", nullptr}}}};
                std::cout << machineJson(envelope(opts.command, result)) << '\n';
                return 0;
            }
            if (diagnostic.reason != SONY2FUJI_HDR_REASON_NOT_HDR) {
                const std::string detail = hdrMemoryErrorDetail(diagnostic);
                return failCommand(opts, statusCode(status), detail.empty() ?
                    "HDR input rejected; diagnostic reason=" + std::to_string(diagnostic.reason) :
                    "HDR input rejected; " + detail, status);
            }
        }
        sony2fuji_buffer image{};
        const auto status = sony2fuji_load_display_image(absolute.c_str(), &image);
        if (status != SONY2FUJI_STATUS_OK && knownRaster)
            return failCommand(opts, statusCode(status), "Raster input requires a supported single-frame opaque SDR image", status);
        if (status == SONY2FUJI_STATUS_OK) {
            const Json result = {{"input_path", absolute}, {"input_type", "raster"},
                {"identified_size", {{"width", image.width}, {"height", image.height}, {"orientation", 1}}},
                {"rendered_size", nullptr}, {"color_space", "srgb"},
                {"bits_per_component", image.pixel_format == SONY2FUJI_PIXEL_RGBA16 ? 16 : 8},
                {"camera", nullptr}, {"lens", nullptr}, {"capture", nullptr}, {"as_shot_white_balance", nullptr},
                {"focus_point", {{"available", false}, {"status", "not_raw"}, {"source", "none"}, {"focus_mode", "unknown"},
                    {"oriented_source_size", (image.width > 0 && image.height > 0) ? Json{{"width", image.width}, {"height", image.height}} : Json(nullptr)},
                    {"point", nullptr}, {"box", nullptr}}}};
            sony2fuji_release_buffer(&image);
            std::cout << machineJson(envelope(opts.command, result)) << '\n';
            return 0;
        }
    }
    RawInfoResult inspected;
    {
        DiagnosticsToStderr diagnostics;
        inspected = inspectRawInfo(absolute);
    }
    if (inspected.status != SONY2FUJI_STATUS_OK)
        return failCommand(opts, statusCode(inspected.status), inspected.message, inspected.status);
    std::cout << machineJson(envelope(opts.command, inspected.result)) << '\n';
    return 0;
}

Json runBshDiagnosticsOnRgba16(
    const sony2fuji_buffer& buf,
    const std::vector<BshSampleQueryItem>& sampleQueries
) {
    sony2fuji_bsh_diagnosis diag{};
    diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    diag.struct_size = sizeof(diag);
    const auto dStatus = sony2fuji_diagnose_image(&buf, nullptr, &diag);
    if (dStatus != SONY2FUJI_STATUS_OK) {
        throw std::runtime_error("sony2fuji_diagnose_image failed");
    }
    std::vector<BshSampleEntry> samples;
    samples.reserve(sampleQueries.size());
    const float radiusNorm = 4.0f / static_cast<float>(std::max(buf.width, buf.height));
    for (const auto& qItem : sampleQueries) {
        sony2fuji_bsh_sample_query q{};
        q.version = SONY2FUJI_BSH_SAMPLE_VERSION;
        q.struct_size = sizeof(q);
        q.norm_x = qItem.normX;
        q.norm_y = qItem.normY;
        q.radius_norm = radiusNorm;
        q.reserved = 0;

        BshSampleEntry entry;
        entry.label = qItem.label;
        entry.normX = qItem.normX;
        entry.normY = qItem.normY;
        entry.result.version = SONY2FUJI_BSH_SAMPLE_VERSION;
        entry.result.struct_size = sizeof(entry.result);
        const auto sStatus = sony2fuji_sample_region_bsh(&buf, &q, &entry.result);
        if (sStatus != SONY2FUJI_STATUS_OK) {
            throw std::runtime_error("sony2fuji_sample_region_bsh failed");
        }
        samples.push_back(std::move(entry));
    }
    return Json::parse(bshDiagnosisToJsonString(diag, samples));
}

// 与编辑窗口 get_scopes 同名同义的指标；推导全部在核心，这里只取数。标签为 skin 的采样点按显式肤色探针处理。
Json runAgentScopesOnRgba16(const sony2fuji_buffer& buf, const std::vector<BshSampleQueryItem>& sampleQueries) {
    const auto require = [](sony2fuji_status status, const char* name) {
        if (status != SONY2FUJI_STATUS_OK) throw std::runtime_error(std::string(name) + " failed");
    };
    sony2fuji_bsh_diagnosis diag{};
    diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    diag.struct_size = sizeof(diag);
    require(sony2fuji_diagnose_image(&buf, nullptr, &diag), "sony2fuji_diagnose_image");
    std::vector<sony2fuji_agent_anchor_sample> anchors;
    for (const auto& query : sampleQueries) {
        sony2fuji_agent_probe_result probe{};
        probe.version = SONY2FUJI_AGENT_PROBE_VERSION;
        probe.struct_size = sizeof(probe);
        require(sony2fuji_sample_agent_probe(&buf, query.normX, query.normY, query.label == "skin", &probe),
            "sony2fuji_sample_agent_probe");
        anchors.push_back(probe.anchor);
    }
    // 直方图接口只收 8 位；窗口里统计的也是 8 位预览。
    std::vector<uint8_t> rgba8(size_t(buf.width) * buf.height * 4);
    for (uint32_t y = 0; y < buf.height; ++y) {
        const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(buf.data) + size_t(y) * buf.stride_bytes);
        for (size_t x = 0; x < size_t(buf.width) * 4; ++x) rgba8[size_t(y) * buf.width * 4 + x] = uint8_t((row[x] + 128u) / 257u);
    }
    sony2fuji_buffer image{};
    image.data = rgba8.data();
    image.size_bytes = rgba8.size();
    image.width = buf.width;
    image.height = buf.height;
    image.stride_bytes = buf.width * 4;
    image.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    std::vector<uint32_t> bins(3 * SONY2FUJI_AGENT_HISTOGRAM_BINS);
    uint32_t shadows = 0, highlights = 0;
    require(sony2fuji_analyze_image(&image, SONY2FUJI_GPU_OFF, bins.data(), &shadows, &highlights, nullptr), "sony2fuji_analyze_image");
    sony2fuji_agent_scopes scopes{};
    scopes.version = SONY2FUJI_AGENT_SCOPES_VERSION;
    scopes.struct_size = sizeof(scopes);
    require(sony2fuji_derive_agent_scopes(&diag, anchors.data(), uint32_t(anchors.size()), bins.data(), &scopes),
        "sony2fuji_derive_agent_scopes");
    const char* sources[] = {"none", "explicit_anchor", "probe_sample", "orange_hsl"};
    return {{"highlight_clip_pct", scopes.highlight_clip_pct}, {"shadow_clip_pct", scopes.shadow_clip_pct},
        {"oversat_pct", scopes.oversat_pct}, {"luma_mean", scopes.luma_mean},
        {"channel_clip_high_any_pct", scopes.channel_clip_high_any_pct},
        {"dynamic_spread", diag.dynamic_spread_p95_minus_p05}, {"mean_sat_pct", diag.mean_s_pct},
        {"p95_sat_pct", diag.p95_s_pct}, {"cast_hint", bshCastHintName(diag.cast_hint)},
        {"skin_anchor", {{"detected", scopes.skin_detected != 0}, {"source", sources[scopes.skin_source]},
            {"anchor_index", scopes.skin_anchor_index}, {"luma", scopes.skin_luma},
            {"hue_deg", scopes.skin_hue_deg}, {"saturation_pct", scopes.skin_saturation_pct},
            {"lightness_pct", scopes.skin_lightness_pct}, {"in_target_window", scopes.skin_in_target_window != 0}}},
        {"histogram", std::vector<uint32_t>(scopes.histogram, scopes.histogram + scopes.histogram_bin_count)}};
}

namespace {

int loadAndResolveRecipeFile(
    const AgentCommandOptions& opts,
    EditRecipe& recipe,
    std::filesystem::path& recipeDiskPath,
    bool& outHandledEarly
) {
    outHandledEarly = false;
    recipeDiskPath = std::filesystem::u8path(opts.recipeFile);
    std::ifstream file(recipeDiskPath, std::ios::binary);
    if (!file) return failCommand(opts, "io_error", "Cannot read recipe: " + opts.recipeFile, SONY2FUJI_STATUS_IO_ERROR);
    // 真正的长度上限由 parseEditRecipe 判断。这里只防止读进巨大的文件，要比它宽，否则合法的长文档会被截断。
    constexpr size_t kReadLimit = 64u * 1024u * 1024u;
    std::string document;
    std::vector<char> block(1024u * 1024u);
    while (document.size() < kReadLimit && (file.read(block.data(), static_cast<std::streamsize>(block.size())), file.gcount() > 0)) {
        document.append(block.data(), static_cast<size_t>(file.gcount()));
    }
    if (file.bad()) return failCommand(opts, "io_error", "Cannot read recipe: " + opts.recipeFile, SONY2FUJI_STATUS_IO_ERROR);
    std::string error;
    if (!parseEditRecipe(document, recipe, error)) return failCommand(opts, "invalid_recipe", error);
    if (recipe.hdr && !hdrAvailable()) {
        return failCommand(opts, "unsupported", "HDR requires macOS15/iOS18", SONY2FUJI_STATUS_UNSUPPORTED);
    }
    if (opts.printRecipe) {
        const auto normalized = serializeEditRecipe(recipe);
        std::cout << (opts.jsonOutput ? machineJson(envelope(opts.command, Json::parse(normalized))) + "\n" : normalized);
        outHandledEarly = true;
        return 0;
    }
    if (opts.printTransfer) {
        sony2fuji_blob payload{}, failure{};
        const auto status = sony2fuji_edit_recipe_to_transfer_payload_json(document.c_str(), &payload, &failure);
        auto take = [](sony2fuji_blob& blob) {
            std::string text = blob.data ? std::string(static_cast<const char*>(blob.data), blob.size_bytes) : "";
            sony2fuji_release_blob(&blob);
            return text;
        };
        const std::string payloadText = take(payload), failureText = take(failure);
        if (status != SONY2FUJI_STATUS_OK) {
            const Json reason = Json::parse(failureText, nullptr, false);
            const std::string message = reason.is_object() && reason.contains("reason")
                ? reason.value("reason", "") + ": " + reason.value("message", "")
                : std::string("Cannot build a transfer payload");
            return failCommand(opts, statusCode(status), message, status);
        }
        const Json transfer = Json::parse(payloadText);
        std::cout << (opts.jsonOutput ? machineJson(envelope(opts.command, transfer)) + "\n" : transfer.dump(2) + "\n");
        outHandledEarly = true;
        return 0;
    }
    const auto directory = std::filesystem::absolute(recipeDiskPath).parent_path();
    auto resolve = [&](std::string& value) {
        if (!value.empty()) value = (directory / std::filesystem::u8path(value)).lexically_normal().u8string();
    };
    resolve(recipe.inputPath);
    resolve(recipe.outputPath);
    resolve(recipe.lookPath);
    if (recipe.hdr) resolve(recipe.hdr->cameraProfilePath);
    if (recipe.inputProfile.source == EditInputProfileSource::DcpFile) resolve(recipe.inputProfile.path);
    if (recipe.schemaVersion == 7 && sony2fuji_is_normal_x3f(recipe.inputPath.c_str(), SONY2FUJI_X3F_NORMAL) == 0) {
        return failCommand(opts, "invalid_argument", "schema_version 7 requires an actual FOVb X3F source",
            SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    return 0;
}

int buildNeutralAnalyzeRecipe(const AgentCommandOptions& opts, EditRecipe& recipe) {
    const auto absPath = std::filesystem::absolute(std::filesystem::u8path(opts.inputFile)).lexically_normal();
    const std::string absolute = absPath.u8string();
    std::error_code fsErr;
    if (!std::filesystem::is_regular_file(absPath, fsErr) || fsErr) {
        return failCommand(opts, "io_error", "Cannot read input image: " + opts.inputFile, SONY2FUJI_STATUS_IO_ERROR);
    }
    bool unusedKnownRaster = false, rasterCandidate = false, hdrCandidate = false;
    detectRasterOrHdrCandidate(absolute, unusedKnownRaster, rasterCandidate, hdrCandidate);
    bool useHdr = false;
    if (rasterCandidate && hdrCandidate && hdrAvailable()) {
        auto hdrInfo = hdrInitial<sony2fuji_hdr_source_info_v1>();
        auto diag = hdrInitial<sony2fuji_hdr_diagnostic_v1>();
        const auto st = sony2fuji_hdr_probe(absolute.c_str(), &hdrInfo, &diag);
        if (st == SONY2FUJI_STATUS_OK) {
            useHdr = true;
        } else if (diag.reason != SONY2FUJI_HDR_REASON_NOT_HDR) {
            const std::string detail = hdrMemoryErrorDetail(diag);
            return failCommand(opts, statusCode(st), detail.empty() ?
                "HDR input rejected; diagnostic reason=" + std::to_string(diag.reason) :
                "HDR input rejected; " + detail, st);
        }
    }
    recipe.inputPath = absolute;
    recipe.outputFormat = SONY2FUJI_OUTPUT_PNG;
    recipe.outputLongEdge = opts.previewEdge;
    if (useHdr) {
        recipe.schemaVersion = 6;
        recipe.hdr.emplace();
        recipe.hdr->inputType = "hdr_raster";
        recipe.hdr->hdrOutput = false;
        recipe.hdr->processingVersion = SONY2FUJI_HDR_PROCESSING_VERSION;
    } else if (rasterCandidate) {
        recipe.schemaVersion = 5;
        recipe.processingVersion = SONY2FUJI_PROCESSING_BASIC_V5;
        recipe.rasterInput = true;
        recipe.exposureMode = SONY2FUJI_EXPOSURE_SENSOR;
        recipe.whiteBalanceMode = SONY2FUJI_WB_CAMERA;
    } else {
        const bool x3f = sony2fuji_is_normal_x3f(absolute.c_str(), SONY2FUJI_X3F_NORMAL) != 0 &&
            sony2fuji_x3f_available() != 0;
        recipe.schemaVersion = 29;
        recipe.x3fMode = x3f ? SONY2FUJI_X3F_NORMAL : SONY2FUJI_X3F_LEGACY;
        recipe.processingVersion = SONY2FUJI_PROCESSING_BASIC_V5;
        recipe.rasterInput = false;
        recipe.exposureMode = SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY;
        recipe.whiteBalanceMode = SONY2FUJI_WB_CAMERA;
        // 新 RAW 的默认彩色降噪，数值与 Shared/specs/adjustment-fields-v1.json 的 new_raw_default 一致；X3F 不带。
        auto extension = absPath.extension().u8string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
        if (extension != ".x3f" && sony2fuji_wavelet_denoise_available() != 0) {
            recipe.wavelet.enabled = 1;
            recipe.wavelet.luma = 0;
            recipe.wavelet.chroma = 10;
            recipe.wavelet.coarse = 0;
        }
    }
    return 0;
}

int validateOutputNoOverwrite(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    const std::filesystem::path& recipeDiskPath
) {
    const auto output = std::filesystem::u8path(recipe.outputPath);
    const auto overwrites = [&](const std::filesystem::path& source) {
        std::error_code identityError;
        return std::filesystem::equivalent(source, output, identityError) ||
            std::filesystem::weakly_canonical(source) == std::filesystem::weakly_canonical(output);
    };
    if (!opts.recipeFile.empty() && overwrites(recipeDiskPath))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the recipe", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    if (overwrites(std::filesystem::u8path(recipe.inputPath)))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the input", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    if (!recipe.lookPath.empty() && overwrites(std::filesystem::u8path(recipe.lookPath)))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the look", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    if (recipe.hdr && !recipe.hdr->cameraProfilePath.empty() && overwrites(std::filesystem::u8path(recipe.hdr->cameraProfilePath)))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the camera profile", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    if (recipe.inputProfile.source == EditInputProfileSource::DcpFile && !recipe.inputProfile.path.empty() &&
        overwrites(std::filesystem::u8path(recipe.inputProfile.path)))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the camera input profile", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    if (!opts.lensDatabase.empty() && overwrites(std::filesystem::u8path(opts.lensDatabase)))
        return failCommand(opts, "invalid_argument", "Output must not overwrite the lens database", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    return 0;
}

}

int prepareRenderRecipe(
    const AgentCommandOptions& opts,
    EditRecipe& recipe,
    std::filesystem::path& recipeDiskPath,
    bool& outHandledEarly
) {
    outHandledEarly = false;
    if (!opts.recipeFile.empty()) {
        const int rc = loadAndResolveRecipeFile(opts, recipe, recipeDiskPath, outHandledEarly);
        if (rc != 0 || outHandledEarly) return rc;
    } else {
        const int rc = buildNeutralAnalyzeRecipe(opts, recipe);
        if (rc != 0) return rc;
    }
    if (opts.preview) {
        recipe.outputPath = std::filesystem::absolute(std::filesystem::u8path(opts.previewFile)).lexically_normal().u8string();
        recipe.outputFormat = SONY2FUJI_OUTPUT_PNG;
        recipe.outputLongEdge = opts.previewEdge;
    } else if (opts.analyze) {
        recipe.outputLongEdge = opts.previewEdge;
    }
    if (opts.preview || !opts.analyze) {
        return validateOutputNoOverwrite(opts, recipe, recipeDiskPath);
    }
    return 0;
}

}
}
