#include "agent_commands.h"
#include "sony2fuji/pixel_limits.h"
#include "bsh_cli_report.h"
#include "ipc_takeover_client.h"
#include "raw_info.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/gui_store.h"
#include "sony2fuji/worker_session.h"
#include "nlohmann/json.hpp"
#include <filesystem>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>
#include <algorithm>
#include <cctype>

namespace sony2fuji {
namespace {
using Json = nlohmann::json;

const char* statusCode(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_OK: return "ok";
        case SONY2FUJI_STATUS_INVALID_ARGUMENT: return "invalid_argument";
        case SONY2FUJI_STATUS_UNSUPPORTED: return "unsupported";
        case SONY2FUJI_STATUS_IO_ERROR: return "io_error";
        case SONY2FUJI_STATUS_PROCESSING_ERROR: return "processing_error";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "out_of_memory";
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR: return "output_io_error";
        case SONY2FUJI_STATUS_CANCELLED: return "cancelled";
        case SONY2FUJI_STATUS_AI_NOT_READY: return "ai_not_ready";
        case SONY2FUJI_STATUS_LICENSE_REQUIRED: return "license_required";
    }
    return "processing_error";
}

const char* formatName(sony2fuji_output_format format) {
    switch (format) {
        case SONY2FUJI_OUTPUT_PNG: return "png";
        case SONY2FUJI_OUTPUT_DNG: return "dng";
        case SONY2FUJI_OUTPUT_TIFF: return "tiff";
        default: return "jpeg";
    }
}

Json envelope(const std::string& command, const Json& result, const Json& error = nullptr) {
    return {{"protocol_version", 1}, {"command", command}, {"ok", error.is_null()},
            {"result", result}, {"error", error}};
}

std::string machineJson(const Json& value) {
    // Invalid bytes in an argv/OS diagnostic still produce a valid JSON error.
    return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

bool parseStrictJsonObjectCli(const std::string& rawBytes, Json& outJson, std::string& outError) {
    if (rawBytes.find('\0') != std::string::npos) {
        outError = "Snapshot request must not contain NUL bytes";
        return false;
    }
    struct StrictJsonSax final : public Json::json_sax_t {
        struct Frame {
            bool isObject = false;
            std::unordered_set<std::string> keys;
        };
        std::vector<Frame> stack;
        std::string errorMessage;

        bool null() override { return true; }
        bool boolean(bool) override { return true; }
        bool number_integer(number_integer_t) override { return true; }
        bool number_unsigned(number_unsigned_t) override { return true; }
        bool number_float(number_float_t val, const string_t&) override {
            if (!std::isfinite(val)) {
                errorMessage = "Snapshot request contains non-finite numbers";
                return false;
            }
            return true;
        }
        bool string(string_t&) override { return true; }
        bool binary(binary_t&) override { return true; }
        bool start_object(std::size_t) override {
            stack.push_back(Frame{true, {}});
            return true;
        }
        bool key(string_t& val) override {
            if (stack.empty() || !stack.back().isObject) {
                errorMessage = "Malformed JSON object key";
                return false;
            }
            if (!stack.back().keys.insert(val).second) {
                errorMessage = "Duplicate JSON keys are forbidden";
                return false;
            }
            return true;
        }
        bool end_object() override {
            if (!stack.empty()) stack.pop_back();
            return true;
        }
        bool start_array(std::size_t) override {
            stack.push_back(Frame{false, {}});
            return true;
        }
        bool end_array() override {
            if (!stack.empty()) stack.pop_back();
            return true;
        }
        bool parse_error(std::size_t, const std::string&, const Json::exception& ex) override {
            if (errorMessage.empty()) {
                errorMessage = ex.what();
            }
            return false;
        }
    };

    StrictJsonSax sax;
    if (!Json::sax_parse(rawBytes, &sax)) {
        outError = sax.errorMessage.empty() ? "Snapshot request must be valid JSON" : sax.errorMessage;
        return false;
    }
    Json parsed = Json::parse(rawBytes, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        outError = "Snapshot request must be a JSON object";
        return false;
    }
    outJson = std::move(parsed);
    return true;
}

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

bool rasterPath(const std::string& path) {
    auto extension = std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    return extension == ".jpg" || extension == ".jpeg" || extension == ".png" || extension == ".tif" ||
        extension == ".tiff" || extension == ".heif" || extension == ".heic" || extension == ".hif";
}

bool rawPath(const std::string& path) {
    auto extension = std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    // 与 Mac 文件库的 RAW 后缀表一致，避免把 TIFF 结构 RAW 的 IFD0 缩略图当作原图。
    static const char* extensions[] = {".arw", ".arq", ".dng", ".nef", ".nrw", ".cr2", ".cr3", ".crw", ".raf",
        ".rw2", ".rwl", ".orf", ".pef", ".srw", ".raw", ".3fr", ".fff", ".iiq", ".mos", ".srf", ".sr2",
        ".mrw", ".kdc", ".dcr", ".erf", ".x3f"};
    for (const auto* candidate : extensions)
        if (extension == candidate) return true;
    return false;
}

bool hdrAvailable() {
#if defined(__APPLE__)
    if (__builtin_available(macOS 15.0,iOS 18.0,*)) return true;
#else
    return true;
#endif
    return false;
}

bool hdrCandidatePath(const std::string& path) {
    auto extension=std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char c) { return std::tolower(c); });
    return extension==".jpg" || extension==".jpeg" || extension==".heif" || extension==".heic" || extension==".hif";
}

void sniffImageSignature(const std::string& absolute, bool& rasterCandidate, bool& hdrCandidate) {
    std::ifstream file(std::filesystem::u8path(absolute), std::ios::binary);
    char signature[12]{};
    file.read(signature, sizeof(signature));
    const auto length = file.gcount();
    const bool jpeg = length >= 2 && static_cast<unsigned char>(signature[0]) == 0xff && static_cast<unsigned char>(signature[1]) == 0xd8;
    const bool heif = length >= 12 && std::string(signature + 4, 4) == "ftyp" &&
        (std::string(signature + 8, 4) == "heic" || std::string(signature + 8, 4) == "heix" ||
         std::string(signature + 8, 4) == "hevc" || std::string(signature + 8, 4) == "hevx" ||
         std::string(signature + 8, 4) == "mif1" || std::string(signature + 8, 4) == "msf1" ||
         std::string(signature + 8, 4) == "heif");
    const bool png = length >= 8 && std::string(signature, 8) == std::string("\x89PNG\r\n\x1a\n", 8);
    const bool tiff = length >= 4 &&
        ((signature[0] == 'I' && signature[1] == 'I' && (signature[2] == 42 || signature[2] == 43) && signature[3] == 0) ||
         (signature[0] == 'M' && signature[1] == 'M' && signature[2] == 0 && (signature[3] == 42 || signature[3] == 43)));
    hdrCandidate = jpeg || heif;
    rasterCandidate = hdrCandidate || png || tiff;
}

template<class T> T hdrInitial() { T value{}; value.version=1; value.struct_size=sizeof(value); return value; }
struct HDRPair {
    sony2fuji_hdr_image_pair_v1 value=hdrInitial<sony2fuji_hdr_image_pair_v1>();
    ~HDRPair() { sony2fuji_hdr_release_pair(&value); }
};
struct OwnedFfiBuffer {
    sony2fuji_buffer value{};
    OwnedFfiBuffer() = default;
    OwnedFfiBuffer(const OwnedFfiBuffer&) = delete;
    OwnedFfiBuffer& operator=(const OwnedFfiBuffer&) = delete;
    OwnedFfiBuffer(OwnedFfiBuffer&& other) noexcept : value(other.value) {
        other.value = {};
    }
    OwnedFfiBuffer& operator=(OwnedFfiBuffer&& other) noexcept {
        if (this != &other) {
            sony2fuji_release_buffer(&value);
            value = other.value;
            other.value = {};
        }
        return *this;
    }
    ~OwnedFfiBuffer() { sony2fuji_release_buffer(&value); }
};
struct HDRCommandResult {
    sony2fuji_status status=SONY2FUJI_STATUS_OK;
    sony2fuji_hdr_diagnostic_v1 diagnostic=hdrInitial<sony2fuji_hdr_diagnostic_v1>();
    float sourceHeadroom=0,editedHeadroom=0;
    OwnedFfiBuffer sdrRgba16{};
    std::string error;
};

struct WorkerSessionState {
    sony2fuji_session* session = nullptr;
    bool hasLensDatabase = false;
    std::string lensDatabase;
    bool hasGpuOverride = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;

    WorkerSessionState() = default;
    WorkerSessionState(const WorkerSessionState&) = delete;
    WorkerSessionState& operator=(const WorkerSessionState&) = delete;
    ~WorkerSessionState() { reset(); }

    void reset() noexcept {
        if (session) {
            sony2fuji_session_destroy(session);
            session = nullptr;
        }
        hasLensDatabase = false;
        lensDatabase.clear();
        hasGpuOverride = false;
        gpuMode = SONY2FUJI_GPU_AUTO;
    }

    sony2fuji_status ensureSession(
        const std::string& requestedLensDb,
        bool requestedHasGpu,
        sony2fuji_gpu_mode requestedGpuMode
    ) {
        if (session && ((hasLensDatabase && requestedLensDb.empty()) || (hasGpuOverride && !requestedHasGpu))) {
            reset();
        }
        if (!session) {
            const auto status = sony2fuji_session_create(&session);
            if (status != SONY2FUJI_STATUS_OK) {
                session = nullptr;
                return status;
            }
            workerSessionRetainCachesAcrossExactRender(session, true);
        }
        if (requestedHasGpu && (!hasGpuOverride || gpuMode != requestedGpuMode)) {
            sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cfg), requestedGpuMode};
            const auto status = sony2fuji_session_set_gpu_config(session, &cfg);
            if (status != SONY2FUJI_STATUS_OK) return status;
            hasGpuOverride = true;
            gpuMode = requestedGpuMode;
        }
        if (!requestedLensDb.empty() && (!hasLensDatabase || lensDatabase != requestedLensDb)) {
            const auto status = sony2fuji_session_set_lens_database(session, requestedLensDb.c_str());
            if (status != SONY2FUJI_STATUS_OK) return status;
            hasLensDatabase = true;
            lensDatabase = requestedLensDb;
        }
        return SONY2FUJI_STATUS_OK;
    }
};

std::string hdrMemoryErrorDetail(const sony2fuji_hdr_diagnostic_v1& diagnostic) {
    if (diagnostic.reason != SONY2FUJI_HDR_REASON_OUT_OF_MEMORY) return {};
    uint64_t needed = 0;
    uint64_t available = 0;
    if (!sony2fuji_hdr_get_last_memory_shortfall(&needed, &available)) {
        return "not enough memory; try SDR export or a smaller size";
    }
    char neededBuf[64]{};
    char availableBuf[64]{};
    if (sony2fuji_hdr_format_memory_pair(needed, available, neededBuf, sizeof(neededBuf),
            availableBuf, sizeof(availableBuf)) != SONY2FUJI_STATUS_OK) {
        return "not enough memory; try SDR export or a smaller size";
    }
    return std::string("needs ") + neededBuf + " but only " + availableBuf +
        " is available; try SDR export or a smaller size";
}

