#include "domain/store/gui_store_internal.h"
#include "domain/store/gui_store_tone_curve.h"

#include "codecs/raw/x3f_processor.h"
#include "domain/effects/wavelet_denoise.h"
#include "domain/store/edit_store_internal.h"
#include "sony2fuji/processing_version.h"

#include <filesystem>
#include <unordered_set>

namespace sony2fuji {
namespace gui_store {

namespace {

using platform::MacFileIdentity;
using platform::StoreError;
using platform::WindowsFileIdentity;
using store::EditStoreSqlite;
using store::PresetCallbacks;
using store::StorePlatform;
using store::dumpCompactJson;
using store::hdrSupportedFields;
using store::isStrictIntJson;
using store::parseStrictJsonObject;
using store::validateRecipeContext;
using store::validateTransferValues;

GuiStoreResult makeError(const StoreError& err) {
    GuiStoreStatus status = GuiStoreStatus::InvalidArgument;
    switch (err.status) {
        case 2: status = GuiStoreStatus::InvalidArgument; break;
        case 3: status = GuiStoreStatus::IoError; break;
        case 4: status = GuiStoreStatus::Unsupported; break;
        case 5: status = GuiStoreStatus::OutOfMemory; break;
        case 6: status = GuiStoreStatus::OutputIoError; break;
        case 7: status = GuiStoreStatus::Cancelled; break;
        case 8: status = GuiStoreStatus::AiNotReady; break;
        default: status = GuiStoreStatus::InvalidArgument; break;
    }
    return GuiStoreResult{false, status, err.code, err.what(), ""};
}

store::AutoSnapshotOptions readAutoSnapshotOptions(const Json& req, bool enabledByDefault) {
    store::AutoSnapshotOptions autoSnap;
    autoSnap.enabled = enabledByDefault;
    if (req.contains("auto_snapshot") && !req.at("auto_snapshot").is_null()) {
        if (!req.at("auto_snapshot").is_boolean()) {
            throw StoreError(2, "invalid_argument", "auto_snapshot must be a boolean");
        }
        autoSnap.enabled = req.at("auto_snapshot").get<bool>();
    }
    if (req.contains("snapshot_session_id") && !req.at("snapshot_session_id").is_null()) {
        if (!req.at("snapshot_session_id").is_string() || req.at("snapshot_session_id").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "snapshot_session_id must be a nonempty string");
        }
        autoSnap.sessionId = req.at("snapshot_session_id").get<std::string>();
    }
    if (req.contains("snapshot_name") && !req.at("snapshot_name").is_null()) {
        if (!req.at("snapshot_name").is_string() || req.at("snapshot_name").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "snapshot_name must be a nonempty string");
        }
        autoSnap.snapshotName = req.at("snapshot_name").get<std::string>();
    }
    return autoSnap;
}

constexpr int kNewPhotoProcessingVersion = static_cast<int>(ProcessingVersion::BasicV5);

// 没有记录的照片从五端编辑器的新照片起点开始；降噪数值与 Shared/specs/adjustment-fields-v1.json 的 new_raw_default 一致。
// 不能用于已有记录：旧记录缺版本字段时另有读法，换成新默认会让老照片变样。
void applyNewPhotoDefaults(ParsedAdjustments& adj, const std::string& path, bool isRaster) {
    if (adj.explicitInputs.count("processing_version") == 0) adj.procVer = kNewPhotoProcessingVersion;
    const bool callerSetDenoise = adj.explicitInputs.count("wavelet") > 0 || adj.explicitNulls.count("wavelet") > 0;
    if (!callerSetDenoise && usesBasicV5Controls(static_cast<ProcessingVersion>(adj.procVer)) &&
        !isRaster && !hasX3fExtension(path) && waveletDenoiseAvailable()) {
        adj.wavelet = ParsedAdjustments::Wavelet{true, 0.0, 10.0, 0.0, "custom"};
    }
}

void parseSyncTargetArgs(
    const Json& req,
    std::string& filmId,
    std::optional<std::string>& masterRecipeId,
    bool& fromOriginal
) {
    if (req.contains("film_id") && !req.at("film_id").is_null()) {
        if (!req.at("film_id").is_string()) throw StoreError(2, "invalid_argument", "film_id must be a string");
        filmId = req.at("film_id").get<std::string>();
    }
    if (req.contains("master_recipe_id") && !req.at("master_recipe_id").is_null()) {
        if (!req.at("master_recipe_id").is_string() || req.at("master_recipe_id").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "master_recipe_id must be a nonempty string or null");
        }
        masterRecipeId = req.at("master_recipe_id").get<std::string>();
    }
    if (req.contains("from_original") && !req.at("from_original").is_null()) {
        if (!req.at("from_original").is_boolean()) throw StoreError(2, "invalid_argument", "from_original must be a boolean");
        fromOriginal = req.at("from_original").get<bool>();
    }
}

