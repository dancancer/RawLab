#include "sony2fuji/ffi/sony2fuji_c.h"

#include "domain/recipe/adjustment_transfer.h"
#include "domain/store/ai_model_package.h"
#include "domain/store/batch_journal.h"
#include "domain/store/diagnostics.h"
#include "domain/store/edit_store_sqlite.h"
#include "platform/file_lock.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/edit_recipe_transfer.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

struct sony2fuji_batch_journal {
    std::unique_ptr<sony2fuji::batch::BatchJournal> impl;
    std::string lastError;
};

struct sony2fuji_diag_store {
    std::unique_ptr<sony2fuji::diagnostics::DiagnosticSessionStore> impl;
    std::string lastError;
};

namespace {

using Json = nlohmann::json;
using sony2fuji::store::dumpCompactJson;

sony2fuji_status assignBlob(const std::string& bytes, sony2fuji_blob* outBlob) {
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_blob(outBlob);
    if (bytes.empty()) return SONY2FUJI_STATUS_OK;
    void* buf = std::malloc(bytes.size());
    if (!buf) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    std::memcpy(buf, bytes.data(), bytes.size());
    outBlob->data = buf;
    outBlob->size_bytes = bytes.size();
    return SONY2FUJI_STATUS_OK;
}

void assignOptionalErrorBlob(sony2fuji_blob* outErrorBlob, const std::string& reason, const std::string& message) {
    if (!outErrorBlob) return;
    Json err = {
        {"reason", reason},
        {"message", message},
    };
    (void)assignBlob(dumpCompactJson(err), outErrorBlob);
}

void clearOptionalBlob(sony2fuji_blob* blob) {
    if (blob) {
        sony2fuji_release_blob(blob);
    }
}

sony2fuji_status mapStoreErrorStatus(const sony2fuji::platform::StoreError& e) {
    switch (e.status) {
        case 0: return SONY2FUJI_STATUS_OK;
        case 2: return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        case 3: return SONY2FUJI_STATUS_IO_ERROR;
        case 4: return SONY2FUJI_STATUS_UNSUPPORTED;
        case 5: return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        case 6: return SONY2FUJI_STATUS_OUTPUT_IO_ERROR;
        case 7: return SONY2FUJI_STATUS_CANCELLED;
        case 8: return SONY2FUJI_STATUS_AI_NOT_READY;
        default: return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status mapTransferErrorStatus(const sony2fuji::transfer::TransferError& e) {
    switch (e.reason) {
        case sony2fuji::transfer::TransferErrorReason::UnsupportedVersion:
            return SONY2FUJI_STATUS_UNSUPPORTED;
        default:
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status mapBatchErrorStatus(const sony2fuji::batch::BatchJournalError& e) {
    using K = sony2fuji::batch::BatchJournalErrorKind;
    switch (e.kind) {
        case K::UnsupportedFuture:
            return SONY2FUJI_STATUS_UNSUPPORTED;
        case K::IoError:
            return SONY2FUJI_STATUS_IO_ERROR;
        case K::CorruptEntry:
        case K::InvalidArgument:
        default:
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status mapDiagnosticErrorStatus(const sony2fuji::diagnostics::DiagnosticError& e) {
    using K = sony2fuji::diagnostics::DiagnosticErrorKind;
    switch (e.kind) {
        case K::PayloadTooLarge:
            return SONY2FUJI_STATUS_UNSUPPORTED;
        case K::EmptyDiagnostics:
        case K::InvalidEndpoint:
        case K::InvalidArgument:
        default:
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status mapAIModelErrorStatus(const sony2fuji::ai_models::AIModelPackageError& e) {
    using K = sony2fuji::ai_models::AIModelPackageErrorKind;
    switch (e.kind) {
        case K::InsufficientDiskSpace:
            return SONY2FUJI_STATUS_OUTPUT_IO_ERROR;
        case K::IoError:
            return SONY2FUJI_STATUS_IO_ERROR;
        case K::InsecureUrl:
        case K::VerificationFailed:
        case K::InvalidCatalog:
        default:
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

std::vector<std::pair<std::string, std::string>> parseExtraPathsJson(const char* extraPathsJson) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!extraPathsJson || extraPathsJson[0] == '\0') return out;
    Json parsed = Json::parse(extraPathsJson);
    if (!parsed.is_array()) {
        throw std::invalid_argument("extra_paths_json must be a JSON array");
    }
    for (const auto& item : parsed) {
        if (item.is_array() && item.size() == 2 && item[0].is_string() && item[1].is_string()) {
            out.emplace_back(item[0].get<std::string>(), item[1].get<std::string>());
        } else if (item.is_object() && item.contains("prefix") && item.contains("replacement") &&
                   item["prefix"].is_string() && item["replacement"].is_string()) {
            out.emplace_back(item["prefix"].get<std::string>(), item["replacement"].get<std::string>());
        } else {
            throw std::invalid_argument("extra_paths_json entries must be [prefix, replacement] or {prefix, replacement}");
        }
    }
    return out;
}

std::map<std::string, std::string> parseStringMapJson(const char* jsonText) {
    std::map<std::string, std::string> out;
    if (!jsonText || jsonText[0] == '\0') return out;
    Json parsed = Json::parse(jsonText);
    if (!parsed.is_object()) {
        throw std::invalid_argument("context_json must be a JSON object");
    }
    for (auto it = parsed.begin(); it != parsed.end(); ++it) {
        if (it.value().is_string()) {
            out.emplace(it.key(), it.value().get<std::string>());
        } else {
            out.emplace(it.key(), dumpCompactJson(it.value()));
        }
    }
    return out;
}

} // namespace

// ============================================================================
// Subsystem 1: AdjustmentTransfer / HDRAdjustmentTransfer / Summary
// ============================================================================

sony2fuji_status sony2fuji_transfer_validate_json(
    const char* payload_json,
    sony2fuji_blob* out_normalized_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_normalized_json);
    clearOptionalBlob(out_error_blob);
    if (!payload_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "payload_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto payload = sony2fuji::transfer::TransferPayload::parseAndValidateJson(payload_json);
        if (out_normalized_json) {
            return assignBlob(dumpCompactJson(payload.toJson()), out_normalized_json);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_capture_json(
    const char* request_json,
    sony2fuji_blob* out_payload_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_payload_json);
    clearOptionalBlob(out_error_blob);
    if (!request_json || !out_payload_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "request_json and out_payload_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json req = Json::parse(request_json);
        Json res = sony2fuji::transfer::captureTransferJson(req);
        return assignBlob(dumpCompactJson(res), out_payload_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_prepare_json(
    const char* payload_json,
    const char* target_json,
    sony2fuji_blob* out_result_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_result_json);
    clearOptionalBlob(out_error_blob);
    if (!payload_json || !target_json || !out_result_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "payload_json, target_json, and out_result_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json payloadDoc = Json::parse(payload_json);
        Json targetDoc = Json::parse(target_json);
        Json res = sony2fuji::transfer::prepareTransferJson(payloadDoc, targetDoc);
        return assignBlob(dumpCompactJson(res), out_result_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_hdr_prepare_json(
    const char* payload_json,
    const char* target_json,
    int32_t camera_raw,
    sony2fuji_blob* out_result_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_result_json);
    clearOptionalBlob(out_error_blob);
    if (!payload_json || !target_json || !out_result_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "payload_json, target_json, and out_result_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json payloadDoc = Json::parse(payload_json);
        Json targetDoc = Json::parse(target_json);
        Json res = sony2fuji::transfer::prepareHdrTransferJson(payloadDoc, targetDoc, camera_raw != 0);
        return assignBlob(dumpCompactJson(res), out_result_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_hdr_capture_json(
    const char* request_json,
    sony2fuji_blob* out_payload_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_payload_json);
    clearOptionalBlob(out_error_blob);
    if (!request_json || !out_payload_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "request_json and out_payload_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json req = Json::parse(request_json);
        Json res = sony2fuji::transfer::captureHdrBatchPayloadJson(req);
        return assignBlob(dumpCompactJson(res), out_payload_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_hdr_legacy_payload_json(
    const char* payload_json,
    sony2fuji_blob* out_legacy_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_legacy_json);
    clearOptionalBlob(out_error_blob);
    if (!payload_json || !out_legacy_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "payload_json and out_legacy_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto payload = sony2fuji::transfer::TransferPayload::parseAndValidateJson(payload_json);
        Json legacy = sony2fuji::transfer::legacyPayloadFromHdr(payload);
        return assignBlob(dumpCompactJson(legacy), out_legacy_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_summarize_json(
    const char* payload_json,
    sony2fuji_blob* out_summary_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_summary_json);
    clearOptionalBlob(out_error_blob);
    if (!payload_json || !out_summary_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "payload_json and out_summary_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto payload = sony2fuji::transfer::TransferPayload::parseAndValidateJson(payload_json);
        Json summary = sony2fuji::transfer::summarizeTransferPayload(payload);
        return assignBlob(dumpCompactJson(summary), out_summary_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_transfer_refinement_scale_json(
    const char* field_id,
    const char* value_json,
    double strength,
    sony2fuji_blob* out_scaled_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_scaled_json);
    clearOptionalBlob(out_error_blob);
    if (!field_id || !value_json || !out_scaled_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", "field_id, value_json, and out_scaled_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json val = Json::parse(value_json);
        Json scaled = sony2fuji::transfer::Refinement::scaleValue(field_id, val, strength);
        return assignBlob(dumpCompactJson(scaled), out_scaled_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_payload", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

// ============================================================================
// Subsystem 2: CanonicalEditRecipe Validation / Canonicalization / Transfer
// ============================================================================

sony2fuji_status sony2fuji_edit_recipe_validate_json(
    const char* recipe_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_error_blob);
    if (!recipe_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", "recipe_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::EditRecipe recipe;
        std::string error;
        if (!sony2fuji::parseEditRecipe(recipe_json, recipe, error)) {
            assignOptionalErrorBlob(out_error_blob, "invalid_recipe", error.empty() ? "invalid edit recipe" : error);
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_edit_recipe_canonicalize_json(
    const char* recipe_json,
    sony2fuji_blob* out_canonical_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_canonical_json);
    clearOptionalBlob(out_error_blob);
    if (!recipe_json || !out_canonical_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", "recipe_json and out_canonical_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::EditRecipe recipe;
        std::string error;
        if (!sony2fuji::parseEditRecipe(recipe_json, recipe, error)) {
            assignOptionalErrorBlob(out_error_blob, "invalid_recipe", error.empty() ? "invalid edit recipe" : error);
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        std::string canonical = sony2fuji::serializeEditRecipe(recipe);
        return assignBlob(canonical, out_canonical_json);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_edit_recipe_to_transfer_payload_json(
    const char* recipe_json,
    sony2fuji_blob* out_payload_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_payload_json);
    clearOptionalBlob(out_error_blob);
    if (!recipe_json || !out_payload_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", "recipe_json and out_payload_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        sony2fuji::EditRecipe recipe;
        std::string error;
        if (!sony2fuji::parseEditRecipe(recipe_json, recipe, error)) {
            assignOptionalErrorBlob(out_error_blob, "invalid_recipe", error.empty() ? "invalid edit recipe" : error);
            return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        }
        std::string payload = sony2fuji::recipeToTransferPayloadJson(recipe);
        return assignBlob(payload, out_payload_json);
    } catch (const sony2fuji::transfer::TransferError& e) {
        assignOptionalErrorBlob(out_error_blob, e.reasonId(), e.what());
        return mapTransferErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_recipe", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

// ============================================================================
// Subsystem 3: BatchJournal
// ============================================================================

sony2fuji_status sony2fuji_batch_journal_open(
    const char* directory_utf8,
    sony2fuji_batch_journal** out_journal
) {
    if (!directory_utf8 || !out_journal) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_journal = nullptr;
    try {
        auto wrapper = std::make_unique<sony2fuji_batch_journal>();
        wrapper->impl = std::make_unique<sony2fuji::batch::BatchJournal>(
            sony2fuji::platform::pathFromUtf8(directory_utf8));
        *out_journal = wrapper.release();
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

void sony2fuji_batch_journal_close(sony2fuji_batch_journal* journal) {
    delete journal;
}

sony2fuji_status sony2fuji_batch_journal_validate_job_json(
    const char* job_json,
    sony2fuji_blob* out_normalized_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_normalized_json);
    clearOptionalBlob(out_error_blob);
    if (!job_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "job_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        Json j = Json::parse(job_json);
        auto job = sony2fuji::batch::BatchJob::fromJson(j);
        if (out_normalized_json) {
            return assignBlob(dumpCompactJson(job.toJson()), out_normalized_json);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        assignOptionalErrorBlob(out_error_blob, "batch_journal_error", e.what());
        return mapBatchErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

int32_t sony2fuji_batch_journal_is_future_bytes(
    const uint8_t* data,
    size_t len,
    int32_t max_job_version
) {
    if (!data || len == 0) return 0;
    std::string raw(reinterpret_cast<const char*>(data), len);
    return sony2fuji::batch::isUnsupportedFutureJournal(raw, static_cast<int>(max_job_version)) ? 1 : 0;
}

uint32_t sony2fuji_batch_journal_crc32(const uint8_t* data, size_t len) {
    if (!data && len > 0) return 0u;
    return sony2fuji::batch::crc32Ieee(data, len);
}

sony2fuji_status sony2fuji_batch_journal_save_json(
    sony2fuji_batch_journal* journal,
    const char* job_json,
    sony2fuji_blob* out_generation_utf8
) {
    clearOptionalBlob(out_generation_utf8);
    if (!journal || !journal->impl || !job_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto job = sony2fuji::batch::BatchJob::fromJson(Json::parse(job_json));
        std::string gen = journal->impl->save(job);
        journal->lastError.clear();
        if (out_generation_utf8) {
            return assignBlob(gen, out_generation_utf8);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_batch_journal_record_row_json(
    sony2fuji_batch_journal* journal,
    const char* job_json,
    size_t row_index
) {
    if (!journal || !journal->impl || !job_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto job = sony2fuji::batch::BatchJob::fromJson(Json::parse(job_json));
        journal->impl->recordRow(job, row_index);
        journal->lastError.clear();
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_batch_journal_load_json(
    sony2fuji_batch_journal* journal,
    const char* job_id,
    sony2fuji_blob* out_job_json,
    int32_t* out_found
) {
    clearOptionalBlob(out_job_json);
    if (out_found) *out_found = 0;
    if (!journal || !journal->impl || !job_id || !out_job_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto loaded = journal->impl->load(job_id);
        journal->lastError.clear();
        if (!loaded.has_value()) {
            if (out_found) *out_found = 0;
            return SONY2FUJI_STATUS_OK;
        }
        if (out_found) *out_found = 1;
        return assignBlob(dumpCompactJson(loaded->toJson()), out_job_json);
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}

sony2fuji_status sony2fuji_batch_journal_pending_json(
    sony2fuji_batch_journal* journal,
    sony2fuji_blob* out_ids_json
) {
    clearOptionalBlob(out_ids_json);
    if (!journal || !journal->impl || !out_ids_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto ids = journal->impl->pending();
        journal->lastError.clear();
        return assignBlob(dumpCompactJson(Json(ids)), out_ids_json);
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}

sony2fuji_status sony2fuji_batch_journal_quarantine(
    sony2fuji_batch_journal* journal,
    const char* job_id,
    sony2fuji_blob* out_paths_json
) {
    clearOptionalBlob(out_paths_json);
    if (!journal || !journal->impl || !job_id) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto moved = journal->impl->quarantine(job_id);
        journal->lastError.clear();
        if (out_paths_json) {
            return assignBlob(dumpCompactJson(Json(moved)), out_paths_json);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}

sony2fuji_status sony2fuji_batch_journal_discard(
    sony2fuji_batch_journal* journal,
    const char* job_id
) {
    if (!journal || !journal->impl || !job_id) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        journal->impl->discard(job_id);
        journal->lastError.clear();
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::batch::BatchJournalError& e) {
        journal->lastError = e.what();
        return mapBatchErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        journal->lastError = e.what();
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        journal->lastError = e.what();
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}

const char* sony2fuji_batch_journal_last_error(const sony2fuji_batch_journal* journal) {
    if (!journal) return "";
    return journal->lastError.c_str();
}

// ============================================================================
// Subsystem 4: DiagnosticCenter
// ============================================================================

sony2fuji_status sony2fuji_diag_generate_report_id(
    int64_t epoch_seconds,
    sony2fuji_blob* out_id_utf8
) {
    clearOptionalBlob(out_id_utf8);
    if (!out_id_utf8) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        std::string id = sony2fuji::diagnostics::generateReportId(epoch_seconds);
        return assignBlob(id, out_id_utf8);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

int32_t sony2fuji_diag_is_valid_report_id(const char* report_id) {
    if (!report_id) return 0;
    return sony2fuji::diagnostics::isValidReportId(report_id) ? 1 : 0;
}

sony2fuji_status sony2fuji_diag_redact_text(
    const char* input,
    size_t max_length,
    const char* extra_paths_json,
    sony2fuji_blob* out_redacted_utf8
) {
    clearOptionalBlob(out_redacted_utf8);
    if (!input || !out_redacted_utf8) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto extra = parseExtraPathsJson(extra_paths_json);
        std::string out = sony2fuji::diagnostics::DiagnosticRedactor::cleanText(input, max_length, extra);
        return assignBlob(out, out_redacted_utf8);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_create(
    const char* env_json,
    size_t max_breadcrumbs,
    size_t max_breadcrumb_bytes,
    size_t error_capacity,
    sony2fuji_diag_store** out_store
) {
    if (!out_store) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_store = nullptr;
    try {
        sony2fuji::diagnostics::DiagnosticEnvironment env;
        if (env_json && env_json[0] != '\0') {
            env = sony2fuji::diagnostics::DiagnosticEnvironment::fromJson(Json::parse(env_json));
        }
        size_t maxBc = max_breadcrumbs > 0 ? max_breadcrumbs : sony2fuji::diagnostics::kMaxBreadcrumbs;
        size_t maxBytes = max_breadcrumb_bytes > 0 ? max_breadcrumb_bytes : sony2fuji::diagnostics::kMaxBreadcrumbBytes;
        size_t errCap = error_capacity > 0 ? error_capacity : sony2fuji::diagnostics::kDefaultErrorCapacity;
        auto wrapper = std::make_unique<sony2fuji_diag_store>();
        wrapper->impl = std::make_unique<sony2fuji::diagnostics::DiagnosticSessionStore>(env, maxBc, maxBytes, errCap);
        *out_store = wrapper.release();
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

void sony2fuji_diag_store_destroy(sony2fuji_diag_store* store) {
    delete store;
}

sony2fuji_status sony2fuji_diag_store_set_session_meta(
    sony2fuji_diag_store* store,
    const char* session_id,
    const char* started_at_iso,
    int32_t recording_active
) {
    if (!store || !store->impl || !session_id || !started_at_iso) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        store->impl->setSessionMeta(session_id, started_at_iso, recording_active != 0);
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        store->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_set_extra_paths_json(
    sony2fuji_diag_store* store,
    const char* extra_paths_json
) {
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        store->impl->setExtraPaths(parseExtraPathsJson(extra_paths_json));
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        store->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_add_breadcrumb(
    sony2fuji_diag_store* store,
    const char* level,
    const char* category,
    const char* stage,
    const char* message,
    const char* context_json,
    const char* timestamp_iso
) {
    if (!store || !store->impl || !level || !category || !stage || !message) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto ctx = parseStringMapJson(context_json);
        store->impl->addBreadcrumb(level, category, stage, message, ctx, timestamp_iso ? timestamp_iso : "");
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::diagnostics::DiagnosticError& e) {
        store->lastError = e.what();
        return mapDiagnosticErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        store->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_record_error(
    sony2fuji_diag_store* store,
    const char* error_json
) {
    if (!store || !store->impl || !error_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        Json j = Json::parse(error_json);
        if (!j.is_object()) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        std::string operation = j.value("operation", "unknown");
        std::string stage = j.value("stage", "unknown");
        std::string domain = j.value("domain", "unknown");
        int64_t code = j.value("code", int64_t{0});
        std::map<std::string, std::string> ctx;
        if (j.contains("context") && j["context"].is_object()) {
            for (auto it = j["context"].begin(); it != j["context"].end(); ++it) {
                ctx.emplace(it.key(), it.value().is_string() ? it.value().get<std::string>() : dumpCompactJson(it.value()));
            }
        }
        std::optional<int> nativeStatus;
        std::optional<int> nativeReason;
        std::optional<int> nativeField;
        if (j.contains("nativeStatus") && j["nativeStatus"].is_number_integer()) nativeStatus = j["nativeStatus"].get<int>();
        if (j.contains("nativeReason") && j["nativeReason"].is_number_integer()) nativeReason = j["nativeReason"].get<int>();
        if (j.contains("nativeField") && j["nativeField"].is_number_integer()) nativeField = j["nativeField"].get<int>();
        std::vector<sony2fuji::diagnostics::DiagnosticErrorCode> underlying;
        if (j.contains("underlying") && j["underlying"].is_array()) {
            for (const auto& item : j["underlying"]) {
                if (!item.is_object()) continue;
                sony2fuji::diagnostics::DiagnosticErrorCode ec;
                ec.domain = item.value("domain", "unknown");
                ec.code = item.value("code", int64_t{0});
                underlying.push_back(std::move(ec));
            }
        }
        std::string timestamp = j.contains("timestamp") && j["timestamp"].is_string() ? j["timestamp"].get<std::string>() : "";
        store->impl->recordError(operation, stage, domain, code, ctx, nativeStatus, nativeReason, nativeField, underlying, timestamp);
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::diagnostics::DiagnosticError& e) {
        store->lastError = e.what();
        return mapDiagnosticErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        store->lastError = e.what();
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_clear(sony2fuji_diag_store* store) {
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    store->impl->clear();
    store->lastError.clear();
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status sony2fuji_diag_store_build_bundle_json(
    const sony2fuji_diag_store* store,
    const char* user_note,
    const char* report_id_override,
    const char* created_at_iso,
    sony2fuji_blob* out_bundle_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_bundle_json);
    clearOptionalBlob(out_error_blob);
    if (!store || !store->impl || !out_bundle_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "store and out_bundle_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        std::optional<std::string> note;
        if (user_note && user_note[0] != '\0') note = std::string(user_note);
        auto bundle = store->impl->buildBundle(
            note,
            report_id_override ? std::string(report_id_override) : std::string(),
            created_at_iso ? std::string(created_at_iso) : std::string());
        Json out = {
            {"reportId", bundle.reportId},
            {"manifest", bundle.manifest},
            {"manifestJson", bundle.manifestJson},
            {"breadcrumbsJsonl", bundle.breadcrumbsJsonl},
            {"recentErrorsJson", bundle.recentErrorsJson},
            {"readmeText", bundle.readmeText},
        };
        return assignBlob(dumpCompactJson(out), out_bundle_json);
    } catch (const sony2fuji::diagnostics::DiagnosticError& e) {
        assignOptionalErrorBlob(out_error_blob, "diagnostic_error", e.what());
        return mapDiagnosticErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_validate_sls_endpoint(
    const char* url,
    int32_t allow_loopback,
    sony2fuji_blob* out_normalized_url_utf8,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_normalized_url_utf8);
    clearOptionalBlob(out_error_blob);
    if (!url) {
        assignOptionalErrorBlob(out_error_blob, "invalid_endpoint", "url must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        std::string normalized = sony2fuji::diagnostics::validateSlsEndpoint(url, allow_loopback != 0);
        if (out_normalized_url_utf8) {
            return assignBlob(normalized, out_normalized_url_utf8);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::diagnostics::DiagnosticError& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_endpoint", e.what());
        return mapDiagnosticErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_endpoint", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_diag_store_build_sls_payload_json(
    const sony2fuji_diag_store* store,
    const char* user_note,
    const char* report_id_override,
    const char* created_at_iso,
    sony2fuji_blob* out_payload_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_payload_json);
    clearOptionalBlob(out_error_blob);
    if (!store || !store->impl || !out_payload_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "store and out_payload_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        std::optional<std::string> note;
        if (user_note && user_note[0] != '\0') note = std::string(user_note);
        auto bundle = store->impl->buildBundle(
            note,
            report_id_override ? std::string(report_id_override) : std::string(),
            created_at_iso ? std::string(created_at_iso) : std::string());
        Json payload = sony2fuji::diagnostics::buildSlsPayload(bundle);
        return assignBlob(dumpCompactJson(payload), out_payload_json);
    } catch (const sony2fuji::diagnostics::DiagnosticError& e) {
        assignOptionalErrorBlob(out_error_blob, "diagnostic_error", e.what());
        return mapDiagnosticErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

// ============================================================================
// Subsystem 5: AIModelPackageStore
// ============================================================================

sony2fuji_status sony2fuji_ai_model_validate_catalog_json(
    const char* catalog_json,
    const char* platform_opt,
    int32_t allow_loopback_http,
    sony2fuji_blob* out_normalized_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_normalized_json);
    clearOptionalBlob(out_error_blob);
    if (!catalog_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_catalog", "catalog_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto catalog = sony2fuji::ai_models::AIModelCatalog::parseAndValidateJson(
            catalog_json, allow_loopback_http != 0);
        if (platform_opt && platform_opt[0] != '\0') {
            const auto& desc = catalog.descriptorFor(platform_opt, allow_loopback_http != 0);
            if (out_normalized_json) {
                return assignBlob(dumpCompactJson(desc.toJson()), out_normalized_json);
            }
            return SONY2FUJI_STATUS_OK;
        }
        if (out_normalized_json) {
            Json platObj = Json::object();
            for (const auto& [k, v] : catalog.platforms) {
                platObj[k] = v.toJson();
            }
            Json out = {
                {"schemaVersion", catalog.schemaVersion},
                {"platforms", platObj},
            };
            return assignBlob(dumpCompactJson(out), out_normalized_json);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::ai_models::AIModelPackageError& e) {
        assignOptionalErrorBlob(out_error_blob, "ai_model_error", e.what());
        return mapAIModelErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_catalog", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_ai_model_verify_archive(
    const char* archive_path_utf8,
    const char* descriptor_json,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_error_blob);
    if (!archive_path_utf8 || !descriptor_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "archive_path_utf8 and descriptor_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto desc = sony2fuji::ai_models::AIModelPackageDescriptor::fromJson(Json::parse(descriptor_json));
        sony2fuji::ai_models::verifyArchiveFile(
            sony2fuji::platform::pathFromUtf8(archive_path_utf8), desc);
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::ai_models::AIModelPackageError& e) {
        assignOptionalErrorBlob(out_error_blob, "ai_model_error", e.what());
        return mapAIModelErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        assignOptionalErrorBlob(out_error_blob, "io_error", e.what());
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_ai_model_verify_package(
    const char* package_dir_utf8,
    const char* descriptor_json,
    int32_t verify_sha256_hashes,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_error_blob);
    if (!package_dir_utf8 || !descriptor_json) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "package_dir_utf8 and descriptor_json must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto desc = sony2fuji::ai_models::AIModelPackageDescriptor::fromJson(Json::parse(descriptor_json));
        sony2fuji::ai_models::verifyPackageDirectory(
            sony2fuji::platform::pathFromUtf8(package_dir_utf8), desc, verify_sha256_hashes != 0);
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::ai_models::AIModelPackageError& e) {
        assignOptionalErrorBlob(out_error_blob, "ai_model_error", e.what());
        return mapAIModelErrorStatus(e);
    } catch (const sony2fuji::platform::StoreError& e) {
        assignOptionalErrorBlob(out_error_blob, "io_error", e.what());
        return mapStoreErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_ai_model_check_disk_space(
    const char* storage_root_utf8,
    const char* descriptor_json,
    uint64_t margin_bytes,
    int32_t* out_sufficient,
    uint64_t* out_required_bytes,
    uint64_t* out_available_bytes,
    sony2fuji_blob* out_error_blob
) {
    clearOptionalBlob(out_error_blob);
    if (out_sufficient) *out_sufficient = 0;
    if (out_required_bytes) *out_required_bytes = 0;
    if (out_available_bytes) *out_available_bytes = 0;
    if (!storage_root_utf8 || !descriptor_json || !out_sufficient) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", "storage_root_utf8, descriptor_json, and out_sufficient must not be null");
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto desc = sony2fuji::ai_models::AIModelPackageDescriptor::fromJson(Json::parse(descriptor_json));
        auto res = sony2fuji::ai_models::checkDiskSpace(
            sony2fuji::platform::pathFromUtf8(storage_root_utf8), desc, margin_bytes);
        *out_sufficient = res.sufficient ? 1 : 0;
        if (out_required_bytes) *out_required_bytes = res.requiredBytes;
        if (out_available_bytes) *out_available_bytes = res.availableBytes;
        return SONY2FUJI_STATUS_OK;
    } catch (const sony2fuji::ai_models::AIModelPackageError& e) {
        assignOptionalErrorBlob(out_error_blob, "ai_model_error", e.what());
        return mapAIModelErrorStatus(e);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& e) {
        assignOptionalErrorBlob(out_error_blob, "invalid_argument", e.what());
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
}

sony2fuji_status sony2fuji_ai_model_cleanup_stale_temp(
    const char* root_dir_utf8,
    sony2fuji_blob* out_removed_paths_json
) {
    clearOptionalBlob(out_removed_paths_json);
    if (!root_dir_utf8) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    try {
        auto removed = sony2fuji::ai_models::cleanupStaleTempItems(
            sony2fuji::platform::pathFromUtf8(root_dir_utf8));
        if (out_removed_paths_json) {
            return assignBlob(dumpCompactJson(Json(removed)), out_removed_paths_json);
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}