HDRCommandResult renderHDR(
    const EditRecipe& recipe,
    bool preview,
    bool analyze,
    const std::string& lensDatabase,
    WorkerSessionState* workerSession,
    bool hasGpuOverride,
    sony2fuji_gpu_mode gpuMode
) {
    HDRCommandResult result;
    HDRPair source,edited;
    const auto& settings=*recipe.hdr;
    std::unique_ptr<sony2fuji_session,decltype(&sony2fuji_session_destroy)> ownedSession(nullptr,sony2fuji_session_destroy);
    sony2fuji_session* sessionPtr=nullptr;
    const std::string requiredLensDb=(settings.inputType=="raw") ? lensDatabase : std::string();
    if (workerSession) {
        result.status=workerSession->ensureSession(requiredLensDb,hasGpuOverride,gpuMode);
        sessionPtr=workerSession->session;
    } else {
        sony2fuji_session* pointer=nullptr;
        result.status=sony2fuji_session_create(&pointer);
        ownedSession.reset(pointer);
        sessionPtr=ownedSession.get();
        if (result.status==SONY2FUJI_STATUS_OK && hasGpuOverride) {
            sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION,sizeof(cfg),gpuMode};
            result.status=sony2fuji_session_set_gpu_config(sessionPtr,&cfg);
        }
        if (result.status==SONY2FUJI_STATUS_OK && !requiredLensDb.empty())
            result.status=sony2fuji_session_set_lens_database(sessionPtr,requiredLensDb.c_str());
    }
    if (result.status!=SONY2FUJI_STATUS_OK) return result;
    // 编辑参数只经 canonical 配方 JSON 进入 HDR 核心，不再拼冻结的 sony2fuji_hdr_request_v* 嵌套结构。
    // 输出路径与格式不参与 HDR 渲染参数；`--input --analyze` 的内存配方没有输出路径，且 schema 6
    // 只能序列化 hdr_jpeg，这里只为通过序列化校验补占位。
    EditRecipe stateSource = recipe;
    if (stateSource.outputPath.empty()) stateSource.outputPath = "unused-analyze.png";
    if (stateSource.schemaVersion < 14) stateSource.hdr->hdrOutput = true;
    std::string editState;
    try {
        editState = serializeEditRecipe(stateSource);
    } catch (const std::invalid_argument& error) {
        // 已解析的配方原样回写不会失败；能失败的只有 CLI 改写的字段（如 --long-edge 超出 1..65535），
        // 核心对同样的值返回参数错误，这里保持 invalid_argument 状态码，并给出具体字段。
        result.status=SONY2FUJI_STATUS_INVALID_ARGUMENT;
        result.error=error.what();
        return result;
    }
    auto execOptions = hdrInitial<sony2fuji_hdr_render_options_v1>();
    execOptions.intent = SONY2FUJI_INTENT_FINAL;
    execOptions.long_edge = recipe.outputLongEdge;
    if (settings.inputType=="proraw" && settings.hdrOutput && !preview && !analyze) {
        auto info=hdrInitial<sony2fuji_hdr_source_info_v1>();
        result.status=sony2fuji_hdr_probe_proraw(recipe.inputPath.c_str(),&info,&result.diagnostic);
        if (result.status!=SONY2FUJI_STATUS_OK) { result.error=hdrMemoryErrorDetail(result.diagnostic); return result; }
        auto config=hdrInitial<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality=recipe.jpegQuality; config.base_color=settings.baseColor;
        config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP; config.metadata_source_path=recipe.inputPath.c_str();
        // 全零 source_sha256：导出内部在 validate 单次读取时自采冻结摘要，CLI 不再前置扫盘（C-10）。
        auto streamed=hdrInitial<sony2fuji_hdr_stream_result_v1>();
        const auto temporary=std::filesystem::temp_directory_path().u8string();
        result.status=sony2fuji_hdr_export_proraw_json(sessionPtr,recipe.inputPath.c_str(),
            &execOptions,editState.c_str(),&config,1,temporary.c_str(),recipe.outputPath.c_str(),&streamed,&result.diagnostic);
        if (result.status!=SONY2FUJI_STATUS_OK) result.error=hdrMemoryErrorDetail(result.diagnostic);
        result.sourceHeadroom=streamed.source_headroom; result.editedHeadroom=streamed.edited_headroom;
        return result;
    }
    auto options=hdrInitial<sony2fuji_hdr_decode_options_v1>(); options.intent=SONY2FUJI_INTENT_FINAL;
    const bool directExport = !preview && !analyze;
    const bool cameraRAW = settings.inputType=="raw";
    const bool rasterDirectHdr = directExport && settings.hdrOutput && !cameraRAW && settings.inputType!="proraw";
    auto fallbackRasterStream = [&](const uint8_t* sha256) {
        sony2fuji_hdr_release_pair(&source.value);
        auto config=hdrInitial<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality=recipe.jpegQuality; config.base_color=recipe.hdr->baseColor;
        config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
        config.metadata_source_path=recipe.inputPath.c_str();
        if (sha256) std::copy_n(sha256, 32, config.source_sha256);
        auto streamed=hdrInitial<sony2fuji_hdr_stream_result_v1>();
        const auto temporary=std::filesystem::temp_directory_path().u8string();
        result.status=sony2fuji_hdr_export_raster_stream_json(sessionPtr,recipe.inputPath.c_str(),
            &execOptions,editState.c_str(),&config,1,temporary.c_str(),recipe.outputPath.c_str(),&streamed,&result.diagnostic);
        if (result.status!=SONY2FUJI_STATUS_OK) result.error=hdrMemoryErrorDetail(result.diagnostic);
        result.sourceHeadroom=streamed.source_headroom; result.editedHeadroom=streamed.edited_headroom;
    };
    if (cameraRAW) {
        // 相机显影（白平衡、镜头、相机配置）随配方 JSON 的 input.camera_development 传入。
        result.status = directExport
            ? sony2fuji_hdr_decode_camera_raw_lazy_json(sessionPtr,recipe.inputPath.c_str(),
                &options,editState.c_str(),&source.value,&result.diagnostic)
            : sony2fuji_hdr_decode_camera_raw_json(sessionPtr,recipe.inputPath.c_str(),
                &options,editState.c_str(),&source.value,&result.diagnostic);
    } else if (settings.inputType=="proraw") {
        const auto temporary=std::filesystem::temp_directory_path().u8string();
        result.status=sony2fuji_hdr_decode_proraw(sessionPtr,recipe.inputPath.c_str(),&options,temporary.c_str(),&source.value,&result.diagnostic);
    } else result.status=sony2fuji_hdr_decode(recipe.inputPath.c_str(),&options,&source.value,&result.diagnostic);
    if (result.status!=SONY2FUJI_STATUS_OK) {
        if (rasterDirectHdr && (result.status==SONY2FUJI_STATUS_OUT_OF_MEMORY ||
                                result.diagnostic.reason==SONY2FUJI_HDR_REASON_OUT_OF_MEMORY)) {
            fallbackRasterStream(nullptr);
            return result;
        }
        result.error=hdrMemoryErrorDetail(result.diagnostic);
        return result;
    }
    // 与客户端一致：相机 RAW 和 ProRAW 渲染型 DNG 不读原片元数据；
    // 跨平台元数据读取只认增益图和 ProRAW 容器，传入 NEF/CR3 等会让导出失败。
    uint8_t sourceSha256[32]{};
    std::copy_n(source.value.source_sha256, 32, sourceSha256);
    if (directExport) {
        result.sourceHeadroom = source.value.source_headroom;
        if (!settings.hdrOutput) {
            auto config=hdrInitial<sony2fuji_hdr_sdr_export_config_v1>();
            config.output_format=recipe.outputFormat; config.quality=recipe.jpegQuality;
            const bool proRAWDNG=settings.inputType=="proraw" && config.output_format==SONY2FUJI_OUTPUT_DNG;
            config.metadata_source_path=cameraRAW || proRAWDNG ? nullptr : recipe.inputPath.c_str();
            std::copy_n(sourceSha256,32,config.source_sha256);
            result.status=sony2fuji_hdr_render_export_sdr_json(sessionPtr,&source.value,&execOptions,
                editState.c_str(),&config,recipe.outputPath.c_str(),&result.diagnostic);
        } else {
            auto config=hdrInitial<sony2fuji_hdr_export_config_v1>();
            config.jpeg_quality=recipe.jpegQuality; config.base_color=recipe.hdr->baseColor;
            config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
            config.metadata_source_path=cameraRAW ? nullptr : recipe.inputPath.c_str();
            std::copy_n(sourceSha256,32,config.source_sha256);
            result.status=sony2fuji_hdr_render_export_jpeg_json(sessionPtr,&source.value,&execOptions,
                editState.c_str(),&config,recipe.outputPath.c_str(),&result.editedHeadroom,&result.diagnostic);
            if (rasterDirectHdr && (result.status==SONY2FUJI_STATUS_OUT_OF_MEMORY ||
                                    result.diagnostic.reason==SONY2FUJI_HDR_REASON_OUT_OF_MEMORY)) {
                fallbackRasterStream(sourceSha256);
                return result;
            }
        }
        if (result.status!=SONY2FUJI_STATUS_OK) result.error=hdrMemoryErrorDetail(result.diagnostic);
        return result;
    }
    result.status=sony2fuji_hdr_render_json(sessionPtr,&source.value,&execOptions,editState.c_str(),&edited.value,&result.diagnostic);
    if (result.status!=SONY2FUJI_STATUS_OK) { result.error=hdrMemoryErrorDetail(result.diagnostic); return result; }
    sony2fuji_hdr_release_pair(&source.value);
    result.sourceHeadroom=edited.value.source_headroom; result.editedHeadroom=edited.value.hdr.content_headroom;
    if (analyze) {
        result.status = sony2fuji_hdr_encode_rgba16(&edited.value.sdr, &result.sdrRgba16.value);
        if (result.status != SONY2FUJI_STATUS_OK) {
            return result;
        }
    }
    if (analyze && !preview) {
        return result;
    }
    if (preview || !settings.hdrOutput) {
        auto config=hdrInitial<sony2fuji_hdr_sdr_export_config_v1>();
        config.output_format=preview ? SONY2FUJI_OUTPUT_PNG : recipe.outputFormat; config.quality=recipe.jpegQuality;
        const bool proRAWDNG=settings.inputType=="proraw" && config.output_format==SONY2FUJI_OUTPUT_DNG;
        config.metadata_source_path=cameraRAW || proRAWDNG ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256,32,config.source_sha256);
        result.status=sony2fuji_hdr_export_sdr(&edited.value,&config,recipe.outputPath.c_str(),&result.diagnostic);
    } else {
        auto config=hdrInitial<sony2fuji_hdr_export_config_v1>();
        config.jpeg_quality=recipe.jpegQuality; config.base_color=recipe.hdr->baseColor;
        config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
        config.metadata_source_path=cameraRAW ? nullptr : recipe.inputPath.c_str();
        std::copy_n(sourceSha256,32,config.source_sha256);
        result.status=sony2fuji_hdr_export_jpeg(&edited.value,&config,recipe.outputPath.c_str(),&result.diagnostic);
    }
    if (result.status!=SONY2FUJI_STATUS_OK) result.error=hdrMemoryErrorDetail(result.diagnostic);
    return result;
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