// 没有记录的照片在编辑前的样子，写成与真实记录相同的格式，恢复快照时才会回到原来的画面。
std::string newPhotoRecordJson(bool isWindows, const GuiStoreFileIdentity& identity, bool isRaster) {
    ParsedAdjustments untouched = parseAndValidateAdjustments(Json::object(), isRaster, "", std::nullopt);
    applyNewPhotoDefaults(untouched, identity.path, isRaster);
    bool hadExisting = false;
    Json state;
    const EditStoreSqlite::EditSyncBridgeContext noRecord;
    return (isWindows ? buildWindowsBridgeUpdate(noRecord, identity, untouched, isRaster, hadExisting, state)
                      : buildMacBridgeUpdate(noRecord, identity, untouched, isRaster, hadExisting, state)).rawRecordSlice;
}

}


std::optional<GuiStorePlatform> currentHostPlatform() {
#if defined(__APPLE__)
    return GuiStorePlatform::MacOS;
#elif defined(_WIN32)
    return GuiStorePlatform::Windows;
#elif defined(__linux__) && !defined(__ANDROID__)
    return GuiStorePlatform::Linux;
#else
    return std::nullopt;
#endif
}

GuiStoreResult savePresetFromRequestJson(const std::string& requestJson, const GuiStoreOptions& options) {
    try {
        const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");
        static const std::unordered_set<std::string> kAllowedReq = {
            "data_dir", "name", "values", "is_raw", "processing_version",
            "overwrite", "recipe_context", "hdr_processing_version",
        };
        for (const auto& kv : req.items()) {
            if (kAllowedReq.find(kv.key()) == kAllowedReq.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported save_preset request field: " + kv.key());
            }
        }
        if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "save_preset requires nonempty string 'data_dir'");
        }
        if (!req.contains("name") || !req.at("name").is_string()) {
            throw StoreError(2, "invalid_argument", "save_preset requires string 'name'");
        }
        if (!req.contains("values") || !req.at("values").is_object()) {
            throw StoreError(2, "invalid_argument", "save_preset requires object 'values'");
        }

        const std::string dataDirStr = req.at("data_dir").get<std::string>();
        const std::string rawName = req.at("name").get<std::string>();
        const std::string normalizedName = platform::normalizePresetNameUtf8(rawName);
        if (normalizedName.empty()) {
            throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
        }

        std::optional<int> hdrProcVer;
        if (req.contains("hdr_processing_version") && !req.at("hdr_processing_version").is_null()) {
            int64_t hv = 0;
            if (!isStrictIntJson(req.at("hdr_processing_version"), hv) || hv < 1 || hv > 10) {
                throw StoreError(2, "invalid_argument", "hdr_processing_version must be 1..10");
            }
            hdrProcVer = static_cast<int>(hv);
        }

        bool effectiveIsRaw = !hdrProcVer.has_value();
        if (req.contains("is_raw") && !req.at("is_raw").is_null()) {
            if (!req.at("is_raw").is_boolean()) {
                throw StoreError(2, "invalid_argument", "is_raw must be a boolean");
            }
            effectiveIsRaw = req.at("is_raw").get<bool>();
        }

        int procVer = kNewPhotoProcessingVersion;
        if (req.contains("processing_version")) {
            int64_t pv = 0;
            if (!isStrictIntJson(req.at("processing_version"), pv) ||
                !validProcessingVersion(pv)) {
                throw StoreError(2, "invalid_argument", "processing_version must be 1, 2, 3, 4, or 5");
            }
            procVer = static_cast<int>(pv);
        }

        bool overwrite = false;
        if (req.contains("overwrite")) {
            if (!req.at("overwrite").is_boolean()) {
                throw StoreError(2, "invalid_argument", "overwrite must be a boolean");
            }
            overwrite = req.at("overwrite").get<bool>();
        }

        Json recipeCtx = nullptr;
        const Json* recipeCtxPtr = nullptr;
        if (req.contains("recipe_context") && !req.at("recipe_context").is_null()) {
            recipeCtx = req.at("recipe_context");
            validateRecipeContext(recipeCtx);
            recipeCtxPtr = &recipeCtx;
        }

        const bool isHdr = hdrProcVer.has_value();
        const Json& values = req.at("values");
        validateTransferValues(values, isHdr, hdrProcVer, effectiveIsRaw, recipeCtxPtr);

        const std::filesystem::path dataDir = platform::pathFromUtf8(dataDirStr);
        const GuiStorePlatform presetPlatform = options.targetPlatform.has_value()
            ? *options.targetPlatform
            : currentHostPlatform().value_or(GuiStorePlatform::MacOS);
        const auto storePlatform = presetPlatform == GuiStorePlatform::Windows
            ? StorePlatform::Windows
            : StorePlatform::MacOS;
        auto store = EditStoreSqlite::openPresetsOnly(dataDir, storePlatform);
        PresetCallbacks callbacks{options.clockMillis, options.generateUuid};
        const auto outcome = store->savePresetWithJsonBridge(
            normalizedName,
            overwrite,
            isHdr,
            hdrProcVer,
            effectiveIsRaw,
            procVer,
            recipeCtx,
            values,
            callbacks);

        const Json result = {
            {"action", outcome.action},
            {"id", outcome.id},
            {"name", outcome.name},
            {"presets_file", platform::pathToUtf8(outcome.presetsJsonPath)},
        };
        return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", dumpCompactJson(result)};
    } catch (const StoreError& err) {
        return makeError(err);
    } catch (const std::bad_alloc&) {
        return GuiStoreResult{false, GuiStoreStatus::OutOfMemory, "out_of_memory", "Out of memory", ""};
    } catch (const std::exception& err) {
        return GuiStoreResult{false, GuiStoreStatus::InvalidArgument, "invalid_argument", err.what(), ""};
    }
}

