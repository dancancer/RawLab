#include "agent_commands_internal.h"
#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <utility>

namespace sony2fuji {
namespace cli_detail {
namespace {

double rounded(double value, int decimals) {
    const double scale = std::pow(10.0, decimals);
    const double result = std::round(value * scale) / scale;
    return result == 0.0 ? 0.0 : result;
}

bool x3fPath(const std::string& path) {
    const auto extension = std::filesystem::u8path(path).extension();
    return extension == ".x3f" || extension == ".X3F";
}

// 新照片在编辑器里的起点：预览曝光基准、相机白平衡，X3F 用普通模式，其他 RAW 带轻微彩色降噪。
Json startingRecipe(const EditRecipe& neutral) {
    const bool normalX3f = neutral.x3fMode == SONY2FUJI_X3F_NORMAL && !neutral.rasterInput;
    Json recipe = {{"schema_version", neutral.rasterInput ? 24 : 29},
        {"processing", {{"family", "rawlab"},
            {"version", static_cast<int>(ProcessingVersion::BasicV5)}, {"quality", "standard"}}},
        {"input", {{"path", neutral.inputPath}, {"type", neutral.rasterInput ? "raster" : "raw"}}},
        {"edits", {{"exposure", {{"mode", neutral.rasterInput ? "sensor" : "preview_display"}}}}}};
    if (normalX3f) recipe["x3f_mode"] = "normal-v1";
    // 数值与 Shared/specs/adjustment-fields-v1.json 的 new_raw_default 一致。
    if (!neutral.rasterInput && !x3fPath(neutral.inputPath) && sony2fuji_wavelet_denoise_available() != 0)
        recipe["edits"]["denoise"] = {{"wavelet", {{"enabled", true}, {"luma", 0}, {"chroma", 10}, {"coarse", 0}}}};
    return recipe;
}

Json editsFromReport(const Json& starting, const AutoAdjustReport& report) {
    Json edits = starting;
    if (report.exposureEv != 0) edits["exposure"]["ev"] = rounded(report.exposureEv, 2);
    if (report.whiteBalance == AutoAdjustWhiteBalance::Temperature) {
        edits["white_balance"] = {{"mode", "temperature"},
            {"temperature_kelvin", std::round(report.temperature)}, {"tint", std::round(report.tint)}};
    } else if (report.whiteBalance == AutoAdjustWhiteBalance::Relative &&
               (report.temperature != 6500.0f || report.tint != 0.0f)) {
        edits["white_balance"] = {{"mode", "relative"},
            {"relative_temperature", std::round(report.temperature)}, {"relative_tint", std::round(report.tint)}};
    }
    Json tone = Json::object();
    if (report.contrast != 0) tone["contrast"] = rounded(1.0f + report.contrast, 2);
    if (report.highlights != 0) tone["highlights"] = rounded(-report.highlights, 2);  // 配方里正值压暗
    if (report.shadows != 0) tone["shadows"] = rounded(report.shadows, 2);
    if (report.blackPoint != 0) tone["black_point"] = rounded(report.blackPoint, 2);
    if (report.whitePoint != 0) tone["white_point"] = rounded(report.whitePoint, 2);
    if (!tone.empty()) edits["tone"] = std::move(tone);
    if (report.vibrance != 0) edits["color"] = {{"vibrance", rounded(report.vibrance, 2)}};
    return edits;
}

Json reportJson(const AutoAdjustReport& report) {
    Json notes = Json::array();
    for (const auto& note : report.notes) {
        notes.push_back({{"field", note.field}, {"confidence", rounded(note.confidence, 2)},
            {"reason_code", note.reasonCode}, {"reason", note.reason}});
    }
    return {{"notes", std::move(notes)},
        {"metering", {{"median_ev", rounded(report.medianEv, 2)},
            {"key_ev", rounded(report.keyEv, 2)}, {"top_ev", rounded(report.topEv, 2)},
            {"scene_luminance_log2", report.sceneLuminanceKnown ? Json(rounded(report.sceneLuminanceLog2, 2)) : Json(nullptr)},
            {"scene_luminance_exact", report.sceneLuminanceExact},
            {"dimness", rounded(report.dimness, 2)}, {"ambience", rounded(report.ambience, 2)},
            {"dark_share", rounded(report.darkShare, 3)}, {"bright_share", rounded(report.brightShare, 3)},
            {"near_white_share", rounded(report.nearWhiteShare, 3)}}}};
}

int failRender(const AgentCommandOptions& opts, sony2fuji_status status, const std::string& detail) {
    return failCommand(opts, statusCode(status),
        detail.empty() ? std::string(sony2fuji_status_message(status)) : detail, status);
}

// 提亮一档等于感光度翻倍。只去彩色噪点，亮度颗粒带着细节，留着。
bool needsColorDenoise(const std::string& path, float exposureEv) {
    constexpr float kNoisyIso = 2500.0f;
    RawIdentificationMetadata metadata;
    if (RAWProcessor::inspectIdentificationMetadata(path, metadata) != ErrorCode::Success) return false;
    return std::isfinite(metadata.iso) && metadata.iso * std::exp2(std::max(0.0f, exposureEv)) >= kNoisyIso;
}

sony2fuji_status estimate(const AgentCommandOptions& opts, const EditRecipe& recipe, AutoAdjustScene scene,
    WorkerSessionState& worker, AutoAdjustReport& report, std::string& sourceError) {
    DiagnosticsToStderr diagnostics;
    auto status = worker.ensureSession(opts.lensDatabase, opts.hasGpuOverride, opts.gpuMode);
    if (status == SONY2FUJI_STATUS_OK) {
        status = worker.disableAiIfNeeded();
    }
    if (status == SONY2FUJI_STATUS_OK) {
        status = sony2fuji_apply_params(worker.session, serializeEditRecipe(recipe).c_str());
    }
    if (status != SONY2FUJI_STATUS_OK) return status;
    auto request = recipe.toRequest();
    request.output_target = SONY2FUJI_TARGET_BUFFER;
    request.output_format = SONY2FUJI_OUTPUT_RGBA8;
    request.output_path = nullptr;
    OwnedFfiBuffer decoded;
    if (recipe.rasterInput) {
        status = sony2fuji_load_display_image(recipe.inputPath.c_str(), &decoded.value);
        if (status != SONY2FUJI_STATUS_OK) return status;
        request.input_pixels = decoded.value.data;
        request.input_width = decoded.value.width;
        request.input_height = decoded.value.height;
        request.input_pixel_format = decoded.value.pixel_format;
        request.input_color_space = SONY2FUJI_COLOR_SRGB;
        request.input_is_linear = 0;
    }
    status = sessionEstimateAutoAdjust(worker.session, &request, scene, report);
    if (status != SONY2FUJI_STATUS_OK) sourceError = sony2fuji_session_x3f_error(worker.session);
    return status;
}

}

int handleAutoAdjustCommand(const AgentCommandOptions& opts, WorkerSessionState* workerSession) {
    if (opts.autoAdjustFile.empty())
        return failCommand(opts, "invalid_argument", "--auto-adjust requires an image path");
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer || opts.analyze ||
        !opts.rawSamples.empty() || !opts.lensDatabase.empty() || opts.hasAnyAiFlag() || (opts.seenEdge && !opts.preview) ||
        (opts.preview && opts.previewFile.empty())) {
        return failCommand(opts, "invalid_argument",
            "--auto-adjust takes one image, optional --scene, --gpu, and --preview <file> with --long-edge");
    }
    AutoAdjustScene scene = AutoAdjustScene::Auto;
    if (!opts.autoAdjustScene.empty() && !parseAutoAdjustScene(opts.autoAdjustScene, scene)) {
        return failCommand(opts, "invalid_argument",
            "--scene must be one of: auto, night, sunset, silhouette, snow, stage, high_key, low_key, backlit");
    }
    auto neutralOpts = opts;
    neutralOpts.inputFile = opts.autoAdjustFile;
    neutralOpts.analyze = !opts.preview;
    EditRecipe neutral;
    std::filesystem::path unusedDiskPath;
    bool handledEarly = false;
    if (const int rc = prepareRenderRecipe(neutralOpts, neutral, unusedDiskPath, handledEarly); rc != 0) return rc;
    if (neutral.hdr) {
        return failCommand(opts, "unsupported", "Auto adjust does not cover HDR images", SONY2FUJI_STATUS_UNSUPPORTED);
    }
    const Json starting = startingRecipe(neutral);
    const auto parse = [&](const Json& edits, EditRecipe& recipe) {
        Json document = starting;
        document["edits"] = edits;
        document["output"] = {{"path", opts.preview ? neutral.outputPath : "unused.png"}, {"format", "png"}};
        std::string error;
        if (!parseEditRecipe(document.dump(), recipe, error)) throw std::runtime_error("Auto adjust recipe rejected: " + error);
        recipe.outputLongEdge = neutral.outputLongEdge;
    };

