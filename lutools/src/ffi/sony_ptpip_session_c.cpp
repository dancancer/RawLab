#include "sony2fuji/ffi/sony2fuji_c.h"
#include "domain/store/edit_store_sqlite.h"
#include "pipeline/tether/sony_ptpip.h"
#include "pipeline/tether/sony_ptpip_session.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct sony2fuji_sony_session {
    std::unique_ptr<sony2fuji::sony::PtpipSessionMachine> machine;
    std::string lastError;
};

namespace {

sony2fuji_status assignSessionBlob(const uint8_t* data, size_t len, sony2fuji_blob* outBlob) noexcept {
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_blob(outBlob);
    if (len == 0) return SONY2FUJI_STATUS_OK;
    void* buf = std::malloc(len);
    if (!buf) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    std::memcpy(buf, data, len);
    outBlob->data = buf;
    outBlob->size_bytes = len;
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status assignSessionTextBlob(const std::string& text, sony2fuji_blob* outBlob) noexcept {
    return assignSessionBlob(reinterpret_cast<const uint8_t*>(text.data()), text.size(), outBlob);
}

sony2fuji_sony_session_action mapStepAction(sony2fuji::sony::SessionStepAction act) noexcept {
    using A = sony2fuji::sony::SessionStepAction;
    switch (act) {
        case A::Done: return SONY2FUJI_SONY_SESSION_ACTION_DONE;
        case A::SendCmd: return SONY2FUJI_SONY_SESSION_ACTION_SEND_CMD;
        case A::RecvCmd: return SONY2FUJI_SONY_SESSION_ACTION_RECV_CMD;
        case A::OpenEvt: return SONY2FUJI_SONY_SESSION_ACTION_OPEN_EVT;
        case A::SendEvt: return SONY2FUJI_SONY_SESSION_ACTION_SEND_EVT;
        case A::RecvEvt: return SONY2FUJI_SONY_SESSION_ACTION_RECV_EVT;
        case A::SleepMs: return SONY2FUJI_SONY_SESSION_ACTION_SLEEP_MS;
        case A::Error: return SONY2FUJI_SONY_SESSION_ACTION_ERROR;
    }
    return SONY2FUJI_SONY_SESSION_ACTION_ERROR;
}

} // namespace

extern "C" {

sony2fuji_status sony2fuji_sony_session_create(
    sony2fuji_sony_session_purpose purpose,
    const uint8_t* client_guid16,
    const char* client_name,
    sony2fuji_sony_session** out_session
) {
    if (!out_session) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_session = nullptr;
    if (!client_guid16) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (purpose != SONY2FUJI_SONY_SESSION_IMPORTING && purpose != SONY2FUJI_SONY_SESSION_TETHERING) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        std::array<uint8_t, 16> guid{};
        std::memcpy(guid.data(), client_guid16, 16);
        const std::string name = (client_name && *client_name) ? client_name : "RawLab";
        const auto corePurpose = (purpose == SONY2FUJI_SONY_SESSION_TETHERING)
            ? sony2fuji::sony::SessionPurpose::Tethering
            : sony2fuji::sony::SessionPurpose::Importing;
        auto* handle = new sony2fuji_sony_session{
            std::make_unique<sony2fuji::sony::PtpipSessionMachine>(corePurpose, guid, name), ""};
        *out_session = handle;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

void sony2fuji_sony_session_destroy(sony2fuji_sony_session* session) {
    delete session;
}

sony2fuji_status sony2fuji_sony_session_begin_handshake(sony2fuji_sony_session* session, uint64_t now_ms) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginHandshake(now_ms)) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_begin_list_assets(sony2fuji_sony_session* session) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginListAssets()) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_begin_keep_alive(sony2fuji_sony_session* session) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginKeepAlive()) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_begin_finish(sony2fuji_sony_session* session) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginFinish()) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_begin_preview(
    sony2fuji_sony_session* session,
    uint32_t content,
    uint32_t file,
    uint32_t slot,
    int32_t large
) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginPreview(content, file, slot, large != 0)) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_begin_download(
    sony2fuji_sony_session* session,
    uint32_t content,
    uint32_t file,
    uint32_t slot,
    uint64_t size_bytes
) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    session->lastError.clear();
    if (!session->machine->beginDownload(content, file, slot, size_bytes)) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_step(
    sony2fuji_sony_session* session,
    uint64_t now_ms,
    sony2fuji_sony_session_action* out_action,
    size_t* out_needed_bytes,
    uint32_t* out_sleep_ms
) {
    if (!session || !session->machine || !out_action) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const auto act = session->machine->step(now_ms);
    *out_action = mapStepAction(act);
    if (out_needed_bytes) {
        if (act == sony2fuji::sony::SessionStepAction::RecvCmd) {
            *out_needed_bytes = session->machine->neededCmdBytes();
        } else if (act == sony2fuji::sony::SessionStepAction::RecvEvt) {
            *out_needed_bytes = session->machine->neededEvtBytes();
        } else {
            *out_needed_bytes = 0;
        }
    }
    if (out_sleep_ms) {
        *out_sleep_ms = (act == sony2fuji::sony::SessionStepAction::SleepMs) ? session->machine->sleepMs() : 0u;
    }
    if (act == sony2fuji::sony::SessionStepAction::Error) {
        session->lastError = session->machine->lastError();
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_feed_cmd(
    sony2fuji_sony_session* session,
    const uint8_t* data,
    size_t len
) {
    if (!session || !session->machine || (!data && len > 0)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return session->machine->feedCmdBytes(data, len) ? SONY2FUJI_STATUS_OK : SONY2FUJI_STATUS_PROCESSING_ERROR;
}

sony2fuji_status sony2fuji_sony_session_take_cmd_outgoing(
    sony2fuji_sony_session* session,
    sony2fuji_blob* out_blob
) {
    if (!session || !session->machine || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const auto bytes = session->machine->takeCmdOutgoing();
    return assignSessionBlob(bytes.data(), bytes.size(), out_blob);
}

sony2fuji_status sony2fuji_sony_session_notify_evt_opened(sony2fuji_sony_session* session) {
    if (!session || !session->machine) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!session->machine->notifyEvtOpened()) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_feed_evt(
    sony2fuji_sony_session* session,
    const uint8_t* data,
    size_t len,
    uint16_t* out_event_code,
    int32_t* out_has_event
) {
    if (out_event_code) *out_event_code = 0;
    if (out_has_event) *out_has_event = 0;
    if (!session || !session->machine || (!data && len > 0)) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    std::optional<uint16_t> evt;
    if (!session->machine->feedEvtBytes(data, len, evt)) {
        session->lastError = session->machine->lastError();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
    if (evt.has_value()) {
        if (out_event_code) *out_event_code = *evt;
        if (out_has_event) *out_has_event = 1;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_session_take_evt_outgoing(
    sony2fuji_sony_session* session,
    sony2fuji_blob* out_blob
) {
    if (!session || !session->machine || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const auto bytes = session->machine->takeEvtOutgoing();
    return assignSessionBlob(bytes.data(), bytes.size(), out_blob);
}

sony2fuji_status sony2fuji_sony_session_get_result_blob(
    const sony2fuji_sony_session* session,
    sony2fuji_blob* out_blob
) {
    if (!session || !session->machine || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const auto& data = session->machine->resultData();
    return assignSessionBlob(data.data(), data.size(), out_blob);
}

sony2fuji_status sony2fuji_sony_session_get_assets_json(
    const sony2fuji_sony_session* session,
    sony2fuji_blob* out_blob
) {
    if (!session || !session->machine || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& a : session->machine->listedAssets()) {
            arr.push_back(a.toJson());
        }
        return assignSessionTextBlob(sony2fuji::store::dumpCompactJson(arr), out_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

const char* sony2fuji_sony_session_last_error(const sony2fuji_sony_session* session) {
    if (!session) return "";
    return session->lastError.empty() ? session->machine->lastError().c_str() : session->lastError.c_str();
}

sony2fuji_status sony2fuji_sony_ssh_parse_public_key_fingerprint(
    const char* openssh_key,
    sony2fuji_blob* out_json_blob
) {
    if (out_json_blob) sony2fuji_release_blob(out_json_blob);
    if (!openssh_key || !out_json_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    auto parsed = sony2fuji::sony::parseOpenSshPublicKeyFingerprint(openssh_key);
    if (!parsed.has_value()) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    const nlohmann::json j = {
        {"key_type", parsed->keyType},
        {"fingerprint", parsed->fingerprint},
    };
    return assignSessionTextBlob(sony2fuji::store::dumpCompactJson(j), out_json_blob);
}

sony2fuji_status sony2fuji_sony_ssh_normalize_fingerprint(
    const char* fingerprint,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!fingerprint || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    auto norm = sony2fuji::sony::normalizeSshSha256Fingerprint(fingerprint);
    if (!norm.has_value()) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return assignSessionTextBlob(*norm, out_blob);
}

int32_t sony2fuji_sony_ssh_constant_time_equals(const char* lhs, const char* rhs) {
    if (!lhs || !rhs) return 0;
    return sony2fuji::sony::constantTimeEquals(lhs, rhs) ? 1 : 0;
}

int32_t sony2fuji_sony_ssh_is_permitted_host_ipv4(const char* host, int32_t allow_loopback) {
    if (!host) return 0;
    return sony2fuji::sony::isPermittedCameraHostIpv4(host, allow_loopback != 0) ? 1 : 0;
}

sony2fuji_status sony2fuji_sony_import_parse_capture_date_ms(
    uint16_t format,
    uint32_t storage,
    const char* created,
    int64_t* out_epoch_ms,
    int32_t* out_valid
) {
    if (out_epoch_ms) *out_epoch_ms = 0;
    if (out_valid) *out_valid = 0;
    if (!created || !out_epoch_ms || !out_valid) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    auto ms = sony2fuji::sony::parseCaptureDateEpochMs(format, storage, created);
    if (ms.has_value()) {
        *out_epoch_ms = *ms;
        *out_valid = 1;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_import_sample_offsets(
    uint64_t size_bytes,
    uint64_t* out_offsets3,
    int32_t* out_eligible
) {
    if (out_eligible) *out_eligible = 0;
    if (!out_offsets3 || !out_eligible) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    auto offs = sony2fuji::sony::sampleOffsets(size_bytes);
    if (offs.has_value()) {
        out_offsets3[0] = (*offs)[0];
        out_offsets3[1] = (*offs)[1];
        out_offsets3[2] = (*offs)[2];
        *out_eligible = 1;
    } else {
        out_offsets3[0] = 0;
        out_offsets3[1] = 0;
        out_offsets3[2] = 0;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_sony_import_scan_json(
    const char* request_json,
    sony2fuji_blob* out_result_blob
) {
    if (out_result_blob) sony2fuji_release_blob(out_result_blob);
    if (!request_json || !out_result_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        const auto req = nlohmann::json::parse(request_json);
        std::vector<sony2fuji::sony::CameraRemoteAsset> assets;
        if (req.contains("assets") && req.at("assets").is_array()) {
            for (const auto& aj : req.at("assets")) {
                assets.push_back(sony2fuji::sony::CameraRemoteAsset::fromJson(aj));
            }
        }
        std::map<std::string, sony2fuji::sony::CameraImportBoundary> boundaries;
        if (req.contains("boundaries") && req.at("boundaries").is_object()) {
            for (const auto& [k, v] : req.at("boundaries").items()) {
                boundaries.emplace(k, sony2fuji::sony::CameraImportBoundary::fromJson(v));
            }
        }
        const int64_t cutoffMs = req.value("cutoff_ms", int64_t(0));
        std::optional<int64_t> customCutoff;
        if (req.contains("custom_cutoff_ms") && !req.at("custom_cutoff_ms").is_null()) {
            customCutoff = req.at("custom_cutoff_ms").get<int64_t>();
        }
        std::vector<std::string> kinds = {"RAW", "JPEG"};
        if (req.contains("allowed_kinds") && req.at("allowed_kinds").is_array()) {
            kinds = req.at("allowed_kinds").get<std::vector<std::string>>();
        }
        const bool includeUndated = req.value("include_undated", true);
        std::set<std::string> savedKeys;
        if (req.contains("saved_keys") && req.at("saved_keys").is_array()) {
            for (const auto& v : req.at("saved_keys")) savedKeys.insert(v.get<std::string>());
        }
        std::set<std::string> skippedKeys;
        if (req.contains("skipped_keys") && req.at("skipped_keys").is_array()) {
            for (const auto& v : req.at("skipped_keys")) skippedKeys.insert(v.get<std::string>());
        }
        const auto scanRes = sony2fuji::sony::computeIncrementalScan(
            assets, boundaries, cutoffMs, customCutoff, kinds, includeUndated, savedKeys, skippedKeys);
        return assignSessionTextBlob(sony2fuji::store::dumpCompactJson(scanRes.toJson()), out_result_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_sony_import_bind_listing_json(
    const char* request_json,
    sony2fuji_blob* out_result_blob
) {
    if (out_result_blob) sony2fuji_release_blob(out_result_blob);
    if (!request_json || !out_result_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        const auto req = nlohmann::json::parse(request_json);
        const std::string origOwner = req.value("original_listing_owner", std::string(""));
        std::vector<sony2fuji::sony::BindListingItem> items;
        if (req.contains("items") && req.at("items").is_array()) {
            for (const auto& ij : req.at("items")) {
                sony2fuji::sony::BindListingItem bi;
                bi.itemId = ij.at("item_id").get<std::string>();
                bi.asset = sony2fuji::sony::CameraAssetSnapshot::fromJson(ij.at("asset"));
                if (ij.contains("source_digest") && ij.at("source_digest").is_string()) {
                    bi.sourceDigest = ij.at("source_digest").get<std::string>();
                }
                items.push_back(std::move(bi));
            }
        }
        std::vector<sony2fuji::sony::CameraRemoteAsset> assets;
        if (req.contains("assets") && req.at("assets").is_array()) {
            for (const auto& aj : req.at("assets")) {
                assets.push_back(sony2fuji::sony::CameraRemoteAsset::fromJson(aj));
            }
        }
        const auto bound = sony2fuji::sony::bindTransferJobToListing(origOwner, items, assets);
        nlohmann::json out = nlohmann::json::object();
        for (const auto& [k, v] : bound) out[k] = v.toJson();
        return assignSessionTextBlob(sony2fuji::store::dumpCompactJson(out), out_result_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

} // extern "C"