namespace {

void resolveRelocatedPhotoBeforeBridgeSync(
    store::EditStoreSqlite& store,
    bool isWindows,
    const GuiStoreFileIdentity& identity) {
    Json curIdObj;
    if (isWindows) {
        curIdObj = {
            {"Path", identity.path},
            {"Length", identity.size},
            {"Modified", identity.winModifiedTicks},
            {"Created", identity.winCreatedTicks},
        };
        if (!identity.winFileId.empty()) {
            curIdObj["FileID"] = identity.winFileId;
        }
    } else {
        curIdObj = {
            {"fileNumber", identity.macFileNumber},
            {"modified", identity.macModified},
            {"path", identity.path},
            {"size", identity.size},
        };
    }
    (void)store.resolveEditJson(identity.path, store::dumpCompactJson(curIdObj), /*allowCloudDownload=*/true);
}

GuiStoreFileIdentity readSyncPhotoIdentity(
    const std::string& photoPathStr,
    GuiStorePlatform target,
    const GuiStoreOptions& options) {
    if (options.readIdentity) {
        return options.readIdentity(photoPathStr, target);
    }
    GuiStoreFileIdentity identity;
    if (target == GuiStorePlatform::MacOS || target == GuiStorePlatform::Linux) {
        const MacFileIdentity macId = platform::readMacFileIdentity(platform::pathFromUtf8(photoPathStr));
        identity.path = macId.path;
        identity.size = macId.size;
        identity.macModified = macId.modified;
        identity.macFileNumber = macId.fileNumber;
    } else {
        const WindowsFileIdentity winId = platform::readWindowsFileIdentity(platform::pathFromUtf8(photoPathStr));
        identity.path = winId.path;
        identity.size = winId.length;
        identity.winModifiedTicks = winId.modified;
        identity.winCreatedTicks = winId.created;
        identity.winFileId = winId.fileId;
    }
    return identity;
}

}  // namespace

