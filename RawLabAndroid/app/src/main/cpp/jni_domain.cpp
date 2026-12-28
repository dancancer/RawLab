#include "jni_utf8_helper.h"

namespace {

constexpr const char* kDomainExceptionClass = "com/rawlab/android/engine/DomainNativeException";

sony2fuji_batch_journal* toJournal(jlong handle) {
    return reinterpret_cast<sony2fuji_batch_journal*>(static_cast<uintptr_t>(handle));
}

sony2fuji_diag_store* toDiagStore(jlong handle) {
    return reinterpret_cast<sony2fuji_diag_store*>(static_cast<uintptr_t>(handle));
}

void throwDomainError(
    JNIEnv* env,
    sony2fuji_status status,
    const rawlab::jni_domain::BlobGuard* errBlob,
    const char* fallback) {
    std::string msg = errBlob ? errBlob->toString() : std::string();
    if (msg.empty()) {
        msg = fallback ? std::string(fallback) : std::string(sony2fuji_status_message(status));
    }
    rawlab::jni_domain::throwNativeException(env, kDomainExceptionClass, status, msg);
}

void throwJournalError(
    JNIEnv* env,
    sony2fuji_status status,
    sony2fuji_batch_journal* journal,
    const char* fallback) {
    const char* raw = journal ? sony2fuji_batch_journal_last_error(journal) : nullptr;
    std::string msg = (raw && *raw) ? std::string(raw) : std::string(fallback ? fallback : sony2fuji_status_message(status));
    rawlab::jni_domain::throwNativeException(env, kDomainExceptionClass, status, msg);
}

jstring checkBlobResult(
    JNIEnv* env,
    sony2fuji_status status,
    const rawlab::jni_domain::BlobGuard& outBlob,
    const rawlab::jni_domain::BlobGuard* errBlob,
    const char* fallback) {
    if (status != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, status, errBlob, fallback);
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, outBlob);
}

}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferValidateJson(
    JNIEnv* env, jclass, jstring payloadJson) {
    if (!payloadJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "payloadJson must not be null");
        return nullptr;
    }
    const std::string payload = rawlab::jni_domain::fromJString(env, payloadJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_validate_json(payload.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Transfer payload validation failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferCaptureJson(
    JNIEnv* env, jclass, jstring requestJson) {
    if (!requestJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "requestJson must not be null");
        return nullptr;
    }
    const std::string req = rawlab::jni_domain::fromJString(env, requestJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_capture_json(req.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Transfer capture failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferPrepareJson(
    JNIEnv* env, jclass, jstring payloadJson, jstring targetJson) {
    if (!payloadJson || !targetJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "payloadJson and targetJson must not be null");
        return nullptr;
    }
    const std::string payload = rawlab::jni_domain::fromJString(env, payloadJson);
    const std::string target = rawlab::jni_domain::fromJString(env, targetJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_prepare_json(payload.c_str(), target.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Transfer prepare failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferHdrPrepareJson(
    JNIEnv* env, jclass, jstring payloadJson, jstring targetJson, jboolean cameraRaw) {
    if (!payloadJson || !targetJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "payloadJson and targetJson must not be null");
        return nullptr;
    }
    const std::string payload = rawlab::jni_domain::fromJString(env, payloadJson);
    const std::string target = rawlab::jni_domain::fromJString(env, targetJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_hdr_prepare_json(
        payload.c_str(), target.c_str(), cameraRaw ? 1 : 0, &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "HDR transfer prepare failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferHdrCaptureJson(
    JNIEnv* env, jclass, jstring requestJson) {
    if (!requestJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "requestJson must not be null");
        return nullptr;
    }
    const std::string req = rawlab::jni_domain::fromJString(env, requestJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_hdr_capture_json(req.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "HDR transfer capture failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferHdrLegacyPayloadJson(
    JNIEnv* env, jclass, jstring payloadJson) {
    if (!payloadJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "payloadJson must not be null");
        return nullptr;
    }
    const std::string payload = rawlab::jni_domain::fromJString(env, payloadJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_hdr_legacy_payload_json(payload.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "HDR legacy payload extraction failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferSummarizeJson(
    JNIEnv* env, jclass, jstring payloadJson) {
    if (!payloadJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "payloadJson must not be null");
        return nullptr;
    }
    const std::string payload = rawlab::jni_domain::fromJString(env, payloadJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_summarize_json(payload.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Transfer summarize failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeTransferRefinementScaleJson(
    JNIEnv* env, jclass, jstring fieldId, jstring valueJson, jdouble strength) {
    if (!fieldId || !valueJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "fieldId and valueJson must not be null");
        return nullptr;
    }
    const std::string fid = rawlab::jni_domain::fromJString(env, fieldId);
    const std::string val = rawlab::jni_domain::fromJString(env, valueJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_transfer_refinement_scale_json(
        fid.c_str(), val.c_str(), static_cast<double>(strength), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Refinement scale failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeEditRecipeValidateJson(
    JNIEnv* env, jclass, jstring recipeJson) {
    if (!recipeJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "recipeJson must not be null");
        return;
    }
    const std::string recipe = rawlab::jni_domain::fromJString(env, recipeJson);
    rawlab::jni_domain::BlobGuard errBlob;
    const sony2fuji_status st = sony2fuji_edit_recipe_validate_json(recipe.c_str(), &errBlob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, st, &errBlob, "Edit recipe validation failed");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeEditRecipeCanonicalizeJson(
    JNIEnv* env, jclass, jstring recipeJson) {
    if (!recipeJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "recipeJson must not be null");
        return nullptr;
    }
    const std::string recipe = rawlab::jni_domain::fromJString(env, recipeJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_edit_recipe_canonicalize_json(recipe.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Edit recipe canonicalization failed");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeEditRecipeToTransferPayloadJson(
    JNIEnv* env, jclass, jstring recipeJson) {
    if (!recipeJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "recipeJson must not be null");
        return nullptr;
    }
    const std::string recipe = rawlab::jni_domain::fromJString(env, recipeJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_edit_recipe_to_transfer_payload_json(recipe.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Edit recipe to transfer payload failed");
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalOpen(
    JNIEnv* env, jclass, jstring directory) {
    if (!directory) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "directory must not be null");
        return 0;
    }
    const std::string dirUtf8 = rawlab::jni_domain::fromJString(env, directory);
    sony2fuji_batch_journal* journal = nullptr;
    const sony2fuji_status st = sony2fuji_batch_journal_open(dirUtf8.c_str(), &journal);
    if (st != SONY2FUJI_STATUS_OK || !journal) {
        throwJournalError(env, st, journal, "Failed to open batch journal");
        if (journal) sony2fuji_batch_journal_close(journal);
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(journal));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalClose(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_batch_journal_close(toJournal(handle));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalValidateJobJson(
    JNIEnv* env, jclass, jstring jobJson) {
    if (!jobJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "jobJson must not be null");
        return nullptr;
    }
    const std::string job = rawlab::jni_domain::fromJString(env, jobJson);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_batch_journal_validate_job_json(job.c_str(), &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Invalid batch job JSON");
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalIsFutureBytes(
    JNIEnv* env, jclass, jbyteArray rawBytes, jint maxJobVersion) {
    if (!rawBytes) return JNI_FALSE;
    const jsize len = env->GetArrayLength(rawBytes);
    if (len <= 0) return JNI_FALSE;
    jbyte* ptr = env->GetByteArrayElements(rawBytes, nullptr);
    if (!ptr) return JNI_FALSE;
    const int32_t res = sony2fuji_batch_journal_is_future_bytes(
        reinterpret_cast<const uint8_t*>(ptr), static_cast<size_t>(len), static_cast<int32_t>(maxJobVersion));
    env->ReleaseByteArrayElements(rawBytes, ptr, JNI_ABORT);
    return res != 0 ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalCrc32(JNIEnv* env, jclass, jbyteArray bytes) {
    if (!bytes) return 0;
    const jsize len = env->GetArrayLength(bytes);
    if (len == 0) return static_cast<jlong>(sony2fuji_batch_journal_crc32(nullptr, 0));
    jbyte* ptr = env->GetByteArrayElements(bytes, nullptr);
    if (!ptr) return 0;
    const uint32_t crc = sony2fuji_batch_journal_crc32(reinterpret_cast<const uint8_t*>(ptr), static_cast<size_t>(len));
    env->ReleaseByteArrayElements(bytes, ptr, JNI_ABORT);
    return static_cast<jlong>(crc) & 0xFFFFFFFFLL;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalSaveJson(
    JNIEnv* env, jclass, jlong handle, jstring jobJson) {
    auto* journal = toJournal(handle);
    if (!journal || !jobJson) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, journal, "Invalid save batch journal arguments");
        return nullptr;
    }
    const std::string job = rawlab::jni_domain::fromJString(env, jobJson);
    rawlab::jni_domain::BlobGuard genBlob;
    const sony2fuji_status st = sony2fuji_batch_journal_save_json(journal, job.c_str(), &genBlob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to save batch journal");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, genBlob);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalRecordRowJson(
    JNIEnv* env, jclass, jlong handle, jstring jobJson, jint rowIndex) {
    auto* journal = toJournal(handle);
    if (!journal || !jobJson || rowIndex < 0) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, journal, "Invalid recordRow arguments");
        return;
    }
    const std::string job = rawlab::jni_domain::fromJString(env, jobJson);
    const sony2fuji_status st = sony2fuji_batch_journal_record_row_json(journal, job.c_str(), static_cast<size_t>(rowIndex));
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to record batch row");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalLoadJson(
    JNIEnv* env, jclass, jlong handle, jstring jobId) {
    auto* journal = toJournal(handle);
    if (!journal || !jobId) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, journal, "Invalid load batch journal arguments");
        return nullptr;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, jobId);
    rawlab::jni_domain::BlobGuard outBlob;
    int32_t found = 0;
    const sony2fuji_status st = sony2fuji_batch_journal_load_json(journal, idUtf8.c_str(), &outBlob.value, &found);
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to load batch journal");
        return nullptr;
    }
    if (!found) return nullptr;
    return rawlab::jni_domain::blobToJString(env, outBlob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalPendingJson(JNIEnv* env, jclass, jlong handle) {
    auto* journal = toJournal(handle);
    if (!journal) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Batch journal is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard outBlob;
    const sony2fuji_status st = sony2fuji_batch_journal_pending_json(journal, &outBlob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to list pending batch journals");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, outBlob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalQuarantine(
    JNIEnv* env, jclass, jlong handle, jstring jobId) {
    auto* journal = toJournal(handle);
    if (!journal || !jobId) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, journal, "Invalid quarantine arguments");
        return nullptr;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, jobId);
    rawlab::jni_domain::BlobGuard outBlob;
    const sony2fuji_status st = sony2fuji_batch_journal_quarantine(journal, idUtf8.c_str(), &outBlob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to quarantine batch journal");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, outBlob);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalDiscard(
    JNIEnv* env, jclass, jlong handle, jstring jobId) {
    auto* journal = toJournal(handle);
    if (!journal || !jobId) {
        throwJournalError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, journal, "Invalid discard arguments");
        return;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, jobId);
    const sony2fuji_status st = sony2fuji_batch_journal_discard(journal, idUtf8.c_str());
    if (st != SONY2FUJI_STATUS_OK) {
        throwJournalError(env, st, journal, "Failed to discard batch journal");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeBatchJournalLastError(JNIEnv* env, jclass, jlong handle) {
    const char* err = sony2fuji_batch_journal_last_error(toJournal(handle));
    return rawlab::jni_domain::toJString(env, err ? std::string(err) : std::string());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagGenerateReportId(JNIEnv* env, jclass, jlong epochSeconds) {
    rawlab::jni_domain::BlobGuard outBlob;
    const sony2fuji_status st = sony2fuji_diag_generate_report_id(static_cast<int64_t>(epochSeconds), &outBlob.value);
    return checkBlobResult(env, st, outBlob, nullptr, "Failed to generate report id");
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagIsValidReportId(JNIEnv* env, jclass, jstring reportId) {
    if (!reportId) return JNI_FALSE;
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, reportId);
    return sony2fuji_diag_is_valid_report_id(idUtf8.c_str()) != 0 ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagRedactText(
    JNIEnv* env, jclass, jstring input, jint maxLength, jstring extraPathsJson) {
    if (!input) return rawlab::jni_domain::toJString(env, std::string());
    const std::string text = rawlab::jni_domain::fromJString(env, input);
    const std::string extra = extraPathsJson ? rawlab::jni_domain::fromJString(env, extraPathsJson) : std::string();
    rawlab::jni_domain::BlobGuard outBlob;
    const sony2fuji_status st = sony2fuji_diag_redact_text(
        text.c_str(),
        maxLength > 0 ? static_cast<size_t>(maxLength) : 0,
        extraPathsJson ? extra.c_str() : nullptr,
        &outBlob.value);
    return checkBlobResult(env, st, outBlob, nullptr, "Failed to redact diagnostic text");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagValidateSlsEndpoint(
    JNIEnv* env, jclass, jstring url, jboolean allowLoopback) {
    if (!url) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "SLS endpoint must not be null");
        return nullptr;
    }
    const std::string urlUtf8 = rawlab::jni_domain::fromJString(env, url);
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_diag_validate_sls_endpoint(
        urlUtf8.c_str(), allowLoopback ? 1 : 0, &outBlob.value, &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Invalid SLS endpoint");
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreCreate(
    JNIEnv* env, jclass, jstring envJson, jint maxBreadcrumbs, jint maxBreadcrumbBytes, jint errorCapacity) {
    if (!envJson || maxBreadcrumbs < 0 || maxBreadcrumbBytes < 0 || errorCapacity < 0) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Invalid diag store create args");
        return 0;
    }
    const std::string envUtf8 = rawlab::jni_domain::fromJString(env, envJson);
    sony2fuji_diag_store* store = nullptr;
    const sony2fuji_status st = sony2fuji_diag_store_create(
        envUtf8.c_str(),
        static_cast<size_t>(maxBreadcrumbs),
        static_cast<size_t>(maxBreadcrumbBytes),
        static_cast<size_t>(errorCapacity),
        &store);
    if (st != SONY2FUJI_STATUS_OK || !store) {
        throwDomainError(env, st, nullptr, "Failed to create diagnostic session store");
        if (store) sony2fuji_diag_store_destroy(store);
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(store));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreDestroy(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_diag_store_destroy(toDiagStore(handle));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreSetSessionMeta(
    JNIEnv* env, jclass, jlong handle, jstring sessionId, jstring startedAtIso, jboolean recordingActive) {
    auto* store = toDiagStore(handle);
    if (!store || !sessionId || !startedAtIso) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Invalid session meta arguments");
        return;
    }
    const std::string sid = rawlab::jni_domain::fromJString(env, sessionId);
    const std::string ts = rawlab::jni_domain::fromJString(env, startedAtIso);
    const sony2fuji_status st = sony2fuji_diag_store_set_session_meta(
        store, sid.c_str(), ts.c_str(), recordingActive ? 1 : 0);
    if (st != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, st, nullptr, "Failed to set diagnostic session meta");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreSetExtraPathsJson(
    JNIEnv* env, jclass, jlong handle, jstring extraPathsJson) {
    auto* store = toDiagStore(handle);
    if (!store) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Diagnostic store is closed");
        return;
    }
    const std::string extra = extraPathsJson ? rawlab::jni_domain::fromJString(env, extraPathsJson) : std::string();
    const sony2fuji_status st = sony2fuji_diag_store_set_extra_paths_json(
        store, extraPathsJson ? extra.c_str() : nullptr);
    if (st != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, st, nullptr, "Failed to set extra paths");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreAddBreadcrumb(
    JNIEnv* env, jclass, jlong handle,
    jstring level, jstring category, jstring stage, jstring message, jstring contextJson, jstring timestampIso) {
    auto* store = toDiagStore(handle);
    if (!store || !level || !category || !stage || !message) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Invalid breadcrumb arguments");
        return;
    }
    const std::string lvl = rawlab::jni_domain::fromJString(env, level);
    const std::string cat = rawlab::jni_domain::fromJString(env, category);
    const std::string stg = rawlab::jni_domain::fromJString(env, stage);
    const std::string msg = rawlab::jni_domain::fromJString(env, message);
    const std::string ctx = contextJson ? rawlab::jni_domain::fromJString(env, contextJson) : std::string();
    const std::string ts = timestampIso ? rawlab::jni_domain::fromJString(env, timestampIso) : std::string();
    const sony2fuji_status st = sony2fuji_diag_store_add_breadcrumb(
        store, lvl.c_str(), cat.c_str(), stg.c_str(), msg.c_str(),
        contextJson ? ctx.c_str() : nullptr,
        timestampIso ? ts.c_str() : nullptr);
    if (st != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, st, nullptr, "Failed to add breadcrumb");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreRecordError(
    JNIEnv* env, jclass, jlong handle, jstring errorJson) {
    auto* store = toDiagStore(handle);
    if (!store || !errorJson) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Invalid recordError arguments");
        return;
    }
    const std::string json = rawlab::jni_domain::fromJString(env, errorJson);
    const sony2fuji_status st = sony2fuji_diag_store_record_error(store, json.c_str());
    if (st != SONY2FUJI_STATUS_OK) {
        throwDomainError(env, st, nullptr, "Failed to record diagnostic error");
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreClear(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_diag_store_clear(toDiagStore(handle));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreBuildBundleJson(
    JNIEnv* env, jclass, jlong handle, jstring userNote, jstring reportIdOverride, jstring createdAtIso) {
    auto* store = toDiagStore(handle);
    if (!store) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Diagnostic store is closed");
        return nullptr;
    }
    const std::string note = userNote ? rawlab::jni_domain::fromJString(env, userNote) : std::string();
    const std::string rid = reportIdOverride ? rawlab::jni_domain::fromJString(env, reportIdOverride) : std::string();
    const std::string ts = createdAtIso ? rawlab::jni_domain::fromJString(env, createdAtIso) : std::string();
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_diag_store_build_bundle_json(
        store,
        userNote ? note.c_str() : nullptr,
        reportIdOverride ? rid.c_str() : nullptr,
        createdAtIso ? ts.c_str() : nullptr,
        &outBlob.value,
        &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Failed to build diagnostic bundle");
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeDiagStoreBuildSlsPayloadJson(
    JNIEnv* env, jclass, jlong handle, jstring userNote, jstring reportIdOverride, jstring createdAtIso) {
    auto* store = toDiagStore(handle);
    if (!store) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Diagnostic store is closed");
        return nullptr;
    }
    const std::string note = userNote ? rawlab::jni_domain::fromJString(env, userNote) : std::string();
    const std::string rid = reportIdOverride ? rawlab::jni_domain::fromJString(env, reportIdOverride) : std::string();
    const std::string ts = createdAtIso ? rawlab::jni_domain::fromJString(env, createdAtIso) : std::string();
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status st = sony2fuji_diag_store_build_sls_payload_json(
        store,
        userNote ? note.c_str() : nullptr,
        reportIdOverride ? rid.c_str() : nullptr,
        createdAtIso ? ts.c_str() : nullptr,
        &outBlob.value,
        &errBlob.value);
    return checkBlobResult(env, st, outBlob, &errBlob, "Failed to build SLS payload");
}

// 按需下载的 AI 模型包。描述符 JSON 都来自 nativeAiModelDescriptorJson。
extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeAiModelDescriptorJson(
    JNIEnv* env, jclass, jstring catalogJson, jstring platform, jboolean allowLoopbackHttp) {
    const std::string catalog = rawlab::jni_domain::fromJString(env, catalogJson);
    const std::string key = rawlab::jni_domain::fromJString(env, platform);
    if (key.empty()) {
        throwDomainError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "platform must not be empty");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard outBlob, errBlob;
    const sony2fuji_status status = sony2fuji_ai_model_validate_catalog_json(
        catalog.c_str(), key.c_str(), allowLoopbackHttp ? 1 : 0, &outBlob.value, &errBlob.value);
    return checkBlobResult(env, status, outBlob, &errBlob, "Invalid AI model catalog");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeAiModelVerifyArchive(
    JNIEnv* env, jclass, jstring archivePath, jstring descriptorJson) {
    const std::string path = rawlab::jni_domain::fromJString(env, archivePath);
    const std::string descriptor = rawlab::jni_domain::fromJString(env, descriptorJson);
    rawlab::jni_domain::BlobGuard errBlob;
    const sony2fuji_status status = sony2fuji_ai_model_verify_archive(path.c_str(), descriptor.c_str(), &errBlob.value);
    if (status != SONY2FUJI_STATUS_OK) throwDomainError(env, status, &errBlob, "Invalid AI model archive");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeAiModelVerifyPackage(
    JNIEnv* env, jclass, jstring packageDirectory, jstring descriptorJson, jboolean verifyHashes) {
    const std::string directory = rawlab::jni_domain::fromJString(env, packageDirectory);
    const std::string descriptor = rawlab::jni_domain::fromJString(env, descriptorJson);
    rawlab::jni_domain::BlobGuard errBlob;
    const sony2fuji_status status = sony2fuji_ai_model_verify_package(
        directory.c_str(), descriptor.c_str(), verifyHashes ? 1 : 0, &errBlob.value);
    if (status != SONY2FUJI_STATUS_OK) throwDomainError(env, status, &errBlob, "Invalid AI model package");
}

// 空间够时返回 0，否则返回一共需要多少字节。
extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeAiModelMissingDiskSpace(
    JNIEnv* env, jclass, jstring storageRoot, jstring descriptorJson, jlong marginBytes) {
    const std::string root = rawlab::jni_domain::fromJString(env, storageRoot);
    const std::string descriptor = rawlab::jni_domain::fromJString(env, descriptorJson);
    int32_t sufficient = 0;
    uint64_t required = 0u, available = 0u;
    rawlab::jni_domain::BlobGuard errBlob;
    const sony2fuji_status status = sony2fuji_ai_model_check_disk_space(
        root.c_str(), descriptor.c_str(), static_cast<uint64_t>(marginBytes), &sufficient, &required, &available, &errBlob.value);
    if (status != SONY2FUJI_STATUS_OK) throwDomainError(env, status, &errBlob, "Unable to check disk space");
    return status != SONY2FUJI_STATUS_OK || sufficient ? 0 : static_cast<jlong>(required);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_DomainNative_nativeAiModelCleanupStaleTemp(JNIEnv* env, jclass, jstring storageRoot) {
    const std::string root = rawlab::jni_domain::fromJString(env, storageRoot);
    const sony2fuji_status status = sony2fuji_ai_model_cleanup_stale_temp(root.c_str(), nullptr);
    if (status != SONY2FUJI_STATUS_OK) throwDomainError(env, status, nullptr, "Unable to remove temporary AI model files");
}