// Core diagnostics must not contaminate the machine-readable stdout document.
class DiagnosticsToStderr {
public:
    DiagnosticsToStderr() : previous_(std::cout.rdbuf(std::cerr.rdbuf())) {}
    ~DiagnosticsToStderr() { std::cout.rdbuf(previous_); }
private:
    std::streambuf* previous_;
};

int runAgentCommand(int argc, char* argv[], WorkerSessionState* workerSession) {
    bool jsonOutput = false, capabilities = false, printRecipe = false, printTransfer = false;
    bool info = false, preview = false, analyze = false;
    bool savePreset = false, syncPhotoEdit = false, takeover = false;
    bool snapshotsList = false, snapshotsCreate = false, snapshotsGet = false;
    bool snapshotsRename = false, snapshotsDelete = false;
    bool xmpOverwrite = false;
    std::string recipeFile, inputFile, infoFile, previewFile, lensDatabase, requestFile;
    std::string importXmpFile, outputLookFile, xmpName, xmpDataDir;
    std::string probeInputProfileFile, listDngProfilesFile;
    std::string takeoverWindowId, takeoverMethod, takeoverIpcDir;
    std::string cliSourceKind, cliSourceNote, cliSnapshotSessionId, cliSnapshotName;
    std::optional<int64_t> cliSourceTimestampMs;
    std::optional<bool> cliAutoSnapshot;
    std::vector<std::string> rawSamples;
    uint32_t previewEdge = 1280;
    bool hasGpuOverride = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        jsonOutput |= arg == "--json";
        capabilities |= arg == "--capabilities";
        printRecipe |= arg == "--print-recipe";
        printTransfer |= arg == "--print-transfer";
        info |= arg == "--info";
        preview |= arg == "--preview";
        analyze |= arg == "--analyze";
        savePreset |= arg == "--save-preset";
        syncPhotoEdit |= arg == "--sync-photo-edit";
        takeover |= arg == "--takeover";
        snapshotsList |= arg == "--snapshots-list";
        snapshotsCreate |= arg == "--snapshots-create";
        snapshotsGet |= arg == "--snapshots-get";
        snapshotsRename |= arg == "--snapshots-rename";
        snapshotsDelete |= arg == "--snapshots-delete";
        xmpOverwrite |= arg == "--overwrite";
        if (arg == "--import-xmp" && importXmpFile.empty() && i + 1 < argc) importXmpFile = argv[++i];
        if (arg == "--probe-input-profile" && probeInputProfileFile.empty() && i + 1 < argc) probeInputProfileFile = argv[++i];
        if (arg == "--list-dng-profiles" && listDngProfilesFile.empty() && i + 1 < argc) listDngProfilesFile = argv[++i];
    }
    const bool isImportXmp = !importXmpFile.empty() || [&]() {
        for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == "--import-xmp") return true;
        return false;
    }();
    const bool isProbeInputProfile = !probeInputProfileFile.empty() || [&]() {
        for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == "--probe-input-profile") return true;
        return false;
    }();
    const bool isListDngProfiles = !listDngProfilesFile.empty() || [&]() {
        for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == "--list-dng-profiles") return true;
        return false;
    }();
    importXmpFile.clear();
    probeInputProfileFile.clear();
    listDngProfilesFile.clear();
    const bool isSnapshotCommand =
        snapshotsList || snapshotsCreate || snapshotsGet || snapshotsRename || snapshotsDelete;
    const std::string command = capabilities ? "capabilities"
        : isImportXmp ? "import_xmp"
        : isProbeInputProfile ? "probe_input_profile"
        : isListDngProfiles ? "list_dng_profiles"
        : takeover ? "takeover"
        : info ? "info"
        : printRecipe ? "validate_recipe"
        : printTransfer ? "print_transfer"
        : savePreset ? "save_preset"
        : syncPhotoEdit ? "sync_photo_edit"
        : snapshotsList ? "snapshots_list"
        : snapshotsCreate ? "snapshots_create"
        : snapshotsGet ? "snapshots_get"
        : snapshotsRename ? "snapshots_rename"
        : snapshotsDelete ? "snapshots_delete"
        : preview ? "preview"
        : analyze ? "analyze"
        : "export";
    auto fail = [&](const std::string& code, const std::string& message, const Json& status = nullptr) {
        if (jsonOutput || capabilities || info)
            std::cout << machineJson(envelope(command, nullptr, {{"code", code}, {"message", message}, {"status", status}})) << '\n';
        else std::cerr << message << '\n';
        if (savePreset || syncPhotoEdit || isSnapshotCommand || isImportXmp) {
            if (status.is_number_integer()) {
                const int codeVal = status.get<int>();
                if (codeVal >= 1 && codeVal <= 9) return codeVal;
            }
            if (code == "invalid_argument") return 2;
            if (code == "io_error") return 3;
            if (code == "unsupported") return 4;
            if (code == "out_of_memory") return 5;
            if (code == "output_io_error") return 6;
            if (code == "cancelled") return 7;
            if (code == "ai_not_ready") return 8;
            if (code == "license_required") return 9;
        }
        return 1;
    };
    try {
        bool seenJson = false, seenCapabilities = false, seenPrint = false, seenPrintTransfer = false;
        bool seenAnalyze = false, seenEdge = false, seenSavePreset = false, seenSyncPhotoEdit = false;
        bool seenTakeover = false;
        bool seenSnapshotsList = false, seenSnapshotsCreate = false, seenSnapshotsGet = false;
        bool seenSnapshotsRename = false, seenSnapshotsDelete = false;
        bool seenGpu = false, seenOverwrite = false;
        bool seenSourceNote = false, seenSourceTs = false, seenAutoSnap = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--json" && !seenJson) seenJson = true;
            else if (arg == "--capabilities" && !seenCapabilities) seenCapabilities = true;
            else if (arg == "--print-recipe" && !seenPrint) seenPrint = true;
            else if (arg == "--print-transfer" && !seenPrintTransfer) seenPrintTransfer = true;
            else if (arg == "--analyze" && !seenAnalyze) seenAnalyze = true;
            else if (arg == "--save-preset" && !seenSavePreset) seenSavePreset = true;
            else if (arg == "--sync-photo-edit" && !seenSyncPhotoEdit) seenSyncPhotoEdit = true;
            else if (arg == "--takeover" && !seenTakeover) seenTakeover = true;
            else if (arg == "--snapshots-list" && !seenSnapshotsList) seenSnapshotsList = true;
            else if (arg == "--snapshots-create" && !seenSnapshotsCreate) seenSnapshotsCreate = true;
            else if (arg == "--snapshots-get" && !seenSnapshotsGet) seenSnapshotsGet = true;
            else if (arg == "--snapshots-rename" && !seenSnapshotsRename) seenSnapshotsRename = true;
            else if (arg == "--snapshots-delete" && !seenSnapshotsDelete) seenSnapshotsDelete = true;
            else if (arg == "--overwrite" && !seenOverwrite) seenOverwrite = true;
            else if (arg == "--auto-snapshot" && !seenAutoSnap) { seenAutoSnap = true; cliAutoSnapshot = true; }
            else if (arg == "--no-auto-snapshot" && !seenAutoSnap) { seenAutoSnap = true; cliAutoSnapshot = false; }
            else if (arg == "--window-id" && takeoverWindowId.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                takeoverWindowId = argv[++i];
            else if (arg == "--method" && takeoverMethod.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                takeoverMethod = argv[++i];
            else if (arg == "--ipc-dir" && takeoverIpcDir.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                takeoverIpcDir = argv[++i];
            else if (arg == "--source-kind" && cliSourceKind.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                cliSourceKind = argv[++i];
            else if (arg == "--source-note" && !seenSourceNote && i + 1 < argc && argv[i + 1][0] != '-') {
                seenSourceNote = true;
                cliSourceNote = argv[++i];
            }
            else if (arg == "--source-timestamp-ms" && !seenSourceTs && i + 1 < argc) {
                const std::string val = argv[++i];
                int64_t parsedTs = 0;
                const auto res = std::from_chars(val.data(), val.data() + val.size(), parsedTs);
                if (res.ec != std::errc() || res.ptr != val.data() + val.size() || parsedTs < 0)
                    return fail("invalid_argument", "--source-timestamp-ms must be a non-negative integer", 2);
                seenSourceTs = true;
                cliSourceTimestampMs = parsedTs;
            }
            else if (arg == "--snapshot-session-id" && cliSnapshotSessionId.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                cliSnapshotSessionId = argv[++i];
            else if (arg == "--snapshot-name" && cliSnapshotName.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                cliSnapshotName = argv[++i];
            else if (arg == "--import-xmp" && importXmpFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                importXmpFile = argv[++i];
            else if (arg == "--probe-input-profile" && probeInputProfileFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                probeInputProfileFile = argv[++i];
            else if (arg == "--list-dng-profiles" && listDngProfilesFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                listDngProfilesFile = argv[++i];
            else if (arg == "--output-look" && outputLookFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                outputLookFile = argv[++i];
            else if (arg == "--name" && xmpName.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                xmpName = argv[++i];
            else if (arg == "--data-dir" && xmpDataDir.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                xmpDataDir = argv[++i];
            else if (arg == "--request" && requestFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                requestFile = argv[++i];
            else if (arg == "--recipe" && recipeFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                recipeFile = argv[++i];
            else if (arg == "--input" && inputFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                inputFile = argv[++i];
            else if (arg == "--info" && infoFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                infoFile = argv[++i];
            else if (arg == "--preview" && previewFile.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                previewFile = argv[++i];
            else if (arg == "--lens-database" && lensDatabase.empty() && i + 1 < argc && argv[i + 1][0] != '-')
                lensDatabase = argv[++i];
            else if (arg == "--sample" && i + 1 < argc)
                rawSamples.emplace_back(argv[++i]);
            else if (arg == "--gpu" && !seenGpu && i + 1 < argc) {
                const std::string mode = argv[++i];
                if (mode == "off") gpuMode = SONY2FUJI_GPU_OFF;
                else if (mode == "auto") gpuMode = SONY2FUJI_GPU_AUTO;
                else if (mode == "force") gpuMode = SONY2FUJI_GPU_FORCE;
                else return fail("invalid_argument", "--gpu must be one of: off, auto, force", 2);
                seenGpu = true;
                hasGpuOverride = true;
            }
            else if (arg == "--long-edge" && !seenEdge && i + 1 < argc) {
                const std::string value = argv[++i];
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), previewEdge);
                if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() || previewEdge == 0)
                    return fail("invalid_argument", "--long-edge must be a positive uint32 integer", 2);
                seenEdge = true;
            }
            else return fail("invalid_argument", "Unexpected, duplicate or incomplete argument: " + arg, 2);
        }
        if (!takeover && (!takeoverWindowId.empty() || !takeoverMethod.empty() || !takeoverIpcDir.empty())) {
            return fail("invalid_argument", "--window-id, --method, and --ipc-dir require --takeover", 2);
        }
        if (!syncPhotoEdit && !takeover &&
            (!cliSourceKind.empty() || seenSourceNote || seenSourceTs || seenAutoSnap ||
             !cliSnapshotSessionId.empty() || !cliSnapshotName.empty())) {
            return fail("invalid_argument", "Provenance and auto-snapshot flags require --sync-photo-edit or --takeover", 2);
        }
        if (capabilities) {
            if (!recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer || info || preview ||
                analyze || !rawSamples.empty() || seenEdge || !lensDatabase.empty() ||
                savePreset || syncPhotoEdit || takeover || isSnapshotCommand || !requestFile.empty() || seenGpu ||
                isImportXmp || !outputLookFile.empty() || !xmpName.empty() || !xmpDataDir.empty() || seenOverwrite)
                return fail("invalid_argument", "Capabilities cannot be combined with another command");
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
            Json versions={1,2,3,4,5},formats={"jpeg","png","dng","tiff"},hdr=nullptr;
            if (hdrAvailable()) {
                versions.push_back(6); formats.push_back("hdr_jpeg");
                hdr={{"processing_version",1},{"recipe_min_version",6},{"probe",true},{"decode",true},
                    {"processing_versions",{1,2,3,4,5,6,7,8,9,10}},{"tone_recipe_version",8},{"color_recipe_version",9},{"rendition_recipe_version",10},
                    {"effects_recipe_version",11},
                    {"detail_recipe_version",12},
                    {"look_recipe_version",13},{"look_profile","display-linear-srgb-v1"},
                    {"channel_curve_recipe_version",15},{"source_recipe_version",14},{"input_types",{"hdr_raster","raw"}},
                    {"output_formats",{"hdr_jpeg","jpeg","png","dng"}},
                    {"minimum_system",{{"macos","15.0"},{"ios","18.0"},{"android","26"},{"windows","10"}}},
                    {"protocols",{"apple_gain_map","iso_21496","ultra_hdr"}},
                    {"working_format","rgb32f_extended_linear_srgb"},{"backend",kCompiledGpuBackend},{"gpu_force",kCompiledGpuForce},
                    {"adjustments",{"exposure","relative_white_balance","contrast","highlights","shadows","saturation","geometry"}},
                    {"tone_adjustments",{"black_point","white_point","s_curve","curve"}},
                    {"color_adjustments",{"vibrance","hsl","color_grading"}},
                    {"detail_adjustments",{"sharpening","clarity","dehaze","denoise"}},
                    {"rendition_adjustments",{"peak_limit_ev","sdr_exposure_ev","sdr_contrast","sdr_saturation"}},
                    {"effects_adjustments",{"vignette","grain"}},
                    {"jpeg_export",{{"metadata",{"iso","xmp"}},{"base_colors",{"srgb","display_p3"}}}},
                    {"display",false},{"preview_rendition","sdr"}};
#if defined(SONY2FUJI_ENABLE_DNGSDK)
                hdr["input_types"].push_back("proraw");
#endif
            }
#if defined(__APPLE__) || defined(_WIN32)
            inputs.push_back("raster");
#if defined(_WIN32)
            raster = {{"formats", {"jpeg", "png", "tiff", "heif"}}, {"bits_per_component", {8, 16}},
#else
            raster = {{"formats", {"jpeg", "png", "tiff", "heif"}}, {"bits_per_component", {8, 16}},
#endif
                {"tiff_bits_per_component", {8, 16}},
                {"white_balance_modes", {"none", "relative"}},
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
            versions.push_back(20);
            versions.push_back(21);
            versions.push_back(22);
            versions.push_back(23);
            versions.push_back(24);
            versions.push_back(25);
            std::cout << machineJson(envelope(command, {{"recipe_versions", versions},
                {"commands", {"capabilities", "validate_recipe", "info", "preview", "export", "analyze", "print_transfer", "import_xmp", "probe_input_profile", "list_dng_profiles", "save_preset", "sync_photo_edit", "takeover", "snapshots_list", "snapshots_create", "snapshots_get", "snapshots_rename", "snapshots_delete"}},
                {"worker_protocol", 1},
                {"v25_capabilities", {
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
                }},
                {"input_types", inputs},
                {"raster_input", raster},
                {"hdr",hdr},
                {"x3f", {{"normal_available", sony2fuji_x3f_available() != 0},
                    {"recipe_min_version",7},{"modes",{"legacy","normal-v1"}}}},
                {"raw_detail", {{"recipe_min_version",23},{"processing_version",4},{"modes",{"on","off"}},
                    {"default","on"}}},
                {"tiff_export", {{"recipe_min_version",24},{"bits_per_component",16},
                    {"compressions",{"deflate","lzw"}},
                    {"color_spaces",{"srgb","display_p3","adobe_rgb","prophoto_rgb"}}}},
                {"export_color_spaces", {"srgb","display_p3","adobe_rgb","prophoto_rgb"}},
                {"camera_input_profile", {{"recipe_min_version",25},{"processing_version",4},
                    {"sources",{"dcp_file","dng_embedded"}},
                    {"options",{"hue_sat_map","look_table","tone_curve"}}}},
                {"output_formats", formats}, {"exposure_modes", {"scene", "preview", "sensor"}},
                {"geometry_operations", {"crop", "quarter_turns", "flip_horizontal", "flip_vertical", "straighten", "perspective"}},
                {"edit_groups", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "local_masks", "spot_heal"}},
                {"tone_controls", {{"version", 1}, {"recipe_min_version", 5}, {"range", {-1,1}},
                    {"fields", {"tone.black_point","tone.white_point","color.vibrance"}}}},
                {"color_grading", {{"version",2},{"recipe_min_version",5},{"v2_recipe_min_version",17},
                    {"zones",{"shadows","midtones","highlights","global"}},
                    {"hue_degrees",{{"minimum",0},{"exclusive_maximum",360}}},{"saturation_range",{0,100}},
                    {"luminance_range",{-100,100}},{"blending_range",{0,100}},{"balance_range",{-100,100}}}},
                {"tone_curve", {{"version",2},{"recipe_min_version",5},{"v2_recipe_min_version",17},
                    {"modes",{"legacy","custom"}},
                    {"channels",{"red","green","blue"}},{"max_points",33},{"interpolation","pchip"},
                    {"fixed_endpoints",false},{"monotone",true},{"apply_to_luminosity",true},
                    {"parametric",{"highlights","lights","darks","shadows","split_shadow","split_midtone","split_highlight"}}}},
                {"output_sharpening", {"off","low","standard","high"}},
                {"atmosphere", {{"version",1},{"recipe_min_version",5},{"range",{-1,1}},
                    {"fields",{"effects.clarity","effects.dehaze"}},{"backend",kCompiledGpuBackend},
                    {"gpu_force",kCompiledGpuForce},{"preview","complete_source"}}},
                {"xmp_import", {{"version",1},{"read_only",true},
                    {"formats",{"enhanced_profile","parametric_preset"}},{"sidecar_writes",false}}},
                {"optional_features", optionalFeatures()}})) << '\n';
            return 0;
        }
        if (isProbeInputProfile) {
            if (probeInputProfileFile.empty()) {
                return fail("invalid_argument", "--probe-input-profile requires a .dcp file path", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            }
            if (!recipeFile.empty() || printRecipe || printTransfer || info || preview || analyze ||
                isListDngProfiles || isImportXmp || savePreset || syncPhotoEdit || isSnapshotCommand || !requestFile.empty()) {
                return fail("invalid_argument", "--probe-input-profile cannot be combined with other commands", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            }
            sony2fuji_camera_input_profile_info profInfo{};
            profInfo.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
            profInfo.struct_size = sizeof(profInfo);
            const sony2fuji_status st = sony2fuji_probe_camera_input_profile(
                probeInputProfileFile.c_str(),
                inputFile.empty() ? nullptr : inputFile.c_str(),
                &profInfo);
            if (st != SONY2FUJI_STATUS_OK) {
                return fail(statusCode(st),
                    "Camera input profile probe failed (error_code=" + std::to_string(profInfo.error_code) + ")",
                    static_cast<int>(st));
            }
            Json result = {
                {"dcp_path", probeInputProfileFile},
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
            if (!inputFile.empty()) {
                result["raw_path"] = inputFile;
                result["matches_raw"] = profInfo.matches_raw != 0u;
                result["raw_error_code"] = profInfo.raw_error_code;
            }
            std::cout << (jsonOutput ? machineJson(envelope(command, result)) + "\n" : result.dump(2) + "\n");
            return 0;
        }
        if (isListDngProfiles) {
            if (listDngProfilesFile.empty()) {
                return fail("invalid_argument", "--list-dng-profiles requires a DNG file path", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            }
            if (!recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer || info || preview || analyze ||
                isProbeInputProfile || isImportXmp || savePreset || syncPhotoEdit || isSnapshotCommand || !requestFile.empty()) {
                return fail("invalid_argument", "--list-dng-profiles cannot be combined with other commands", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            }
            sony2fuji_blob blob{};
            const sony2fuji_status st = sony2fuji_list_dng_embedded_profiles(listDngProfilesFile.c_str(), &blob);
            if (st != SONY2FUJI_STATUS_OK) {
                sony2fuji_release_blob(&blob);
                return fail(statusCode(st), std::string(sony2fuji_status_message(st)), static_cast<int>(st));
            }
            const std::string textBlob = blob.data ? std::string(static_cast<const char*>(blob.data), blob.size_bytes) : "[]";
            sony2fuji_release_blob(&blob);
            Json result = {
                {"dng_path", listDngProfilesFile},
                {"profiles", Json::parse(textBlob)},
            };
            std::cout << (jsonOutput ? machineJson(envelope(command, result)) + "\n" : result.dump(2) + "\n");
            return 0;
        }
        if (isImportXmp) {
            if (importXmpFile.empty()) {
                return fail("invalid_argument", "--import-xmp requires a file path", 2);
            }
            if (!recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer || info || preview ||
                analyze || !rawSamples.empty() || seenEdge || !lensDatabase.empty() ||
                syncPhotoEdit || isSnapshotCommand || !requestFile.empty() || seenGpu) {
                return fail("invalid_argument", "--import-xmp cannot be combined with other commands", 2);
            }
            struct OwnedBlob {
                sony2fuji_blob value{};
                ~OwnedBlob() { sony2fuji_release_blob(&value); }
                std::string str() const {
                    return value.data ? std::string(static_cast<const char*>(value.data), value.size_bytes) : std::string();
                }
            };
            auto parseErrorBlob = [](const OwnedBlob& errBlob, sony2fuji_status st) -> std::pair<std::string, std::string> {
                const std::string canonicalCode = statusCode(st);
                const std::string raw = errBlob.str();
                if (!raw.empty()) {
                    Json parsed = Json::parse(raw, nullptr, false);
                    if (!parsed.is_discarded() && parsed.is_object()) {
                        const std::string subCode = parsed.value("code", std::string{});
                        const std::string msg = parsed.value("message", std::string(sony2fuji_status_message(st)));
                        const std::string fullMsg = subCode.empty() ? msg : ("[" + subCode + "] " + msg);
                        return {canonicalCode, fullMsg};
                    }
                }
                return {canonicalCode, std::string(sony2fuji_status_message(st))};
            };

            sony2fuji_xmp_kind xmpKind = SONY2FUJI_XMP_KIND_UNKNOWN;
            OwnedBlob jsonBlob, errBlob;
            const sony2fuji_status inspectStatus = sony2fuji_xmp_inspect_file(
                importXmpFile.c_str(), &xmpKind, &jsonBlob.value, &errBlob.value);
            if (inspectStatus != SONY2FUJI_STATUS_OK) {
                const auto [errCode, errMsg] = parseErrorBlob(errBlob, inspectStatus);
                return fail(errCode, errMsg, static_cast<int>(inspectStatus));
            }
            Json report = Json::parse(jsonBlob.str());

            if (!outputLookFile.empty()) {
                if (xmpKind != SONY2FUJI_XMP_KIND_ENHANCED_PROFILE) {
                    return fail(statusCode(SONY2FUJI_STATUS_UNSUPPORTED),
                        "[not_enhanced_profile] --output-look requires an Enhanced Profile .xmp containing RGBTable or LookTable",
                        SONY2FUJI_STATUS_UNSUPPORTED);
                }
                OwnedBlob cubeBlob, metaBlob, convErrBlob;
                const sony2fuji_status convStatus = sony2fuji_xmp_convert_enhanced_profile_file(
                    importXmpFile.c_str(), &cubeBlob.value, &metaBlob.value, &convErrBlob.value);
                if (convStatus != SONY2FUJI_STATUS_OK) {
                    const auto [errCode, errMsg] = parseErrorBlob(convErrBlob, convStatus);
                    return fail(errCode, errMsg, static_cast<int>(convStatus));
                }
                const std::filesystem::path outPath = std::filesystem::u8path(outputLookFile);
                std::error_code fsEc;
                if (std::filesystem::is_symlink(outPath, fsEc)) {
                    return fail("invalid_argument", "Output look path cannot be a symbolic link", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                }
                const std::filesystem::path parent = outPath.parent_path();
                if (!parent.empty()) {
                    if (std::filesystem::is_symlink(parent, fsEc) || !std::filesystem::is_directory(parent, fsEc)) {
                        return fail("output_io_error", "Output look parent directory does not exist or is invalid", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                    }
                }
                if (std::filesystem::exists(outPath, fsEc) && !xmpOverwrite) {
                    return fail(statusCode(SONY2FUJI_STATUS_OUTPUT_IO_ERROR),
                        "[already_exists] Output look file already exists (pass --overwrite to replace)",
                        SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                }
                const std::string tmpName = outPath.filename().u8string() + ".tmp." +
                    std::to_string(static_cast<unsigned long long>(
                        std::chrono::steady_clock::now().time_since_epoch().count()));
                const std::filesystem::path tmpPath = parent.empty()
                    ? std::filesystem::u8path(tmpName)
                    : (parent / std::filesystem::u8path(tmpName));
                if (std::filesystem::is_symlink(tmpPath, fsEc)) {
                    return fail("output_io_error", "Temporary output look path cannot be a symbolic link", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                }
                {
                    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
                    if (!out) {
                        return fail("output_io_error", "Cannot open temporary output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                    }
                    const std::string cubeBytes = cubeBlob.str();
                    out.write(cubeBytes.data(), static_cast<std::streamsize>(cubeBytes.size()));
                    out.flush();
                    if (!out) {
                        out.close();
                        std::filesystem::remove(tmpPath, fsEc);
                        return fail("output_io_error", "Failed writing output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                    }
                }
                std::filesystem::rename(tmpPath, outPath, fsEc);
                if (fsEc) {
                    std::filesystem::remove(tmpPath, fsEc);
                    return fail("output_io_error", "Failed finalizing output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
                }
                report["output_look_path"] = outputLookFile;
            }

            if (savePreset) {
                if (!report.contains("preset_payload") || !report.at("preset_payload").is_object() ||
                    !report.at("preset_payload").contains("values") ||
                    report.at("preset_payload").at("values").empty()) {
                    return fail(statusCode(SONY2FUJI_STATUS_INVALID_ARGUMENT),
                        "[no_mappable_preset_values] XMP file contains no mappable parametric preset values",
                        SONY2FUJI_STATUS_INVALID_ARGUMENT);
                }
                std::string resolvedName = xmpName;
                if (resolvedName.empty() && report.contains("profile_name") && report.at("profile_name").is_string()) {
                    resolvedName = report.at("profile_name").get<std::string>();
                }
                if (resolvedName.empty()) {
                    resolvedName = std::filesystem::u8path(importXmpFile).stem().u8string();
                }
                const Json& srcMeta = report.at("preset_payload").contains("source")
                    ? report.at("preset_payload").at("source")
                    : Json::object();
                const bool payloadIsRaw = srcMeta.value("is_raw", false);
                const int payloadProcVer = srcMeta.value("processing_version", 3);
                Json presetReq = {
                    {"name", resolvedName},
                    {"values", report.at("preset_payload").at("values")},
                    {"is_raw", payloadIsRaw},
                    {"processing_version", payloadProcVer},
                    {"overwrite", xmpOverwrite},
                };
                if (!xmpDataDir.empty()) {
                    presetReq["data_dir"] = xmpDataDir;
                }
                const auto saveRes = gui_store::savePresetFromRequestJson(presetReq.dump());
                if (!saveRes.ok) {
                    return fail(saveRes.code, saveRes.message, static_cast<int>(saveRes.status));
                }
                report["saved_preset"] = Json::parse(saveRes.resultJson);
            }

            if (jsonOutput) {
                std::cout << machineJson(envelope("import_xmp", report)) << '\n';
            } else {
                std::cout << "kind: " << report.value("kind", "unknown") << '\n';
                if (report.contains("profile_name") && report.at("profile_name").is_string()) {
                    std::cout << "name: " << report.at("profile_name").get<std::string>() << '\n';
                }
                if (report.contains("output_look_path") && report.at("output_look_path").is_string()) {
                    std::cout << "output_look: " << report.at("output_look_path").get<std::string>() << '\n';
                }
            }
            return 0;
        }
        if (takeover) {
            if (!recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer || info || preview ||
                analyze || !rawSamples.empty() || seenEdge || !lensDatabase.empty() || seenGpu ||
                isImportXmp || isProbeInputProfile || isListDngProfiles || savePreset || syncPhotoEdit || isSnapshotCommand) {
                return fail("invalid_argument", "--takeover cannot be combined with other commands");
            }
            Json params = Json::object();
            std::string method = takeoverMethod;
            if (!requestFile.empty()) {
                std::ifstream reqStream(std::filesystem::u8path(requestFile), std::ios::binary);
                if (!reqStream) {
                    return fail("io_error", "Cannot read request file: " + requestFile, SONY2FUJI_STATUS_IO_ERROR);
                }
                std::string rawReq((std::istreambuf_iterator<char>(reqStream)), std::istreambuf_iterator<char>());
                Json parsedReq;
                std::string parseErr;
                if (!parseStrictJsonObjectCli(rawReq, parsedReq, parseErr)) {
                    return fail("invalid_argument", parseErr);
                }
                if (parsedReq.contains("method") && parsedReq.at("method").is_string() && method.empty()) {
                    method = parsedReq.at("method").get<std::string>();
                    params = parsedReq.contains("params") && parsedReq.at("params").is_object()
                        ? parsedReq.at("params")
                        : Json::object();
                } else {
                    params = std::move(parsedReq);
                }
            }
            if (method.empty()) {
                return fail("invalid_argument", "--takeover requires --method <name> or 'method' in --request");
            }
            if (method == "apply_edits") {
                Json prov = params.contains("provenance") && params.at("provenance").is_object()
                    ? params.at("provenance")
                    : Json::object();
                if (!cliSourceKind.empty()) {
                    if (prov.contains("source_kind") && prov.at("source_kind").is_string() &&
                        prov.at("source_kind").get<std::string>() != cliSourceKind) {
                        return fail("invalid_argument", "Conflicting --source-kind and provenance.source_kind");
                    }
                    prov["source_kind"] = cliSourceKind;
                } else if (!prov.contains("source_kind")) {
                    prov["source_kind"] = "agent_cli";
                }
                if (seenSourceNote) {
                    if (prov.contains("source_note") && prov.at("source_note").is_string() &&
                        prov.at("source_note").get<std::string>() != cliSourceNote) {
                        return fail("invalid_argument", "Conflicting --source-note and provenance.source_note");
                    }
                    prov["source_note"] = cliSourceNote;
                }
                if (cliSourceTimestampMs.has_value()) {
                    if (prov.contains("source_timestamp_ms") && prov.at("source_timestamp_ms").is_number_integer() &&
                        prov.at("source_timestamp_ms").get<int64_t>() != *cliSourceTimestampMs) {
                        return fail("invalid_argument", "Conflicting --source-timestamp-ms and provenance.source_timestamp_ms");
                    }
                    prov["source_timestamp_ms"] = *cliSourceTimestampMs;
                }
                params["provenance"] = std::move(prov);
            }
            const auto ipcRes = cli_ipc::callWindowTakeover(method, params, takeoverWindowId, takeoverIpcDir);
            if (!ipcRes.ok) {
                return fail(ipcRes.errorCode, ipcRes.errorMessage, nullptr);
            }
            if (jsonOutput) {
                std::cout << machineJson(envelope("takeover", ipcRes.result)) << '\n';
            } else {
                std::cout << ipcRes.result.dump(2) << '\n';
            }
            return 0;
        }
        if (savePreset || syncPhotoEdit || isSnapshotCommand) {
            const int storeCmdCount = (savePreset ? 1 : 0) + (syncPhotoEdit ? 1 : 0) +
                (snapshotsList ? 1 : 0) + (snapshotsCreate ? 1 : 0) + (snapshotsGet ? 1 : 0) +
                (snapshotsRename ? 1 : 0) + (snapshotsDelete ? 1 : 0);
            if (storeCmdCount > 1)
                return fail("invalid_argument", "Store persistence commands cannot be combined with each other",
                    isSnapshotCommand ? Json(SONY2FUJI_STATUS_INVALID_ARGUMENT) : Json(2));
            if (!recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer || info || preview ||
                analyze || !rawSamples.empty() || seenEdge || !lensDatabase.empty() || seenGpu)
                return fail("invalid_argument", "Store persistence commands cannot be combined with image commands",
                    isSnapshotCommand ? Json(SONY2FUJI_STATUS_INVALID_ARGUMENT) : Json(2));
            if (requestFile.empty())
                return fail("invalid_argument", "--" + command + " requires --request <file>",
                    isSnapshotCommand ? Json(SONY2FUJI_STATUS_INVALID_ARGUMENT) : Json(2));
            std::ifstream reqStream(std::filesystem::u8path(requestFile), std::ios::binary);
            if (!reqStream)
                return fail("io_error", "Cannot read request file: " + requestFile, SONY2FUJI_STATUS_IO_ERROR);
            std::string requestJson((std::istreambuf_iterator<char>(reqStream)), std::istreambuf_iterator<char>());
            if (reqStream.bad())
                return fail("io_error", "Failed reading request file: " + requestFile, SONY2FUJI_STATUS_IO_ERROR);

            Json result;
            if (savePreset || syncPhotoEdit) {
                std::string effectiveRequestJson = requestJson;
                if (syncPhotoEdit) {
                    Json reqObj;
                    std::string parseError;
                    if (!parseStrictJsonObjectCli(requestJson, reqObj, parseError)) {
                        return fail("invalid_argument", parseError, SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const bool hasTopKind = reqObj.contains("source_kind") && !reqObj.at("source_kind").is_null();
                    const bool hasNestedKind = reqObj.contains("provenance") && reqObj.at("provenance").is_object() &&
                        reqObj.at("provenance").contains("source_kind") && !reqObj.at("provenance").at("source_kind").is_null();
                    if (!cliSourceKind.empty()) {
                        if (hasTopKind && reqObj.at("source_kind").is_string() && reqObj.at("source_kind").get<std::string>() != cliSourceKind) {
                            return fail("invalid_argument", "Conflicting --source-kind and request source_kind", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                        }
                        reqObj["source_kind"] = cliSourceKind;
                    } else if (!hasTopKind && !hasNestedKind) {
                        reqObj["source_kind"] = "agent_cli";
                    }
                    if (seenSourceNote) {
                        if (reqObj.contains("source_note") && reqObj.at("source_note").is_string() &&
                            reqObj.at("source_note").get<std::string>() != cliSourceNote) {
                            return fail("invalid_argument", "Conflicting --source-note and request source_note", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                        }
                        reqObj["source_note"] = cliSourceNote;
                    }
                    if (cliSourceTimestampMs.has_value()) {
                        if (reqObj.contains("source_timestamp_ms") && reqObj.at("source_timestamp_ms").is_number_integer() &&
                            reqObj.at("source_timestamp_ms").get<int64_t>() != *cliSourceTimestampMs) {
                            return fail("invalid_argument", "Conflicting --source-timestamp-ms and request source_timestamp_ms", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                        }
                        reqObj["source_timestamp_ms"] = *cliSourceTimestampMs;
                    }
                    if (cliAutoSnapshot.has_value()) {
                        reqObj["auto_snapshot"] = *cliAutoSnapshot;
                    }
                    if (!cliSnapshotSessionId.empty()) {
                        reqObj["snapshot_session_id"] = cliSnapshotSessionId;
                    }
                    if (!cliSnapshotName.empty()) {
                        reqObj["snapshot_name"] = cliSnapshotName;
                    }
                    effectiveRequestJson = reqObj.dump(-1, ' ', false, Json::error_handler_t::replace);
                }
                const auto res = savePreset
                    ? gui_store::savePresetFromRequestJson(effectiveRequestJson)
                    : gui_store::syncPhotoEditFromRequestJson(effectiveRequestJson);
                if (!res.ok) {
                    return fail(res.code, res.message, static_cast<int>(res.status));
                }
                result = Json::parse(res.resultJson);
            } else {
                Json req;
                std::string parseError;
                if (!parseStrictJsonObjectCli(requestJson, req, parseError)) {
                    return fail("invalid_argument", parseError, SONY2FUJI_STATUS_INVALID_ARGUMENT);
                }
                if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
                    return fail("invalid_argument", "Snapshot request requires nonempty string 'data_dir'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                }
                const std::string dataDir = req.at("data_dir").get<std::string>();
                sony2fuji_store_platform plat =
#if defined(_WIN32)
                    SONY2FUJI_STORE_PLATFORM_WINDOWS;
#elif defined(__APPLE__)
                    SONY2FUJI_STORE_PLATFORM_MACOS;
#else
                    SONY2FUJI_STORE_PLATFORM_CANONICAL;
#endif
                if (req.contains("platform") && !req.at("platform").is_null()) {
                    if (!req.at("platform").is_string()) {
                        return fail("invalid_argument", "Snapshot request 'platform' must be a string", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const std::string pStr = req.at("platform").get<std::string>();
                    if (pStr == "canonical") plat = SONY2FUJI_STORE_PLATFORM_CANONICAL;
                    else if (pStr == "macos") plat = SONY2FUJI_STORE_PLATFORM_MACOS;
                    else if (pStr == "ios") plat = SONY2FUJI_STORE_PLATFORM_IOS;
                    else if (pStr == "windows") plat = SONY2FUJI_STORE_PLATFORM_WINDOWS;
                    else if (pStr == "android") plat = SONY2FUJI_STORE_PLATFORM_ANDROID;
                    else {
                        return fail("invalid_argument", "Unsupported snapshot store platform: " + pStr, SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                }

                sony2fuji_store* rawStore = nullptr;
                const sony2fuji_status openSt = sony2fuji_store_open(dataDir.c_str(), plat, &rawStore);
                std::unique_ptr<sony2fuji_store, decltype(&sony2fuji_store_close)> storeGuard(rawStore, sony2fuji_store_close);
                if (openSt != SONY2FUJI_STATUS_OK || !rawStore) {
                    const char* errMsg = rawStore ? sony2fuji_store_last_error(rawStore) : nullptr;
                    return fail(statusCode(openSt),
                        (errMsg && *errMsg) ? std::string(errMsg) : std::string("Failed to open edit store"),
                        openSt);
                }

                struct OwnedStoreBlob {
                    sony2fuji_blob value{};
                    ~OwnedStoreBlob() { sony2fuji_release_blob(&value); }
                    std::string str() const {
                        return value.data ? std::string(static_cast<const char*>(value.data), value.size_bytes) : std::string();
                    }
                } blob;

                sony2fuji_status opSt = SONY2FUJI_STATUS_OK;
                if (snapshotsList) {
                    if (!req.contains("photo_key") || !req.at("photo_key").is_string() || req.at("photo_key").get<std::string>().empty()) {
                        return fail("invalid_argument", "snapshots_list requires nonempty string 'photo_key'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const std::string photoKey = req.at("photo_key").get<std::string>();
                    std::string rendition;
                    if (req.contains("rendition") && !req.at("rendition").is_null()) {
                        if (!req.at("rendition").is_string()) {
                            return fail("invalid_argument", "snapshots_list 'rendition' must be a string", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                        }
                        rendition = req.at("rendition").get<std::string>();
                    }
                    opSt = sony2fuji_edits_snapshots_list(rawStore, photoKey.c_str(), rendition.c_str(), &blob.value);
                    if (opSt == SONY2FUJI_STATUS_OK) {
                        result = Json::parse(blob.str());
                    }
                } else if (snapshotsCreate) {
                    Json createReq = Json::object();
                    for (const char* k : {"photo_key", "rendition", "name", "schema_version",
                                          "payload", "payload_json", "snapshot_id",
                                          "created_at", "created_at_ms", "updated_at", "updated_at_ms"}) {
                        if (req.contains(k)) createReq[k] = req.at(k);
                    }
                    const std::string createReqStr = createReq.dump(-1, ' ', false, Json::error_handler_t::replace);
                    opSt = sony2fuji_edits_snapshots_create(rawStore, createReqStr.c_str(), &blob.value);
                    if (opSt == SONY2FUJI_STATUS_OK) {
                        result = Json::parse(blob.str());
                    }
                } else if (snapshotsGet) {
                    if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
                        return fail("invalid_argument", "snapshots_get requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const std::string sid = req.at("snapshot_id").get<std::string>();
                    int32_t found = 0;
                    opSt = sony2fuji_edits_snapshots_get(rawStore, sid.c_str(), &found, &blob.value);
                    if (opSt == SONY2FUJI_STATUS_OK) {
                        result = found
                            ? Json{{"found", true}, {"snapshot", Json::parse(blob.str())}}
                            : Json{{"found", false}, {"snapshot", nullptr}};
                    }
                } else if (snapshotsRename) {
                    if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
                        return fail("invalid_argument", "snapshots_rename requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    std::string newName;
                    if (req.contains("name") && req.at("name").is_string()) {
                        newName = req.at("name").get<std::string>();
                    } else if (req.contains("new_name") && req.at("new_name").is_string()) {
                        newName = req.at("new_name").get<std::string>();
                    } else {
                        return fail("invalid_argument", "snapshots_rename requires string 'name'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const std::string sid = req.at("snapshot_id").get<std::string>();
                    opSt = sony2fuji_edits_snapshots_rename(rawStore, sid.c_str(), newName.c_str(), &blob.value);
                    if (opSt == SONY2FUJI_STATUS_OK) {
                        result = Json::parse(blob.str());
                    }
                } else if (snapshotsDelete) {
                    if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
                        return fail("invalid_argument", "snapshots_delete requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                    }
                    const std::string sid = req.at("snapshot_id").get<std::string>();
                    int32_t deleted = 0;
                    opSt = sony2fuji_edits_snapshots_delete(rawStore, sid.c_str(), &deleted);
                    if (opSt == SONY2FUJI_STATUS_OK) {
                        result = Json{{"deleted", deleted != 0}, {"snapshot_id", sid}};
                    }
                }

                if (opSt != SONY2FUJI_STATUS_OK) {
                    const char* errMsg = sony2fuji_store_last_error(rawStore);
                    return fail(statusCode(opSt),
                        (errMsg && *errMsg) ? std::string(errMsg) : std::string(sony2fuji_status_message(opSt)),
                        opSt);
                }
            }

            if (jsonOutput) {
                std::cout << machineJson(envelope(command, result)) << '\n';
            } else {
                result["protocol_version"] = 1;
                std::cout << machineJson(result) << '\n';
            }
            return 0;
        }
        if (!requestFile.empty())
            return fail("invalid_argument", "--request requires --save-preset, --sync-photo-edit, or a --snapshots-* command");
        if (info) {
            if (infoFile.empty() || !recipeFile.empty() || !inputFile.empty() || printRecipe || printTransfer ||
                preview || analyze || !rawSamples.empty() || seenEdge || !lensDatabase.empty())
                return fail("invalid_argument", "--info <image> requires one input and no recipe");
            const auto absolute = std::filesystem::absolute(std::filesystem::u8path(infoFile)).lexically_normal().u8string();
            bool knownRaster = false;
            bool rasterCandidate = false;
            bool hdrCandidate = false;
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
            if (rasterCandidate) {
                if (hdrCandidate) {
                    auto hdr=hdrInitial<sony2fuji_hdr_source_info_v1>();
                    auto diagnostic=hdrInitial<sony2fuji_hdr_diagnostic_v1>();
                    const auto status=sony2fuji_hdr_probe(absolute.c_str(),&hdr,&diagnostic);
                    if (status==SONY2FUJI_STATUS_OK) {
                        static const char hex[]="0123456789abcdef";
                        std::string sha; sha.reserve(64);
                        for (uint8_t byte:hdr.source_sha256) { sha.push_back(hex[byte>>4]); sha.push_back(hex[byte&15]); }
                        Json result={{"input_path",absolute},{"input_type","hdr_raster"},
                            {"identified_size",{{"width",hdr.width},{"height",hdr.height},{"orientation",hdr.orientation}}},
                            {"rendered_size",nullptr},{"color_space","extended_linear_srgb"},{"bits_per_component",32},
                            {"hdr_protocol",hdr.protocol},{"content_headroom",hdr.content_headroom},
                            {"headroom_kind",hdr.headroom_kind},{"source_sha256",sha},
                            {"camera",nullptr},{"lens",nullptr},{"capture",nullptr},{"as_shot_white_balance",nullptr},
                            {"focus_point",{{"available",false},{"status","not_raw"},{"source","none"},{"focus_mode","unknown"},
                                {"oriented_source_size",(hdr.width>0&&hdr.height>0)?Json{{"width",hdr.width},{"height",hdr.height}}:Json(nullptr)},
                                {"point",nullptr},{"box",nullptr}}}};
                        std::cout<<machineJson(envelope(command,result))<<'\n'; return 0;
                    }
                    if (diagnostic.reason!=SONY2FUJI_HDR_REASON_NOT_HDR) {
                        const std::string detail=hdrMemoryErrorDetail(diagnostic);
                        return fail(statusCode(status), detail.empty() ?
                            "HDR input rejected; diagnostic reason="+std::to_string(diagnostic.reason) :
                            "HDR input rejected; "+detail, status);
                    }
                }
                sony2fuji_buffer image{};
                const auto status = sony2fuji_load_display_image(absolute.c_str(), &image);
                if (status != SONY2FUJI_STATUS_OK && knownRaster)
                    return fail(statusCode(status), "Raster input requires a supported single-frame opaque SDR image", status);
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
                    std::cout << machineJson(envelope(command, result)) << '\n';
                    return 0;
                }
            }
            RawInfoResult inspected;
            {
                DiagnosticsToStderr diagnostics;
                inspected = inspectRawInfo(absolute);
            }
            if (inspected.status != SONY2FUJI_STATUS_OK)
                return fail(statusCode(inspected.status), inspected.message, inspected.status);
            std::cout << machineJson(envelope(command, inspected.result)) << '\n';
            return 0;
        }
        if (printTransfer) {
            if (recipeFile.empty() || !inputFile.empty() || preview || printRecipe || analyze ||
                !rawSamples.empty() || seenEdge || !lensDatabase.empty())
                return fail("invalid_argument", "--print-transfer requires --recipe <file> and cannot be combined with rendering");
        }
        if (!rawSamples.empty() && !analyze)
            return fail("invalid_argument", "--sample requires --analyze");
        if ((preview && (previewFile.empty() || printRecipe)) || (seenEdge && !preview && !analyze))
            return fail("invalid_argument", "Preview requires --preview <file> and cannot be combined with validation");
        if (analyze && printRecipe)
            return fail("invalid_argument", "--analyze cannot be combined with --print-recipe");
        if (!inputFile.empty() && !analyze)
            return fail("invalid_argument", "--input requires --analyze");
        if (!inputFile.empty() && !recipeFile.empty())
            return fail("invalid_argument", "--input cannot be combined with --recipe");
        if (recipeFile.empty() && inputFile.empty())
            return fail("invalid_argument", "--recipe <file> is required");

        std::vector<BshSampleQueryItem> sampleQueries;
        sampleQueries.reserve(rawSamples.size());
        for (const auto& rawSample : rawSamples) {
            BshSampleQueryItem item;
            std::string sampleErr;
            if (!parseBshSampleArg(rawSample, item, sampleErr)) {
                return fail("invalid_argument", sampleErr);
            }
            sampleQueries.push_back(std::move(item));
        }

        EditRecipe recipe;
        std::filesystem::path recipeDiskPath;
        if (!recipeFile.empty()) {
            recipeDiskPath = std::filesystem::u8path(recipeFile);
            std::ifstream file(recipeDiskPath, std::ios::binary);
            if (!file) return fail("io_error", "Cannot read recipe: " + recipeFile, SONY2FUJI_STATUS_IO_ERROR);
            std::string document(1024 * 1024 + 1, '\0');
            file.read(document.data(), static_cast<std::streamsize>(document.size()));
            document.resize(static_cast<size_t>(file.gcount()));
            if (file.bad()) return fail("io_error", "Cannot read recipe: " + recipeFile, SONY2FUJI_STATUS_IO_ERROR);
            std::string error;
            if (!parseEditRecipe(document, recipe, error)) return fail("invalid_recipe", error);
            if (recipe.hdr && !hdrAvailable()) return fail("unsupported","HDR requires macOS15/iOS18",SONY2FUJI_STATUS_UNSUPPORTED);
            if (printRecipe) {
                const auto normalized = serializeEditRecipe(recipe);
                std::cout << (jsonOutput ? machineJson(envelope(command, Json::parse(normalized))) + "\n" : normalized);
                return 0;
            }
            if (printTransfer) {
                // 走客户端同一个 C ABI 入口，拒绝时的状态和原因（如 unsupported_version）与之一致。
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
                    return fail(statusCode(status), message, status);
                }
                const Json transfer = Json::parse(payloadText);
                std::cout << (jsonOutput ? machineJson(envelope(command, transfer)) + "\n" : transfer.dump(2) + "\n");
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
            if (recipe.inputProfile.source == EditInputProfileSource::DcpFile) {
                resolve(recipe.inputProfile.path);
            }
            if (recipe.schemaVersion == 7 && sony2fuji_is_normal_x3f(recipe.inputPath.c_str(), SONY2FUJI_X3F_NORMAL) == 0)
                return fail("invalid_argument", "schema_version 7 requires an actual FOVb X3F source",
                    SONY2FUJI_STATUS_INVALID_ARGUMENT);
        } else {
            // In-memory neutral recipe for `--input <image> --analyze`.
            const auto absPath = std::filesystem::absolute(std::filesystem::u8path(inputFile)).lexically_normal();
            const std::string absolute = absPath.u8string();
            std::error_code fsErr;
            if (!std::filesystem::is_regular_file(absPath, fsErr) || fsErr) {
                return fail("io_error", "Cannot read input image: " + inputFile, SONY2FUJI_STATUS_IO_ERROR);
            }
            bool rasterCandidate = false;
            bool hdrCandidate = false;
            sony2fuji_file_kind detectedKind = SONY2FUJI_FILE_KIND_UNKNOWN;
            sony2fuji_file_container detectedContainer = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
            if (sony2fuji_detect_file_kind(absolute.c_str(), nullptr, nullptr, &detectedKind, &detectedContainer) == SONY2FUJI_STATUS_OK) {
                if (detectedKind == SONY2FUJI_FILE_KIND_RASTER) {
                    rasterCandidate = true;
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
                rasterCandidate = rasterPath(absolute);
                hdrCandidate = hdrCandidatePath(absolute);
            }
            bool useHdr = false;
            if (rasterCandidate && hdrCandidate && hdrAvailable()) {
                auto hdrInfo = hdrInitial<sony2fuji_hdr_source_info_v1>();
                auto diag = hdrInitial<sony2fuji_hdr_diagnostic_v1>();
                const auto st = sony2fuji_hdr_probe(absolute.c_str(), &hdrInfo, &diag);
                if (st == SONY2FUJI_STATUS_OK) {
                    useHdr = true;
                } else if (diag.reason != SONY2FUJI_HDR_REASON_NOT_HDR) {
                    const std::string detail = hdrMemoryErrorDetail(diag);
                    return fail(statusCode(st), detail.empty() ?
                        "HDR input rejected; diagnostic reason=" + std::to_string(diag.reason) :
                        "HDR input rejected; " + detail, st);
                }
            }
            recipe.inputPath = absolute;
            recipe.outputFormat = SONY2FUJI_OUTPUT_PNG;
            recipe.outputLongEdge = previewEdge;
            // 新建 SDR 编辑与四端客户端一致，仍为 v3；v4 未发布，客户端切换时再改默认。
            if (useHdr) {
                recipe.schemaVersion = 6;
                recipe.hdr.emplace();
                recipe.hdr->inputType = "hdr_raster";
                recipe.hdr->hdrOutput = false;
                recipe.hdr->processingVersion = SONY2FUJI_HDR_PROCESSING_VERSION;
            } else if (rasterCandidate) {
                recipe.schemaVersion = 5;
                recipe.processingVersion = SONY2FUJI_PROCESSING_BASIC_V3;
                recipe.rasterInput = true;
                recipe.exposureMode = SONY2FUJI_EXPOSURE_SENSOR;
                recipe.whiteBalanceMode = SONY2FUJI_WB_CAMERA;
            } else {
                const bool x3f = sony2fuji_is_normal_x3f(absolute.c_str(), SONY2FUJI_X3F_NORMAL) != 0 &&
                    sony2fuji_x3f_available() != 0;
                recipe.schemaVersion = x3f ? 7 : 5;
                recipe.x3fMode = x3f ? SONY2FUJI_X3F_NORMAL : SONY2FUJI_X3F_LEGACY;
                recipe.processingVersion = SONY2FUJI_PROCESSING_BASIC_V3;
                recipe.rasterInput = false;
                recipe.exposureMode = SONY2FUJI_EXPOSURE_PREVIEW;
                recipe.whiteBalanceMode = SONY2FUJI_WB_CAMERA;
            }
        }

        if (preview) {
            recipe.outputPath = std::filesystem::absolute(std::filesystem::u8path(previewFile)).lexically_normal().u8string();
            recipe.outputFormat = SONY2FUJI_OUTPUT_PNG;
            recipe.outputLongEdge = previewEdge;
        } else if (analyze) {
            recipe.outputLongEdge = previewEdge;
        }

        const bool writesOutput = preview || !analyze;
        if (writesOutput) {
            const auto output = std::filesystem::u8path(recipe.outputPath);
            const auto overwrites = [&](const std::filesystem::path& source) {
                std::error_code identityError;
                return std::filesystem::equivalent(source, output, identityError) ||
                    std::filesystem::weakly_canonical(source) == std::filesystem::weakly_canonical(output);
            };
            if (!recipeFile.empty() && overwrites(recipeDiskPath))
                return fail("invalid_argument", "Output must not overwrite the recipe", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            if (overwrites(std::filesystem::u8path(recipe.inputPath)))
                return fail("invalid_argument", "Output must not overwrite the input", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            if (!recipe.lookPath.empty() && overwrites(std::filesystem::u8path(recipe.lookPath)))
                return fail("invalid_argument", "Output must not overwrite the look", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            if (recipe.hdr && !recipe.hdr->cameraProfilePath.empty() && overwrites(std::filesystem::u8path(recipe.hdr->cameraProfilePath)))
                return fail("invalid_argument", "Output must not overwrite the camera profile", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            if (recipe.inputProfile.source == EditInputProfileSource::DcpFile && !recipe.inputProfile.path.empty() &&
                overwrites(std::filesystem::u8path(recipe.inputProfile.path)))
                return fail("invalid_argument", "Output must not overwrite the camera input profile", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            if (!lensDatabase.empty() && overwrites(std::filesystem::u8path(lensDatabase)))
                return fail("invalid_argument", "Output must not overwrite the lens database", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }

        sony2fuji_status status = SONY2FUJI_STATUS_OK;
        std::string sourceError;
        Json lensResult = nullptr;
        HDRCommandResult hdrResult;
        OwnedFfiBuffer sdrDiagRgba16;

        if (recipe.hdr) {
            DiagnosticsToStderr diagnostics;
            hdrResult = renderHDR(recipe, preview, analyze, lensDatabase, workerSession, hasGpuOverride, gpuMode);
            status = hdrResult.status;
        } else {
            DiagnosticsToStderr diagnostics;
            std::unique_ptr<sony2fuji_session, void (*)(sony2fuji_session*)> ownedSession(nullptr,
                [](sony2fuji_session* s) { sony2fuji_session_destroy(s); });
            sony2fuji_session* sessionPtr = nullptr;
            if (workerSession) {
                status = workerSession->ensureSession(lensDatabase, hasGpuOverride, gpuMode);
                sessionPtr = workerSession->session;
            } else {
                sony2fuji_session* pointer = nullptr;
                status = sony2fuji_session_create(&pointer);
                ownedSession.reset(pointer);
                sessionPtr = ownedSession.get();
                if (status == SONY2FUJI_STATUS_OK && hasGpuOverride) {
                    sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cfg), gpuMode};
                    status = sony2fuji_session_set_gpu_config(sessionPtr, &cfg);
                }
                if (status == SONY2FUJI_STATUS_OK && !lensDatabase.empty())
                    status = sony2fuji_session_set_lens_database(sessionPtr, lensDatabase.c_str());
            }
            if (status == SONY2FUJI_STATUS_OK) {
                EditRecipe canonicalSource = recipe;
                if (analyze && canonicalSource.outputPath.empty()) {
                    canonicalSource.outputPath = "unused-analyze.png";
                    canonicalSource.outputFormat = SONY2FUJI_OUTPUT_PNG;
                }
                const std::string canonicalJson = serializeEditRecipe(canonicalSource);
                status = sony2fuji_apply_params(sessionPtr, canonicalJson.c_str());
            }
            auto request = recipe.toRequest();
            if (analyze && !preview) {
                request.output_target = SONY2FUJI_TARGET_BUFFER;
                request.output_format = SONY2FUJI_OUTPUT_RGBA8;
                request.output_path = nullptr;
            }
            OwnedFfiBuffer decoded;
            if (status == SONY2FUJI_STATUS_OK && recipe.rasterInput) {
                status = sony2fuji_load_display_image(recipe.inputPath.c_str(), &decoded.value);
                request.input_pixels = decoded.value.data;
                request.input_width = decoded.value.width;
                request.input_height = decoded.value.height;
                request.input_pixel_format = decoded.value.pixel_format;
                request.input_color_space = SONY2FUJI_COLOR_SRGB;
                request.input_is_linear = 0;
            }
            if (status == SONY2FUJI_STATUS_OK) {
                if (analyze) {
                    status = sony2fuji_session_render_rgba16(sessionPtr, &request, &sdrDiagRgba16.value);
                } else {
                    status = sony2fuji_process(sessionPtr, &request, nullptr);
                }
            }
            if (status != SONY2FUJI_STATUS_OK) sourceError = sony2fuji_session_x3f_error(sessionPtr);
            if (status == SONY2FUJI_STATUS_OK && recipe.schemaVersion >= 4 &&
                (recipe.lensDistortion || recipe.lensTca || recipe.lensVignetting)) {
                sony2fuji_lens_report_v2 report{};
                if (sony2fuji_session_get_lens_report_v2(sessionPtr, &report) == SONY2FUJI_STATUS_OK) {
                    const char* states[] = {"off", "matched", "no_database", "no_camera", "no_lens", "ambiguous",
                        "no_calibration", "missing_focal_length", "embedded_geometry", "unsupported_input"};
                    const auto state = static_cast<unsigned>(report.base.state);
                    lensResult = {{"state", state < 10 ? states[state] : "unknown"},
                        {"applied_distortion", report.base.applied_distortion != 0}, {"applied_tca", report.base.applied_tca != 0},
                        {"applied_vignetting", report.applied_vignetting != 0}, {"crop_scale", report.base.crop_scale}, {"profile_id", report.base.profile.id}};
                }
            }
        }
        if (status != SONY2FUJI_STATUS_OK) return fail(statusCode(status), recipe.hdr ?
            "HDR processing failed; "+(hdrResult.error.empty() ?
                "diagnostic reason="+std::to_string(hdrResult.diagnostic.reason) : hdrResult.error) :
            (!sourceError.empty() ? sourceError :
                (status == SONY2FUJI_STATUS_OUT_OF_MEMORY ?
                    std::string("Not enough memory to finish processing; try a smaller output size") :
                    std::string(sony2fuji_status_message(status)))),status);

        if (analyze && !preview) {
            const sony2fuji_buffer& diagBuf = recipe.hdr ? hdrResult.sdrRgba16.value : sdrDiagRgba16.value;
            Json diagResult = runBshDiagnosticsOnRgba16(diagBuf, sampleQueries);
            if (jsonOutput) std::cout << machineJson(envelope(command, diagResult)) << '\n';
            else std::cout << diagResult.dump(2) + "\n";
            return 0;
        }

        Json result = {{"output_path", recipe.outputPath}, {"format", recipe.hdr && recipe.hdr->hdrOutput && !preview ? "hdr_jpeg" : formatName(recipe.outputFormat)}};
        if (recipe.hdr) {
            result["source_headroom"]=hdrResult.sourceHeadroom; result["edited_headroom"]=hdrResult.editedHeadroom;
            if (preview) result["rendition"]="sdr";
        }
        if (!lensResult.is_null()) result["lens_correction"] = std::move(lensResult);
        if (preview) {
            // Use exact FINAL + no-upscale sizing, so the preview is the final
            // result at the requested size, without interactive approximations.
            std::ifstream png(std::filesystem::u8path(recipe.outputPath), std::ios::binary);
            unsigned char header[24]{};
            png.read(reinterpret_cast<char*>(header), sizeof(header));
            if (png.gcount() != sizeof(header)) return fail("output_io_error", "Cannot inspect written preview", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
            auto dimension = [&](int offset) {
                return (uint32_t(header[offset]) << 24) | (uint32_t(header[offset + 1]) << 16) |
                    (uint32_t(header[offset + 2]) << 8) | uint32_t(header[offset + 3]);
            };
            result["width"] = dimension(16);
            result["height"] = dimension(20);
            result["long_edge"] = previewEdge;
            result["quality"] = "exact";
        }
        if (analyze) {
            const sony2fuji_buffer& diagBuf = recipe.hdr ? hdrResult.sdrRgba16.value : sdrDiagRgba16.value;
            result["diagnostics"] = runBshDiagnosticsOnRgba16(diagBuf, sampleQueries);
        }
        if (jsonOutput) std::cout << machineJson(envelope(command, result)) << '\n';
        else std::cout << "Saved: " << recipe.outputPath << '\n';
        return 0;
    } catch (const std::bad_alloc&) {
        return fail("out_of_memory", "Not enough memory; try a smaller output size", SONY2FUJI_STATUS_OUT_OF_MEMORY);
    } catch (const std::filesystem::filesystem_error& exception) {
        return fail("io_error", exception.what(), SONY2FUJI_STATUS_IO_ERROR);
    } catch (const std::exception& exception) {
        return fail("processing_error", exception.what(), SONY2FUJI_STATUS_PROCESSING_ERROR);
    }
}

int runWorkerLoop(int argc, char* argv[]) {
    if (argc != 2 || std::string(argv[1]) != "--worker") {
        std::cout << machineJson(envelope("worker", nullptr, {
            {"code", "invalid_argument"},
            {"message", "--worker cannot be combined with other CLI arguments"},
            {"status", SONY2FUJI_STATUS_INVALID_ARGUMENT}
        })) << '\n' << std::flush;
        return 1;
    }
    WorkerSessionState workerSession;
    std::streambuf* const originalStdout = std::cout.rdbuf();
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (std::all_of(line.begin(), line.end(), [](unsigned char c) { return std::isspace(c) != 0; })) {
            continue;
        }
        auto emit = [&](const std::string& payload) {
            std::cout.rdbuf(originalStdout);
            std::cout << payload;
            if (payload.empty() || payload.back() != '\n') std::cout << '\n';
            std::cout.flush();
        };
        auto emitError = [&](const std::string& code, const std::string& message, int status) {
            emit(machineJson(envelope("worker", nullptr, {
                {"code", code}, {"message", message}, {"status", status}
            })));
        };
        Json request = Json::parse(line, nullptr, false);
        if (request.is_discarded() || !request.is_object()) {
            emitError("invalid_argument", "Worker request must be a JSON object", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        if (!request.contains("protocol_version") || !request["protocol_version"].is_number_integer() ||
            request["protocol_version"].get<int>() != 1) {
            emitError("invalid_argument", "Worker request protocol_version must be 1", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        if (!request.contains("args") || !request["args"].is_array() || request["args"].empty()) {
            emitError("invalid_argument", "Worker request args must be a non-empty array of strings", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        std::vector<std::string> storage;
        storage.reserve(request["args"].size() + 1);
        storage.emplace_back(argv[0] ? argv[0] : "sony2fuji");
        bool validArgs = true;
        for (const auto& item : request["args"]) {
            if (!item.is_string()) {
                emitError("invalid_argument", "Worker request args entries must be strings", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                validArgs = false;
                break;
            }
            const std::string arg = item.get<std::string>();
            if (arg.find('\0') != std::string::npos || arg == "--worker") {
                emitError("invalid_argument", "Worker request args contain an invalid argument", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                validArgs = false;
                break;
            }
            storage.push_back(arg);
        }
        if (!validArgs) continue;
        std::vector<char*> argvVec;
        argvVec.reserve(storage.size() + 1);
        for (auto& s : storage) argvVec.push_back(s.data());
        argvVec.push_back(nullptr);

        std::ostringstream capturedStdout;
        std::cout.rdbuf(capturedStdout.rdbuf());
        try {
            (void)runAgentCommand(static_cast<int>(storage.size()), argvVec.data(), &workerSession);
        } catch (const std::exception& error) {
            std::cout.rdbuf(originalStdout);
            emitError("processing_error", error.what(), SONY2FUJI_STATUS_PROCESSING_ERROR);
            continue;
        } catch (...) {
            std::cout.rdbuf(originalStdout);
            emitError("processing_error", "Unknown worker error", SONY2FUJI_STATUS_PROCESSING_ERROR);
            continue;
        }
        std::cout.rdbuf(originalStdout);
        const std::string output = capturedStdout.str();
        if (output.empty()) {
            emitError("processing_error", "Worker command did not emit a JSON envelope", SONY2FUJI_STATUS_PROCESSING_ERROR);
        } else {
            emit(output);
        }
    }
    return 0;
}

} // namespace

int runAgentCommands(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--worker") {
            return runWorkerLoop(argc, argv);
        }
    }
    return runAgentCommand(argc, argv, nullptr);
}
} // namespace sony2fuji
