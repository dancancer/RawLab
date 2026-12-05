import CSony2Fuji
import Foundation
import RawLabKit

private func takeString(_ blob: inout sony2fuji_blob) -> String {
    guard let bytes = blob.data, blob.size_bytes > 0 else { return "" }
    return String(decoding: Data(bytes: bytes, count: blob.size_bytes), as: UTF8.self)
}

private func domainError(status: sony2fuji_status, errorBlob: inout sony2fuji_blob) -> CoreBackendError {
    let raw = takeString(&errorBlob)
    if let data = raw.data(using: .utf8),
       let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
        return CoreBackendError(
            status: Int32(status.rawValue),
            reason: obj["reason"] as? String ?? "",
            message: obj["message"] as? String ?? String(cString: sony2fuji_status_message(status))
        )
    }
    return CoreBackendError(
        status: Int32(status.rawValue),
        reason: "",
        message: raw.isEmpty ? String(cString: sony2fuji_status_message(status)) : raw
    )
}

// MARK: - F16 Transfer Backend

final class CoreTransferBackendImpl: CoreTransferBackend {
    func validatePayloadJSON(_ json: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = json.withCString { sony2fuji_transfer_validate_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func captureTransferJSON(requestJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = requestJSON.withCString { sony2fuji_transfer_capture_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func prepareTransferJSON(payloadJSON: String, targetJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = payloadJSON.withCString { pPtr in
            targetJSON.withCString { tPtr in
                sony2fuji_transfer_prepare_json(pPtr, tPtr, &outBlob, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func prepareHDRTransferJSON(payloadJSON: String, targetJSON: String, cameraRaw: Bool) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = payloadJSON.withCString { pPtr in
            targetJSON.withCString { tPtr in
                sony2fuji_transfer_hdr_prepare_json(pPtr, tPtr, cameraRaw ? 1 : 0, &outBlob, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func captureHDRBatchPayloadJSON(requestJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = requestJSON.withCString { sony2fuji_transfer_hdr_capture_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func hdrToLegacyPayloadJSON(_ payloadJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = payloadJSON.withCString { sony2fuji_transfer_hdr_legacy_payload_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func summarizePayloadJSON(_ payloadJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = payloadJSON.withCString { sony2fuji_transfer_summarize_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func scaleRefinementValueJSON(fieldID: String, valueJSON: String, strength: Double) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = fieldID.withCString { fPtr in
            valueJSON.withCString { vPtr in
                sony2fuji_transfer_refinement_scale_json(fPtr, vPtr, strength, &outBlob, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }
}

// MARK: - F16 CanonicalEditRecipe Backend

final class CoreEditRecipeBackendImpl: CoreEditRecipeBackend {
    func validateJSON(_ json: String) throws {
        var errBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&errBlob) }
        let status = json.withCString { sony2fuji_edit_recipe_validate_json($0, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
    }

    func canonicalizeJSON(_ json: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = json.withCString { sony2fuji_edit_recipe_canonicalize_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func toTransferPayloadJSON(_ recipeJSON: String) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = recipeJSON.withCString { sony2fuji_edit_recipe_to_transfer_payload_json($0, &outBlob, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }
}

// MARK: - F16 BatchJournal Backend

private final class NativeBatchJournalInstance: CoreBatchJournalInstance {
    private let handle: OpaquePointer
    private let lock = NSLock()

    init(directory: URL) throws {
        var ptr: OpaquePointer?
        let status = directory.path.withCString { sony2fuji_batch_journal_open($0, &ptr) }
        guard status == SONY2FUJI_STATUS_OK, let ptr else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "batch_journal",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        self.handle = ptr
    }

    deinit {
        sony2fuji_batch_journal_close(handle)
    }

    private func error(_ status: sony2fuji_status) -> CoreBackendError {
        let msg = sony2fuji_batch_journal_last_error(handle).map { String(cString: $0) }
            ?? String(cString: sony2fuji_status_message(status))
        return CoreBackendError(status: Int32(status.rawValue), reason: "batch_journal", message: msg)
    }

    func saveJobJSON(_ jobJSON: String) throws -> String {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = jobJSON.withCString { sony2fuji_batch_journal_save_json(handle, $0, &blob) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
        return takeString(&blob)
    }

    func recordRowJSON(_ jobJSON: String, rowIndex: Int) throws {
        lock.lock(); defer { lock.unlock() }
        let status = jobJSON.withCString { sony2fuji_batch_journal_record_row_json(handle, $0, rowIndex) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
    }

    func loadJobJSON(id: String) throws -> String? {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        var found: Int32 = 0
        defer { sony2fuji_release_blob(&blob) }
        let status = id.withCString { sony2fuji_batch_journal_load_json(handle, $0, &blob, &found) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
        return found != 0 ? takeString(&blob) : nil
    }

    func pendingJobIDs() throws -> [String] {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_batch_journal_pending_json(handle, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
        let data = takeString(&blob).data(using: .utf8) ?? Data()
        return (try? JSONSerialization.jsonObject(with: data) as? [String]) ?? []
    }

    func quarantine(id: String) throws -> [String] {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = id.withCString { sony2fuji_batch_journal_quarantine(handle, $0, &blob) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
        let data = takeString(&blob).data(using: .utf8) ?? Data()
        return (try? JSONSerialization.jsonObject(with: data) as? [String]) ?? []
    }

    func discard(id: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = id.withCString { sony2fuji_batch_journal_discard(handle, $0) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status) }
    }
}

final class CoreBatchJournalBackendImpl: CoreBatchJournalBackend {
    func open(directory: URL) throws -> CoreBatchJournalInstance {
        try NativeBatchJournalInstance(directory: directory)
    }

    func validateJobJSON(_ jobJSON: String) throws {
        var errBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&errBlob) }
        let status = jobJSON.withCString { sony2fuji_batch_journal_validate_job_json($0, nil, &errBlob) }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
    }

    func isFutureBytes(_ data: Data, maxJobVersion: Int32) -> Bool {
        data.withUnsafeBytes { raw in
            guard let ptr = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else { return false }
            return sony2fuji_batch_journal_is_future_bytes(ptr, raw.count, maxJobVersion) != 0
        }
    }
}

// MARK: - F16 Diagnostics Backend

private final class NativeDiagnosticsStoreInstance: CoreDiagnosticsStoreInstance {
    private let store: OpaquePointer
    private let lock = NSLock()

    init(envJSON: String?, maxBreadcrumbs: Int, maxBreadcrumbBytes: Int, errorCapacity: Int) throws {
        var ptr: OpaquePointer?
        let status: sony2fuji_status
        if let envJSON {
            status = envJSON.withCString {
                sony2fuji_diag_store_create($0, maxBreadcrumbs, maxBreadcrumbBytes, errorCapacity, &ptr)
            }
        } else {
            status = sony2fuji_diag_store_create(nil, maxBreadcrumbs, maxBreadcrumbBytes, errorCapacity, &ptr)
        }
        guard status == SONY2FUJI_STATUS_OK, let ptr else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "diagnostics",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        self.store = ptr
    }

    deinit {
        sony2fuji_diag_store_destroy(store)
    }

    func setSessionMeta(sessionID: String, startedAtISO: String, recordingActive: Bool) throws {
        lock.lock(); defer { lock.unlock() }
        let status = sessionID.withCString { sid in
            startedAtISO.withCString { iso in
                sony2fuji_diag_store_set_session_meta(store, sid, iso, recordingActive ? 1 : 0)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
    }

    func setExtraPathsJSON(_ json: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = json.withCString { sony2fuji_diag_store_set_extra_paths_json(store, $0) }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
    }

    func addBreadcrumb(level: String, category: String, stage: String, message: String, contextJSON: String?, timestampISO: String?) throws {
        lock.lock(); defer { lock.unlock() }
        func withOptCString<R>(_ value: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
            guard let value else { return body(nil) }
            return value.withCString { body($0) }
        }
        let status = level.withCString { lvlPtr in
            category.withCString { catPtr in
                stage.withCString { stgPtr in
                    message.withCString { msgPtr in
                        withOptCString(contextJSON) { ctxPtr in
                            withOptCString(timestampISO) { tsPtr in
                                sony2fuji_diag_store_add_breadcrumb(store, lvlPtr, catPtr, stgPtr, msgPtr, ctxPtr, tsPtr)
                            }
                        }
                    }
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
    }

    func recordErrorJSON(_ errorJSON: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = errorJSON.withCString { sony2fuji_diag_store_record_error(store, $0) }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
    }

    func clear() throws {
        lock.lock(); defer { lock.unlock() }
        let status = sony2fuji_diag_store_clear(store)
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
    }

    func buildBundleJSON(userNote: String?, reportIDOverride: String?, createdAtISO: String?) throws -> String {
        lock.lock(); defer { lock.unlock() }
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        func withOptCString<R>(_ value: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
            guard let value else { return body(nil) }
            return value.withCString { body($0) }
        }
        let status = withOptCString(userNote) { notePtr in
            withOptCString(reportIDOverride) { idPtr in
                withOptCString(createdAtISO) { isoPtr in
                    sony2fuji_diag_store_build_bundle_json(store, notePtr, idPtr, isoPtr, &outBlob, &errBlob)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func buildSLSPayloadJSON(userNote: String?, reportIDOverride: String?, createdAtISO: String?) throws -> String {
        lock.lock(); defer { lock.unlock() }
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        func withOptCString<R>(_ value: String?, _ body: (UnsafePointer<CChar>?) -> R) -> R {
            guard let value else { return body(nil) }
            return value.withCString { body($0) }
        }
        let status = withOptCString(userNote) { notePtr in
            withOptCString(reportIDOverride) { idPtr in
                withOptCString(createdAtISO) { isoPtr in
                    sony2fuji_diag_store_build_sls_payload_json(store, notePtr, idPtr, isoPtr, &outBlob, &errBlob)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }
}

final class CoreDiagnosticsBackendImpl: CoreDiagnosticsBackend {
    func generateReportID(epochSeconds: Int64) throws -> String {
        var outBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&outBlob) }
        let status = sony2fuji_diag_generate_report_id(epochSeconds, &outBlob)
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
        return takeString(&outBlob)
    }

    func isValidReportID(_ id: String) -> Bool {
        id.withCString { sony2fuji_diag_is_valid_report_id($0) != 0 }
    }

    func redactText(_ input: String, maxLength: Int, extraPathsJSON: String?) throws -> String {
        var outBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&outBlob) }
        let status: sony2fuji_status = input.withCString { inPtr in
            if let extraPathsJSON {
                return extraPathsJSON.withCString { epPtr in
                    sony2fuji_diag_redact_text(inPtr, maxLength, epPtr, &outBlob)
                }
            }
            return sony2fuji_diag_redact_text(inPtr, maxLength, nil, &outBlob)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(status: Int32(status.rawValue), reason: "diagnostics", message: String(cString: sony2fuji_status_message(status)))
        }
        return takeString(&outBlob)
    }

    func validateSLSEndpoint(_ endpoint: String, allowLoopback: Bool) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status = endpoint.withCString {
            sony2fuji_diag_validate_sls_endpoint($0, allowLoopback ? 1 : 0, &outBlob, &errBlob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func createStore(envJSON: String?, maxBreadcrumbs: Int, maxBreadcrumbBytes: Int, errorCapacity: Int) throws -> CoreDiagnosticsStoreInstance {
        try NativeDiagnosticsStoreInstance(
            envJSON: envJSON,
            maxBreadcrumbs: maxBreadcrumbs,
            maxBreadcrumbBytes: maxBreadcrumbBytes,
            errorCapacity: errorCapacity
        )
    }
}

// MARK: - F16 AIModelPackage Backend

final class CoreAIModelPackageBackendImpl: CoreAIModelPackageBackend {
    func validateCatalogJSON(_ json: String, platform: String?, allowLoopback: Bool) throws -> String {
        var outBlob = sony2fuji_blob()
        var errBlob = sony2fuji_blob()
        defer {
            sony2fuji_release_blob(&outBlob)
            sony2fuji_release_blob(&errBlob)
        }
        let status: sony2fuji_status = json.withCString { catPtr in
            if let platform {
                return platform.withCString { platPtr in
                    sony2fuji_ai_model_validate_catalog_json(catPtr, platPtr, allowLoopback ? 1 : 0, &outBlob, &errBlob)
                }
            }
            return sony2fuji_ai_model_validate_catalog_json(catPtr, nil, allowLoopback ? 1 : 0, &outBlob, &errBlob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return takeString(&outBlob)
    }

    func verifyArchive(path: URL, descriptorJSON: String) throws {
        var errBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&errBlob) }
        let status = path.path.withCString { pPtr in
            descriptorJSON.withCString { dPtr in
                sony2fuji_ai_model_verify_archive(pPtr, dPtr, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
    }

    func verifyInstalledPackage(dir: URL, descriptorJSON: String, verifyHashes: Bool) throws {
        var errBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&errBlob) }
        let status = dir.path.withCString { dPtr in
            descriptorJSON.withCString { descPtr in
                sony2fuji_ai_model_verify_package(dPtr, descPtr, verifyHashes ? 1 : 0, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
    }

    func checkDiskSpace(storageRoot: URL, descriptorJSON: String, marginBytes: UInt64) throws -> (sufficient: Bool, required: UInt64, available: UInt64) {
        var sufficient: Int32 = 0
        var required: UInt64 = 0
        var available: UInt64 = 0
        var errBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&errBlob) }
        let status = storageRoot.path.withCString { rootPtr in
            descriptorJSON.withCString { descPtr in
                sony2fuji_ai_model_check_disk_space(rootPtr, descPtr, marginBytes, &sufficient, &required, &available, &errBlob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw domainError(status: status, errorBlob: &errBlob) }
        return (sufficient != 0, required, available)
    }

    func cleanupStaleTemp(storageRoot: URL) throws {
        var outBlob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&outBlob) }
        let status = storageRoot.path.withCString { sony2fuji_ai_model_cleanup_stale_temp($0, &outBlob) }
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "ai_model",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
    }
}
