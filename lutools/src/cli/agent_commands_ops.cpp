#include "agent_commands_internal.h"
#include "bsh_cli_report.h"
#include "ipc_takeover_client.h"
#include "sony2fuji/gui_store.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/ffi/sony2fuji_photo_identity.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace sony2fuji {
namespace cli_detail {
namespace {

struct OwnedBlob {
    sony2fuji_blob value{};
    ~OwnedBlob() { sony2fuji_release_blob(&value); }
    std::string str() const {
        return value.data ? std::string(static_cast<const char*>(value.data), value.size_bytes) : std::string();
    }
};

std::pair<std::string, std::string> parseXmpErrorBlob(const OwnedBlob& errBlob, sony2fuji_status st) {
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
}

int writeXmpOutputLook(
    const AgentCommandOptions& opts,
    sony2fuji_xmp_kind xmpKind,
    Json& report
) {
    if (xmpKind != SONY2FUJI_XMP_KIND_ENHANCED_PROFILE) {
        return failCommand(opts, statusCode(SONY2FUJI_STATUS_UNSUPPORTED),
            "[not_enhanced_profile] --output-look requires an Enhanced Profile .xmp containing RGBTable or LookTable",
            SONY2FUJI_STATUS_UNSUPPORTED);
    }
    OwnedBlob cubeBlob, metaBlob, convErrBlob;
    const sony2fuji_status convStatus = sony2fuji_xmp_convert_enhanced_profile_file(
        opts.importXmpFile.c_str(), &cubeBlob.value, &metaBlob.value, &convErrBlob.value);
    if (convStatus != SONY2FUJI_STATUS_OK) {
        const auto [errCode, errMsg] = parseXmpErrorBlob(convErrBlob, convStatus);
        return failCommand(opts, errCode, errMsg, static_cast<int>(convStatus));
    }
    const std::filesystem::path outPath = std::filesystem::u8path(opts.outputLookFile);
    std::error_code fsEc;
    if (std::filesystem::is_symlink(outPath, fsEc)) {
        return failCommand(opts, "invalid_argument", "Output look path cannot be a symbolic link", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    const std::filesystem::path parent = outPath.parent_path();
    if (!parent.empty()) {
        if (std::filesystem::is_symlink(parent, fsEc) || !std::filesystem::is_directory(parent, fsEc)) {
            return failCommand(opts, "output_io_error", "Output look parent directory does not exist or is invalid", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
        }
    }
    if (std::filesystem::exists(outPath, fsEc) && !opts.xmpOverwrite) {
        return failCommand(opts, statusCode(SONY2FUJI_STATUS_OUTPUT_IO_ERROR),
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
        return failCommand(opts, "output_io_error", "Temporary output look path cannot be a symbolic link", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
    }
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            return failCommand(opts, "output_io_error", "Cannot open temporary output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
        }
        const std::string cubeBytes = cubeBlob.str();
        out.write(cubeBytes.data(), static_cast<std::streamsize>(cubeBytes.size()));
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(tmpPath, fsEc);
            return failCommand(opts, "output_io_error", "Failed writing output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
        }
    }
    std::filesystem::rename(tmpPath, outPath, fsEc);
    if (fsEc) {
        std::filesystem::remove(tmpPath, fsEc);
        return failCommand(opts, "output_io_error", "Failed finalizing output look file", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
    }
    report["output_look_path"] = opts.outputLookFile;
    return 0;
}

int saveXmpPreset(const AgentCommandOptions& opts, Json& report) {
    if (!report.contains("preset_payload") || !report.at("preset_payload").is_object() ||
        !report.at("preset_payload").contains("values") ||
        report.at("preset_payload").at("values").empty()) {
        return failCommand(opts, statusCode(SONY2FUJI_STATUS_INVALID_ARGUMENT),
            "[no_mappable_preset_values] XMP file contains no mappable parametric preset values",
            SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    std::string resolvedName = opts.xmpName;
    if (resolvedName.empty() && report.contains("profile_name") && report.at("profile_name").is_string()) {
        resolvedName = report.at("profile_name").get<std::string>();
    }
    if (resolvedName.empty()) {
        resolvedName = std::filesystem::u8path(opts.importXmpFile).stem().u8string();
    }
    const Json& srcMeta = report.at("preset_payload").contains("source")
        ? report.at("preset_payload").at("source")
        : Json::object();
    Json presetReq = {
        {"name", resolvedName},
        {"values", report.at("preset_payload").at("values")},
        {"is_raw", srcMeta.value("is_raw", false)},
        {"processing_version", srcMeta.value("processing_version", static_cast<int>(ProcessingVersion::BasicV5))},
        {"overwrite", opts.xmpOverwrite},
    };
    if (!opts.xmpDataDir.empty()) presetReq["data_dir"] = opts.xmpDataDir;
    const auto saveRes = gui_store::savePresetFromRequestJson(presetReq.dump());
    if (!saveRes.ok) {
        return failCommand(opts, saveRes.code, saveRes.message, static_cast<int>(saveRes.status));
    }
    report["saved_preset"] = Json::parse(saveRes.resultJson);
    return 0;
}

int mergeTakeoverProvenance(const AgentCommandOptions& opts, Json& params) {
    Json prov = params.contains("provenance") && params.at("provenance").is_object()
        ? params.at("provenance")
        : Json::object();
    if (!opts.cliSourceKind.empty()) {
        if (prov.contains("source_kind") && prov.at("source_kind").is_string() &&
            prov.at("source_kind").get<std::string>() != opts.cliSourceKind) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-kind and provenance.source_kind");
        }
        prov["source_kind"] = opts.cliSourceKind;
    } else if (!prov.contains("source_kind")) {
        prov["source_kind"] = "agent_cli";
    }
    if (opts.seenSourceNote) {
        if (prov.contains("source_note") && prov.at("source_note").is_string() &&
            prov.at("source_note").get<std::string>() != opts.cliSourceNote) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-note and provenance.source_note");
        }
        prov["source_note"] = opts.cliSourceNote;
    }
    if (opts.cliSourceTimestampMs.has_value()) {
        if (prov.contains("source_timestamp_ms") && prov.at("source_timestamp_ms").is_number_integer() &&
            prov.at("source_timestamp_ms").get<int64_t>() != *opts.cliSourceTimestampMs) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-timestamp-ms and provenance.source_timestamp_ms");
        }
        prov["source_timestamp_ms"] = *opts.cliSourceTimestampMs;
    }
    params["provenance"] = std::move(prov);
    return 0;
}

int applySyncPhotoEditCliFlags(
    const AgentCommandOptions& opts,
    const std::string& requestJson,
    std::string& effectiveJson
) {
    Json reqObj;
    std::string parseError;
    if (!parseStrictJsonObjectCli(requestJson, reqObj, parseError)) {
        return failCommand(opts, "invalid_argument", parseError, SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    const bool hasTopKind = reqObj.contains("source_kind") && !reqObj.at("source_kind").is_null();
    const bool hasNestedKind = reqObj.contains("provenance") && reqObj.at("provenance").is_object() &&
        reqObj.at("provenance").contains("source_kind") && !reqObj.at("provenance").at("source_kind").is_null();
    if (!opts.cliSourceKind.empty()) {
        if (hasTopKind && reqObj.at("source_kind").is_string() && reqObj.at("source_kind").get<std::string>() != opts.cliSourceKind) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-kind and request source_kind", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        reqObj["source_kind"] = opts.cliSourceKind;
    } else if (!hasTopKind && !hasNestedKind) {
        reqObj["source_kind"] = "agent_cli";
    }
    if (opts.seenSourceNote) {
        if (reqObj.contains("source_note") && reqObj.at("source_note").is_string() &&
            reqObj.at("source_note").get<std::string>() != opts.cliSourceNote) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-note and request source_note", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        reqObj["source_note"] = opts.cliSourceNote;
    }
    if (opts.cliSourceTimestampMs.has_value()) {
        if (reqObj.contains("source_timestamp_ms") && reqObj.at("source_timestamp_ms").is_number_integer() &&
            reqObj.at("source_timestamp_ms").get<int64_t>() != *opts.cliSourceTimestampMs) {
            return failCommand(opts, "invalid_argument", "Conflicting --source-timestamp-ms and request source_timestamp_ms", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        reqObj["source_timestamp_ms"] = *opts.cliSourceTimestampMs;
    }
    if (opts.cliAutoSnapshot.has_value()) reqObj["auto_snapshot"] = *opts.cliAutoSnapshot;
    if (!opts.cliSnapshotSessionId.empty()) reqObj["snapshot_session_id"] = opts.cliSnapshotSessionId;
    if (!opts.cliSnapshotName.empty()) reqObj["snapshot_name"] = opts.cliSnapshotName;
    effectiveJson = reqObj.dump(-1, ' ', false, Json::error_handler_t::replace);
    return 0;
}

int parseStorePlatform(
    const AgentCommandOptions& opts,
    const Json& req,
    sony2fuji_store_platform& outPlat
) {
    outPlat =
#if defined(_WIN32)
        SONY2FUJI_STORE_PLATFORM_WINDOWS;
#elif defined(__APPLE__)
        SONY2FUJI_STORE_PLATFORM_MACOS;
#else
        SONY2FUJI_STORE_PLATFORM_CANONICAL;
#endif
    if (req.contains("platform") && !req.at("platform").is_null()) {
        if (!req.at("platform").is_string()) {
            return failCommand(opts, "invalid_argument", "Snapshot request 'platform' must be a string", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        const std::string pStr = req.at("platform").get<std::string>();
        if (pStr == "canonical") outPlat = SONY2FUJI_STORE_PLATFORM_CANONICAL;
        else if (pStr == "macos") outPlat = SONY2FUJI_STORE_PLATFORM_MACOS;
        else if (pStr == "ios") outPlat = SONY2FUJI_STORE_PLATFORM_IOS;
        else if (pStr == "windows") outPlat = SONY2FUJI_STORE_PLATFORM_WINDOWS;
        else if (pStr == "android") outPlat = SONY2FUJI_STORE_PLATFORM_ANDROID;
        else {
            return failCommand(opts, "invalid_argument", "Unsupported snapshot store platform: " + pStr, SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
    }
    return 0;
}

// 给代理看的回复不带图像蒙版数据。损坏的快照行只有原文，解析不了，提到图像蒙版时整段不放进回复；数据库里的原文不动。
void stripRasterMaskData(Json& value) {
    if (value.is_object()) {
        const auto raster = value.find("raster");
        if (raster != value.end() && raster->is_object()) raster->erase("data");
        const auto raw = value.find("raw_unusable_blob");
        if (raw != value.end() && raw->is_string()) {
            // 依次是原文、嵌在 JSON 字符串里的原文、按十六进制给出的原文。
            for (const char* mark : {"\"raster\"", "\"raster\\\"", "22726173746572"}) {
                if (raw->get_ref<const std::string&>().find(mark) != std::string::npos) {
                    *raw = "omitted: this damaged row contains an image mask";
                    break;
                }
            }
        }
    }
    if (value.is_structured()) {
        for (Json& child : value) stripRasterMaskData(child);
    }
}

int dispatchSnapshotOp(
    const AgentCommandOptions& opts,
    const Json& req,
    sony2fuji_store* rawStore,
    Json& result,
    sony2fuji_status& opSt
) {
    OwnedBlob blob;
    opSt = SONY2FUJI_STATUS_OK;
    if (opts.snapshotsList) {
        if (!req.contains("photo_key") || !req.at("photo_key").is_string() || req.at("photo_key").get<std::string>().empty()) {
            return failCommand(opts, "invalid_argument", "snapshots_list requires nonempty string 'photo_key'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        const std::string photoKey = req.at("photo_key").get<std::string>();
        std::string rendition;
        if (req.contains("rendition") && !req.at("rendition").is_null()) {
            if (!req.at("rendition").is_string()) {
                return failCommand(opts, "invalid_argument", "snapshots_list 'rendition' must be a string", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            }
            rendition = req.at("rendition").get<std::string>();
        }
        OwnedBlob resolved;
        (void)sony2fuji_edits_resolve(rawStore, photoKey.c_str(), nullptr, 1, &resolved.value);
        opSt = sony2fuji_edits_snapshots_list(rawStore, photoKey.c_str(), rendition.c_str(), &blob.value);
        if (opSt == SONY2FUJI_STATUS_OK) result = Json::parse(blob.str());
    } else if (opts.snapshotsCreate) {
        Json createReq = Json::object();
        for (const char* k : {"photo_key", "rendition", "name", "schema_version",
                              "payload", "payload_json", "snapshot_id",
                              "created_at", "created_at_ms", "updated_at", "updated_at_ms"}) {
            if (req.contains(k)) createReq[k] = req.at(k);
        }
        OwnedBlob current;
        int32_t found = 0;
        if (createReq.contains("photo_key") && createReq.at("photo_key").is_string()) {
            const std::string pk = createReq.at("photo_key").get<std::string>();
            OwnedBlob resolved;
            (void)sony2fuji_edits_resolve(rawStore, pk.c_str(), nullptr, 1, &resolved.value);
            (void)sony2fuji_edits_get(rawStore, pk.c_str(), 0, &found, &current.value);
        }
        const auto completed = gui_store::completeSnapshotImageMasks(
            createReq.dump(-1, ' ', false, Json::error_handler_t::replace), current.str());
        if (!completed.ok) return failCommand(opts, completed.code, completed.message, SONY2FUJI_STATUS_INVALID_ARGUMENT);
        opSt = sony2fuji_edits_snapshots_create(rawStore, completed.resultJson.c_str(), &blob.value);
        if (opSt == SONY2FUJI_STATUS_OK) result = Json::parse(blob.str());
    } else if (opts.snapshotsGet) {
        if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
            return failCommand(opts, "invalid_argument", "snapshots_get requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        const std::string sid = req.at("snapshot_id").get<std::string>();
        int32_t found = 0;
        opSt = sony2fuji_edits_snapshots_get(rawStore, sid.c_str(), &found, &blob.value);
        if (opSt == SONY2FUJI_STATUS_OK) {
            result = found
                ? Json{{"found", true}, {"snapshot", Json::parse(blob.str())}}
                : Json{{"found", false}, {"snapshot", nullptr}};
        }
    } else if (opts.snapshotsRename) {
        if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
            return failCommand(opts, "invalid_argument", "snapshots_rename requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        std::string newName;
        if (req.contains("name") && req.at("name").is_string()) {
            newName = req.at("name").get<std::string>();
        } else if (req.contains("new_name") && req.at("new_name").is_string()) {
            newName = req.at("new_name").get<std::string>();
        } else {
            return failCommand(opts, "invalid_argument", "snapshots_rename requires string 'name'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        const std::string sid = req.at("snapshot_id").get<std::string>();
        opSt = sony2fuji_edits_snapshots_rename(rawStore, sid.c_str(), newName.c_str(), &blob.value);
        if (opSt == SONY2FUJI_STATUS_OK) result = Json::parse(blob.str());
    } else if (opts.snapshotsDelete) {
        if (!req.contains("snapshot_id") || !req.at("snapshot_id").is_string() || req.at("snapshot_id").get<std::string>().empty()) {
            return failCommand(opts, "invalid_argument", "snapshots_delete requires nonempty string 'snapshot_id'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
        }
        const std::string sid = req.at("snapshot_id").get<std::string>();
        int32_t deleted = 0;
        opSt = sony2fuji_edits_snapshots_delete(rawStore, sid.c_str(), &deleted);
        if (opSt == SONY2FUJI_STATUS_OK) result = Json{{"deleted", deleted != 0}, {"snapshot_id", sid}};
    }
    // 只有按 id 取单个快照是用来恢复的，需要完整蒙版；其余回复给代理看，不带图像数据。
    if (!opts.snapshotsGet) stripRasterMaskData(result);
    return 0;
}

int handleSnapshotCommand(const AgentCommandOptions& opts, const std::string& requestJson, Json& result) {
    Json req;
    std::string parseError;
    if (!parseStrictJsonObjectCli(requestJson, req, parseError)) {
        return failCommand(opts, "invalid_argument", parseError, SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
        return failCommand(opts, "invalid_argument", "Snapshot request requires nonempty string 'data_dir'", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }
    const std::string dataDir = req.at("data_dir").get<std::string>();
    sony2fuji_store_platform plat = SONY2FUJI_STORE_PLATFORM_CANONICAL;
    if (const int rc = parseStorePlatform(opts, req, plat); rc != 0) return rc;

    sony2fuji_store* rawStore = nullptr;
    const sony2fuji_status openSt = sony2fuji_store_open(dataDir.c_str(), plat, &rawStore);
    std::unique_ptr<sony2fuji_store, decltype(&sony2fuji_store_close)> storeGuard(rawStore, sony2fuji_store_close);
    if (openSt != SONY2FUJI_STATUS_OK || !rawStore) {
        const char* errMsg = rawStore ? sony2fuji_store_last_error(rawStore) : nullptr;
        return failCommand(opts, statusCode(openSt),
            (errMsg && *errMsg) ? std::string(errMsg) : std::string("Failed to open edit store"), openSt);
    }
    sony2fuji_status opSt = SONY2FUJI_STATUS_OK;
    if (const int rc = dispatchSnapshotOp(opts, req, rawStore, result, opSt); rc != 0) return rc;
    if (opSt != SONY2FUJI_STATUS_OK) {
        const char* errMsg = sony2fuji_store_last_error(rawStore);
        return failCommand(opts, statusCode(opSt),
            (errMsg && *errMsg) ? std::string(errMsg) : std::string(sony2fuji_status_message(opSt)), opSt);
    }
    return 0;
}

}

int handleImportXmpCommand(const AgentCommandOptions& opts) {
    if (opts.importXmpFile.empty()) {
        return failCommand(opts, "invalid_argument", "--import-xmp requires a file path", 2);
    }
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer || opts.info || opts.preview ||
        opts.analyze || !opts.rawSamples.empty() || opts.seenEdge || !opts.lensDatabase.empty() ||
        opts.syncPhotoEdit || opts.isSnapshotCommand || !opts.requestFile.empty() || opts.seenGpu) {
        return failCommand(opts, "invalid_argument", "--import-xmp cannot be combined with other commands", 2);
    }
    sony2fuji_xmp_kind xmpKind = SONY2FUJI_XMP_KIND_UNKNOWN;
    OwnedBlob jsonBlob, errBlob;
    const sony2fuji_status inspectStatus = sony2fuji_xmp_inspect_file(
        opts.importXmpFile.c_str(), &xmpKind, &jsonBlob.value, &errBlob.value);
    if (inspectStatus != SONY2FUJI_STATUS_OK) {
        const auto [errCode, errMsg] = parseXmpErrorBlob(errBlob, inspectStatus);
        return failCommand(opts, errCode, errMsg, static_cast<int>(inspectStatus));
    }
    Json report = Json::parse(jsonBlob.str());
    if (!opts.outputLookFile.empty()) {
        if (const int rc = writeXmpOutputLook(opts, xmpKind, report); rc != 0) return rc;
    }
    if (opts.savePreset) {
        if (const int rc = saveXmpPreset(opts, report); rc != 0) return rc;
    }
    if (opts.jsonOutput) {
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

int handleTakeoverCommand(const AgentCommandOptions& opts) {
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer || opts.info || opts.preview ||
        opts.analyze || !opts.rawSamples.empty() || opts.seenEdge || !opts.lensDatabase.empty() || opts.seenGpu ||
        opts.isImportXmp || opts.isProbeInputProfile || opts.isListDngProfiles || opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand) {
        return failCommand(opts, "invalid_argument", "--takeover cannot be combined with other commands");
    }
    Json params = Json::object();
    std::string method = opts.takeoverMethod;
    if (!opts.requestFile.empty()) {
        std::ifstream reqStream(std::filesystem::u8path(opts.requestFile), std::ios::binary);
        if (!reqStream) {
            return failCommand(opts, "io_error", "Cannot read request file: " + opts.requestFile, SONY2FUJI_STATUS_IO_ERROR);
        }
        std::string rawReq((std::istreambuf_iterator<char>(reqStream)), std::istreambuf_iterator<char>());
        Json parsedReq;
        std::string parseErr;
        if (!parseStrictJsonObjectCli(rawReq, parsedReq, parseErr)) {
            return failCommand(opts, "invalid_argument", parseErr);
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
        return failCommand(opts, "invalid_argument", "--takeover requires --method <name> or 'method' in --request");
    }
    if (method == "apply_edits") {
        if (const int rc = mergeTakeoverProvenance(opts, params); rc != 0) return rc;
    }
    const auto ipcRes = cli_ipc::callWindowTakeover(method, params, opts.takeoverWindowId, opts.takeoverIpcDir);
    if (!ipcRes.ok) {
        return failCommand(opts, ipcRes.errorCode, ipcRes.errorMessage, nullptr);
    }
    if (opts.jsonOutput) {
        std::cout << machineJson(envelope("takeover", ipcRes.result)) << '\n';
    } else {
        std::cout << ipcRes.result.dump(2) << '\n';
    }
    return 0;
}

int handleStoreCommand(const AgentCommandOptions& opts) {
    const int storeCmdCount = (opts.savePreset ? 1 : 0) + (opts.syncPhotoEdit ? 1 : 0) +
        (opts.snapshotsList ? 1 : 0) + (opts.snapshotsCreate ? 1 : 0) + (opts.snapshotsGet ? 1 : 0) +
        (opts.snapshotsRename ? 1 : 0) + (opts.snapshotsDelete ? 1 : 0);
    const Json invalidStatus = opts.isSnapshotCommand ? Json(SONY2FUJI_STATUS_INVALID_ARGUMENT) : Json(2);
    if (storeCmdCount > 1)
        return failCommand(opts, "invalid_argument", "Store persistence commands cannot be combined with each other", invalidStatus);
    if (!opts.recipeFile.empty() || !opts.inputFile.empty() || opts.printRecipe || opts.printTransfer || opts.info || opts.preview ||
        opts.analyze || !opts.rawSamples.empty() || opts.seenEdge || !opts.lensDatabase.empty() || opts.seenGpu)
        return failCommand(opts, "invalid_argument", "Store persistence commands cannot be combined with image commands", invalidStatus);
    if (opts.requestFile.empty())
        return failCommand(opts, "invalid_argument", "--" + opts.command + " requires --request <file>", invalidStatus);
    std::ifstream reqStream(std::filesystem::u8path(opts.requestFile), std::ios::binary);
    if (!reqStream)
        return failCommand(opts, "io_error", "Cannot read request file: " + opts.requestFile, SONY2FUJI_STATUS_IO_ERROR);
    std::string requestJson((std::istreambuf_iterator<char>(reqStream)), std::istreambuf_iterator<char>());
    if (reqStream.bad())
        return failCommand(opts, "io_error", "Failed reading request file: " + opts.requestFile, SONY2FUJI_STATUS_IO_ERROR);

    Json result;
    if (opts.savePreset || opts.syncPhotoEdit) {
        std::string effectiveRequestJson = requestJson;
        if (opts.syncPhotoEdit) {
            if (const int rc = applySyncPhotoEditCliFlags(opts, requestJson, effectiveRequestJson); rc != 0) return rc;
        }
        const auto res = opts.savePreset
            ? gui_store::savePresetFromRequestJson(effectiveRequestJson)
            : gui_store::syncPhotoEditFromRequestJson(effectiveRequestJson);
        if (!res.ok) return failCommand(opts, res.code, res.message, static_cast<int>(res.status));
        result = Json::parse(res.resultJson);
    } else {
        if (const int rc = handleSnapshotCommand(opts, requestJson, result); rc != 0) return rc;
    }

    if (opts.jsonOutput) {
        std::cout << machineJson(envelope(opts.command, result)) << '\n';
    } else {
        result["protocol_version"] = 1;
        std::cout << machineJson(result) << '\n';
    }
    return 0;
}

sony2fuji_status executeSdrRender(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    WorkerSessionState* workerSession,
    OwnedFfiBuffer& sdrDiagRgba16,
    Json& lensResult,
    Json& captureSharpeningResult,
    AiRenderOutcome& aiOutcome,
    std::string& sourceError
) {
    DiagnosticsToStderr diagnostics;
    aiOutcome = {};
    captureSharpeningResult = nullptr;
    std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)> ownedSession(nullptr, sony2fuji_session_destroy);
    sony2fuji_session* sessionPtr = nullptr;
    sony2fuji_status status = acquireCliSession(
        workerSession, opts.lensDatabase, opts.hasGpuOverride, opts.gpuMode, ownedSession, sessionPtr);
    if (status == SONY2FUJI_STATUS_OK && !opts.aiDenoiseEnabled && workerSession) {
        status = workerSession->disableAiIfNeeded();
    }
    if (status == SONY2FUJI_STATUS_OK) {
        EditRecipe canonicalSource = recipe;
        if (opts.analyze && canonicalSource.outputPath.empty()) {
            canonicalSource.outputPath = "unused-analyze.png";
            canonicalSource.outputFormat = SONY2FUJI_OUTPUT_PNG;
        }
        const std::string canonicalJson = serializeEditRecipe(canonicalSource);
        if (opts.aiDenoiseEnabled) {
            if (!prepareCliAiDenoise(opts, recipe, sessionPtr, workerSession, canonicalJson, aiOutcome)) {
                return aiOutcome.status;
            }
        } else {
            status = sony2fuji_apply_params(sessionPtr, canonicalJson.c_str());
        }
    }
    if (status != SONY2FUJI_STATUS_OK) {
        sourceError = sessionErrorDetail(sessionPtr);
        return status;
    }
    auto request = recipe.toRequest();
    if (opts.analyze && !opts.preview) {
        request.output_target = SONY2FUJI_TARGET_BUFFER;
        request.output_format = SONY2FUJI_OUTPUT_RGBA8;
        request.output_path = nullptr;
    }
    OwnedFfiBuffer decoded;
    if (recipe.rasterInput) {
        status = sony2fuji_load_display_image(recipe.inputPath.c_str(), &decoded.value);
        if (status != SONY2FUJI_STATUS_OK) {
            if (status == SONY2FUJI_STATUS_UNSUPPORTED) sourceError = kUnsupportedDisplayImageError;
            return status;
        }
        request.input_pixels = decoded.value.data;
        request.input_width = decoded.value.width;
        request.input_height = decoded.value.height;
        request.input_pixel_format = decoded.value.pixel_format;
        request.input_color_space = SONY2FUJI_COLOR_SRGB;
        request.input_is_linear = 0;
    }
    status = opts.analyze
        ? sony2fuji_session_render_rgba16(sessionPtr, &request, &sdrDiagRgba16.value)
        : sony2fuji_process(sessionPtr, &request, nullptr);
    if (status != SONY2FUJI_STATUS_OK) {
        classifyPostRenderAiError(opts, sessionPtr, status, aiOutcome);
        sourceError = sessionErrorDetail(sessionPtr);
    }
    if (status == SONY2FUJI_STATUS_OK && opts.aiDenoiseEnabled) {
        const char* backend = sony2fuji_session_get_ai_backend(sessionPtr);
        aiOutcome.backend = backend ? backend : "";
    }
    if (status == SONY2FUJI_STATUS_OK) {
        captureSharpeningResult = buildCaptureSharpeningResult(opts, recipe, sessionPtr);
    }
    if (status == SONY2FUJI_STATUS_OK && recipe.schemaVersion >= 4 &&
        (recipe.lensDistortion || recipe.lensTca || recipe.lensVignetting)) {
        sony2fuji_lens_report_v2 report{};
        if (sony2fuji_session_get_lens_report_v2(sessionPtr, &report) == SONY2FUJI_STATUS_OK) {
            const char* states[] = {"off", "matched", "no_database", "no_camera", "no_lens", "ambiguous",
                "no_calibration", "missing_focal_length", "embedded_geometry", "unsupported_input"};
            const auto state = static_cast<unsigned>(report.base.state);
            lensResult = {{"state", state < 10 ? states[state] : "unknown"},
                {"applied_distortion", report.base.applied_distortion != 0}, {"applied_tca", report.base.applied_tca != 0},
                {"applied_vignetting", report.applied_vignetting != 0}, {"crop_scale", report.base.crop_scale},
                {"profile_id", report.base.profile.id}};
        }
    }
    return status;
}

bool readPngSize(const std::string& path, uint32_t& width, uint32_t& height) {
    std::ifstream png(std::filesystem::u8path(path), std::ios::binary);
    unsigned char header[24]{};
    png.read(reinterpret_cast<char*>(header), sizeof(header));
    if (png.gcount() != sizeof(header)) return false;
    const auto dimension = [&](int offset) {
        return (uint32_t(header[offset]) << 24) | (uint32_t(header[offset + 1]) << 16) |
            (uint32_t(header[offset + 2]) << 8) | uint32_t(header[offset + 3]);
    };
    width = dimension(16);
    height = dimension(20);
    return true;
}

namespace {

int emitRenderResult(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    const HDRCommandResult& hdrResult,
    const OwnedFfiBuffer& sdrDiagRgba16,
    const Json& lensResult,
    const Json& captureSharpeningResult,
    const AiRenderOutcome& aiOutcome,
    const std::vector<BshSampleQueryItem>& sampleQueries
) {
    auto attachRenderMetadata = [&](Json& target) {
        if (opts.aiDenoiseEnabled) {
            target["ai_denoise"] = {
                {"mode", opts.aiDenoiseMode},
                {"strength", opts.aiStrength},
                {"backend", aiOutcome.backend},
            };
        }
        if (!captureSharpeningResult.is_null()) {
            target["capture_sharpening"] = captureSharpeningResult;
        }
    };
    if (opts.analyze && !opts.preview) {
        const sony2fuji_buffer& diagBuf = recipe.hdr ? hdrResult.sdrRgba16.value : sdrDiagRgba16.value;
        Json diagResult = runBshDiagnosticsOnRgba16(diagBuf, sampleQueries);
        if (opts.agentScopes) diagResult["agent_scopes"] = runAgentScopesOnRgba16(diagBuf, sampleQueries);
        attachRenderMetadata(diagResult);
        if (opts.jsonOutput) std::cout << machineJson(envelope(opts.command, diagResult)) << '\n';
        else std::cout << diagResult.dump(2) + "\n";
        return 0;
    }
    Json result = {{"output_path", recipe.outputPath},
        {"format", recipe.hdr && recipe.hdr->hdrOutput && !opts.preview ? "hdr_jpeg" : formatName(recipe.outputFormat)}};
    if (recipe.hdr) {
        result["source_headroom"] = hdrResult.sourceHeadroom;
        result["edited_headroom"] = hdrResult.editedHeadroom;
        if (opts.preview) result["rendition"] = "sdr";
    }
    if (!lensResult.is_null()) result["lens_correction"] = lensResult;
    attachRenderMetadata(result);
    if (opts.preview) {
        uint32_t width = 0, height = 0;
        if (!readPngSize(recipe.outputPath, width, height)) {
            return failCommand(opts, "output_io_error", "Cannot inspect written preview", SONY2FUJI_STATUS_OUTPUT_IO_ERROR);
        }
        result["width"] = width;
        result["height"] = height;
        result["long_edge"] = opts.previewEdge;
        result["quality"] = "exact";
    }
    if (opts.analyze) {
        const sony2fuji_buffer& diagBuf = recipe.hdr ? hdrResult.sdrRgba16.value : sdrDiagRgba16.value;
        result["diagnostics"] = runBshDiagnosticsOnRgba16(diagBuf, sampleQueries);
    }
    if (opts.jsonOutput) std::cout << machineJson(envelope(opts.command, result)) << '\n';
    else std::cout << "Saved: " << recipe.outputPath << '\n';
    return 0;
}

}

int handleRenderOrRecipeCommand(const AgentCommandOptions& opts, WorkerSessionState* workerSession) {
    if (opts.printTransfer && (opts.recipeFile.empty() || !opts.inputFile.empty() || opts.preview ||
            opts.printRecipe || opts.analyze || !opts.rawSamples.empty() || opts.seenEdge || !opts.lensDatabase.empty() ||
            opts.hasAnyAiFlag())) {
        return failCommand(opts, "invalid_argument", "--print-transfer requires --recipe <file> and cannot be combined with rendering");
    }
    if (opts.printRecipe && opts.hasAnyAiFlag()) {
        return failCommand(opts, "invalid_argument", "--ai-denoise cannot be combined with --print-recipe");
    }
    if (!opts.rawSamples.empty() && !opts.analyze)
        return failCommand(opts, "invalid_argument", "--sample requires --analyze");
    if ((opts.preview && (opts.previewFile.empty() || opts.printRecipe)) || (opts.seenEdge && !opts.preview && !opts.analyze))
        return failCommand(opts, "invalid_argument", "Preview requires --preview <file> and cannot be combined with validation");
    if (opts.analyze && opts.printRecipe)
        return failCommand(opts, "invalid_argument", "--analyze cannot be combined with --print-recipe");
    if (!opts.inputFile.empty() && !opts.analyze)
        return failCommand(opts, "invalid_argument", "--input requires --analyze");
    if (!opts.inputFile.empty() && !opts.recipeFile.empty())
        return failCommand(opts, "invalid_argument", "--input cannot be combined with --recipe");
    if (opts.recipeFile.empty() && opts.inputFile.empty())
        return failCommand(opts, "invalid_argument", "--recipe <file> is required");

    std::vector<BshSampleQueryItem> sampleQueries;
    sampleQueries.reserve(opts.rawSamples.size());
    for (const auto& rawSample : opts.rawSamples) {
        BshSampleQueryItem item;
        std::string sampleErr;
        if (!parseBshSampleArg(rawSample, item, sampleErr)) {
            return failCommand(opts, "invalid_argument", sampleErr);
        }
        sampleQueries.push_back(std::move(item));
    }

    EditRecipe recipe;
    std::filesystem::path recipeDiskPath;
    bool handledEarly = false;
    if (const int rc = prepareRenderRecipe(opts, recipe, recipeDiskPath, handledEarly); rc != 0 || handledEarly) {
        return rc;
    }

    if (recipe.hdr && opts.aiDenoiseEnabled) {
        return failCommand(opts, "invalid_argument",
            "HDR recipes do not support --ai-denoise", SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }

    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    std::string sourceError;
    Json lensResult = nullptr;
    Json captureSharpeningResult = nullptr;
    AiRenderOutcome aiOutcome;
    HDRCommandResult hdrResult;
    OwnedFfiBuffer sdrDiagRgba16;
    if (recipe.hdr) {
        DiagnosticsToStderr diagnostics;
        hdrResult = renderHDR(recipe, opts.preview, opts.analyze, opts.lensDatabase, workerSession, opts.hasGpuOverride, opts.gpuMode);
        status = hdrResult.status;
    } else {
        status = executeSdrRender(
            opts, recipe, workerSession, sdrDiagRgba16, lensResult, captureSharpeningResult, aiOutcome, sourceError);
    }
    if (!aiOutcome.errorCode.empty()) {
        return failCommand(opts, aiOutcome.errorCode, aiOutcome.errorMessage, aiOutcome.status);
    }
    if (status != SONY2FUJI_STATUS_OK) {
        const std::string detail = recipe.hdr
            ? "HDR processing failed; " + (hdrResult.error.empty()
                ? "diagnostic reason=" + std::to_string(hdrResult.diagnostic.reason)
                : hdrResult.error)
            : (!sourceError.empty() ? sourceError :
                (status == SONY2FUJI_STATUS_OUT_OF_MEMORY
                    ? std::string("Not enough memory to finish processing; try a smaller output size")
                    : std::string(sony2fuji_status_message(status))));
        return failCommand(opts, statusCode(status), detail, status);
    }
    return emitRenderResult(
        opts, recipe, hdrResult, sdrDiagRgba16, lensResult, captureSharpeningResult, aiOutcome, sampleQueries);
}

}
}