GuiStoreResult syncPhotoEditFromRequestJson(const std::string& requestJson, const GuiStoreOptions& options) {
    try {
        const std::optional<GuiStorePlatform> target = options.targetPlatform.has_value()
            ? options.targetPlatform
            : currentHostPlatform();
        if (!target.has_value()) {
            throw StoreError(4, "unsupported", "sync_photo_edit targets macOS, Windows, or Linux desktop RawLab");
        }

        const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");
        static const std::unordered_set<std::string> kAllowedReq = {
            "data_dir", "photo_path", "adjustments", "is_raster", "film_id", "master_recipe_id",
            "from_original",
            "source_kind", "source_note", "source_timestamp_ms", "provenance",
            "auto_snapshot", "snapshot_session_id", "snapshot_name",
        };
        for (const auto& kv : req.items()) {
            if (kAllowedReq.find(kv.key()) == kAllowedReq.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported sync_photo_edit request field: " + kv.key());
            }
        }
        if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires nonempty string 'data_dir'");
        }
        if (!req.contains("photo_path") || !req.at("photo_path").is_string() || req.at("photo_path").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires nonempty string 'photo_path'");
        }
        if (!req.contains("adjustments") || !req.at("adjustments").is_object()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires object 'adjustments'");
        }
        if (!req.contains("is_raster") || !req.at("is_raster").is_boolean()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires boolean 'is_raster'");
        }

        std::string filmId;
        std::optional<std::string> masterRecipeId;
        bool fromOriginal = false;
        parseSyncTargetArgs(req, filmId, masterRecipeId, fromOriginal);

        const bool isRaster = req.at("is_raster").get<bool>();
        const int64_t nowMs = platform::currentUnixMillis();
        const store::EditProvenance prov = store::parseAndValidateEditProvenance(
            req, store::EditProvenance{"agent_mcp", "", nowMs});

        store::AutoSnapshotOptions autoSnap = readAutoSnapshotOptions(req, prov.sourceKind != "user");
        std::string autoSnapshotId;
        autoSnap.outSnapshotId = &autoSnapshotId;
        autoSnap.createdAtMs = prov.sourceTimestampMs > 0 ? prov.sourceTimestampMs : nowMs;

        Json adjustments = req.at("adjustments");
        // 代理送回的图像蒙版不带 data，要等锁内读到照片当前的蒙版才能补齐校验；其他字段先校验，不合格就不碰存储。
        const bool lacksMaskData = store::lacksRasterData(adjustments.value("local_masks", Json()));
        Json checkable = adjustments;
        if (lacksMaskData) checkable.erase("local_masks");
        ParsedAdjustments parsedAdj = parseAndValidateAdjustments(
            checkable, isRaster, filmId, masterRecipeId, ExistingStoreCurveContext{/*deferOmittedAlgorithm=*/true});
        parsedAdj.fromOriginal = fromOriginal;

        const std::string dataDirStr = req.at("data_dir").get<std::string>();
        const std::string photoPathStr = req.at("photo_path").get<std::string>();
        const GuiStoreFileIdentity identity = readSyncPhotoIdentity(photoPathStr, *target, options);

        const std::filesystem::path dataDir = platform::pathFromUtf8(dataDirStr);
        const std::filesystem::path editsFile = platform::resolveControlledSubpath(dataDir, "Edits", "edits.json");
        const bool isWindows = (*target == GuiStorePlatform::Windows);
        std::error_code ignored;
        if (lacksMaskData && !std::filesystem::exists(editsFile, ignored) &&
            !std::filesystem::exists(platform::resolveControlledSubpath(dataDir, "Edits", "edits.db"), ignored)) {
            // 还没有任何编辑记录，补不齐；先拒绝，免得留下一个空的编辑库。
            (void)store::fillRasterMaskData(adjustments.at("local_masks"), "");
        }
        auto store = EditStoreSqlite::openEditsOnly(dataDir, isWindows ? StorePlatform::Windows : StorePlatform::MacOS);

        resolveRelocatedPhotoBeforeBridgeSync(*store, isWindows, identity);

        if (autoSnap.enabled) autoSnap.newPhotoRecordJson = newPhotoRecordJson(isWindows, identity, isRaster);

        bool hadExisting = false;
        Json resultMeta;
        std::vector<std::string> syncNotes;
        store->syncEditWithJsonBridge(isWindows, identity.path, [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
            syncNotes.clear();
            const bool filledMasks = adjustments.contains("local_masks") &&
                store::fillRasterMaskData(adjustments.at("local_masks"), ctx.existingRecordJson.value_or(""));
            if (filledMasks || parsedAdj.needsInLockToneCurveResolution) {
                ToneCurveAlgorithm existingCurveAlgo = ToneCurveAlgorithm::PerChannel;
                const bool existingCurveWasDefault = fromOriginal ||
                    inspectExistingStoreToneCurve(ctx.existingRecordJson, isWindows, existingCurveAlgo);
                parsedAdj = parseAndValidateAdjustments(
                    adjustments,
                    isRaster,
                    filmId,
                    masterRecipeId,
                    ExistingStoreCurveContext{
                        /*deferOmittedAlgorithm=*/false,
                        existingCurveWasDefault,
                        existingCurveAlgo,
                        &syncNotes,
                    });
                parsedAdj.fromOriginal = fromOriginal;
            }
            ParsedAdjustments applied = parsedAdj;
            if (!ctx.existingRecordJson.has_value()) applyNewPhotoDefaults(applied, identity.path, isRaster);
            if (!isWindows) {
                Json finalState;
                auto update = buildMacBridgeUpdate(ctx, identity, applied, isRaster, hadExisting, finalState);
                update.provenance = prov;
                std::string finalFilmId;
                if (finalState.contains("filmID") && finalState.at("filmID").is_string()) {
                    finalFilmId = finalState.at("filmID").get<std::string>();
                }
                resultMeta = {
                    {"filmID", finalFilmId},
                    {"masterRecipeID", finalState.contains("masterRecipeID") ? finalState.at("masterRecipeID") : Json(nullptr)},
                };
                return update;
            }
            auto update = buildWindowsBridgeUpdate(ctx, identity, applied, isRaster, hadExisting, resultMeta);
            update.provenance = prov;
            return update;
        }, autoSnap);

        Json result = {
            {"action", hadExisting ? "updated" : "created"},
            {"photo_path", identity.path},
            {"edits_file", platform::pathToUtf8(editsFile)},
            {"filmID", resultMeta.value("filmID", "")},
            {"masterRecipeID", resultMeta.value("masterRecipeID", Json(nullptr))},
            {"source_kind", prov.sourceKind},
            {"source_note", prov.sourceNote},
            {"source_timestamp_ms", prov.sourceTimestampMs},
            {"auto_snapshot_id", autoSnapshotId.empty() ? Json(nullptr) : Json(autoSnapshotId)},
        };
        if (!syncNotes.empty()) {
            result["notes"] = syncNotes;
        }
        return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", dumpCompactJson(result)};
    } catch (const StoreError& err) {
        return makeError(err);
    } catch (const std::bad_alloc&) {
        return GuiStoreResult{false, GuiStoreStatus::OutOfMemory, "out_of_memory", "Out of memory", ""};
    } catch (const std::exception& err) {
        return GuiStoreResult{false, GuiStoreStatus::InvalidArgument, "invalid_argument", err.what(), ""};
    }
}