    WorkerSessionState ownSession;
    WorkerSessionState& worker = workerSession ? *workerSession : ownSession;
    EditRecipe recipe;
    parse(starting["edits"], recipe);
    AutoAdjustReport report;
    std::string sourceError;
    const auto started = std::chrono::steady_clock::now();
    auto status = estimate(opts, recipe, scene, worker, report, sourceError);
    if (status == SONY2FUJI_STATUS_UNSUPPORTED && sourceError.empty())
        sourceError = "Nothing to meter: the image is almost entirely black, or its format is not supported";
    if (status != SONY2FUJI_STATUS_OK) return failRender(opts, status, sourceError);
    Json edits = editsFromReport(starting["edits"], report);
    if (edits.contains("denoise") && needsColorDenoise(neutral.inputPath, report.exposureEv)) {
        Json denoised = edits;
        denoised["denoise"] = {{"chroma_mode", 1}, {"wavelet", {{"enabled", true}, {"luma", 0}, {"chroma", 30}, {"coarse", 50}}}};
        parse(denoised, recipe);
        DiagnosticsToStderr diagnostics;
        // 有的平台没有编进彩色降噪，引擎不收这份配方，就保留起点的轻微降噪。
        if (sony2fuji_apply_params(worker.session, serializeEditRecipe(recipe).c_str()) == SONY2FUJI_STATUS_OK) {
            edits = std::move(denoised);
            report.notes.push_back({"denoise", .8f, "high_iso", "感光度高或提亮较多，去掉彩色噪点，保留颗粒"});
        }
    }
    Json result = reportJson(report);
    result["elapsed_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    result["as_shot_white_balance"] = nullptr;
    if (report.asShotTemperature > 0) {
        result["as_shot_white_balance"] = {{"temperature_kelvin", std::round(report.asShotTemperature)},
            {"tint", std::round(report.asShotTint)}};
    }
    result["scene_hint"] = opts.autoAdjustScene.empty() ? "auto" : opts.autoAdjustScene;
    result["changed"] = edits != starting["edits"];
    result["edits"] = edits;
    result["recipe"] = starting;
    result["recipe"]["edits"] = edits;

    if (opts.preview) {
        parse(edits, recipe);
        OwnedFfiBuffer unused;
        Json lens = nullptr;
        Json unusedCs = nullptr;
        AiRenderOutcome unusedAi;
        status = executeSdrRender(neutralOpts, recipe, &worker, unused, lens, unusedCs, unusedAi, sourceError);
        if (status != SONY2FUJI_STATUS_OK) return failRender(opts, status, sourceError);
        uint32_t width = 0, height = 0;
        if (!readPngSize(recipe.outputPath, width, height))
            return failCommand(opts, "output_io_error", "Cannot inspect written preview", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
        result["preview"] = {{"output_path", recipe.outputPath}, {"width", width}, {"height", height}};
    }
    if (opts.jsonOutput) std::cout << machineJson(envelope(opts.command, result)) << '\n';
    else std::cout << result.dump(2) << '\n';
    return 0;
}

}
}