GuiStoreResult completeSnapshotImageMasks(const std::string& requestJson, const std::string& currentEditJson) {
    try {
        Json request = Json::parse(requestJson, nullptr, false);
        const bool isText = request.is_object() && request.contains("payload_json");
        Json payload = request.is_object() ? request.value(isText ? "payload_json" : "payload", Json()) : Json();
        // 格式不对的请求原样交回，由创建快照的一步报错。
        if (isText) payload = payload.is_string() ? Json::parse(payload.get<std::string>(), nullptr, false) : Json();
        Json* settings = store::settingsInEdit(payload);
        std::vector<Json> lists;
        for (const char* key : {"localMasks", "LocalMasks", "local_masks"}) {
            if (!settings || !settings->contains(key)) continue;
            lists.push_back(std::move(settings->at(key)));
            settings->erase(key);
        }
        const bool strayRaster = store::mentionsRaster(payload);
        bool hasImageMask = strayRaster;
        for (Json& masks : lists) hasImageMask = store::fillRasterMaskData(masks, currentEditJson) || hasImageMask;
        if (!hasImageMask) return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", requestJson};
        // 恢复快照时只读设置里的一份蒙版列表，写在别处或另有一份的恢复不出来。
        if (strayRaster || lists.size() != 1) {
            throw StoreError(2, "invalid_argument", "Snapshot payload must hold its image masks in one list, settings.localMasks");
        }
        (void)parseAndValidateAdjustments(Json{{"local_masks", lists.front()}}, false, "", std::nullopt);
        // 只有这一种写法恢复得出来：Windows 的设置读 LocalMasks，其他的读 localMasks。
        const bool isWindows = payload.contains("Settings") || settings->contains("SettingsVersion") || settings->contains("Values");
        (*settings)[isWindows ? "LocalMasks" : "localMasks"] = std::move(lists.front());
        if (isText) (void)store::parseStrictJsonObject(request.at("payload_json").get<std::string>(), 2, "invalid_argument");
        request[isText ? "payload_json" : "payload"] = isText ? Json(dumpCompactJson(payload)) : payload;
        return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", dumpCompactJson(request)};
    } catch (const StoreError& err) {
        return makeError(err);
    }
}

bool isHdrTransferFieldSupported(const std::string& field, int hdrProcessingVersion) {
    return hdrSupportedFields(hdrProcessingVersion).count(field) != 0;
}

}
}
