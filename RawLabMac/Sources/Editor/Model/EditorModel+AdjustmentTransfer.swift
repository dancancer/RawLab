import RawLabKit
import AppKit
import UniformTypeIdentifiers

enum AdjustmentSheetKind: String, Identifiable {
    case copy, paste, history, presets, synchronize, borrowReference
    var id: String { rawValue }
}

extension EditorModel {
    var missingLookTransferIdentifier: String {
        if let recipeID = settings.masterRecipeID { return "recipe:\(recipeID)" }
        return selectedFilmID.isEmpty ? "look" : selectedFilmID
    }

    func requestAdjustmentSheet(_ kind: AdjustmentSheetKind, preset: AdjustmentPreset? = nil, savingPreset: Bool = false) {
        if kind == .presets {
            guard !exporting, !lookLibraryBusy, !isEditingLocked, adjustmentSheet == nil, !geometryDraftDeparturePending,
                  !savingPreset || (!missingFilm && !missingMasterRecipe) else { return }
            if quickPresetState.isPreparing { cancelQuickPreset() }
            adjustmentSheetPayload = nil; adjustmentSheetTargets = nil; adjustmentSheetPreset = nil
            adjustmentSheetStartsPresetSave = savingPreset
            adjustmentSheetExcludedSource = nil; adjustmentSheetExcludedIdentity = nil; pendingAdjustmentHistory = nil
            adjustmentSheetInCollection = false; adjustmentSheet = .presets
            return
        }
        guard !exporting, !lookLibraryBusy, adjustmentSheet == nil, !geometryDraftDeparturePending,
              kind == .copy || kind == .history || !isEditingLocked,
              kind == .history || !aiState.isRunning,
              kind == .history || file != nil,
              kind != .copy || (!missingFilm && !missingMasterRecipe) else { return }
        if quickPresetState.isPreparing { cancelQuickPreset() }
        guard ParameterValueField.resolvePendingInputs() else { return }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { return }
        adjustmentSheetPayload = nil; adjustmentSheetTargets = nil; adjustmentSheetPreset = preset
        adjustmentSheetStartsPresetSave = false
        adjustmentSheetExcludedSource = nil; adjustmentSheetExcludedIdentity = nil; pendingAdjustmentHistory = nil
        let show: () -> Void = { [weak self] in self?.adjustmentSheetInCollection = false; self?.adjustmentSheet = kind }
        if kind == .copy, geometryDraft != nil { requestLeavingGeometryDraft(show) }
        else { show() }
    }

    func requestPasteAdjustments(to targets: [URL]) {
        guard !targets.isEmpty, adjustmentClipboard != nil, !exporting, !lookLibraryBusy,
              adjustmentSheet == nil, !geometryDraftDeparturePending, !aiState.isRunning else { return }
        if quickPresetState.isPreparing { cancelQuickPreset() }
        guard ParameterValueField.resolvePendingInputs() else { return }
        if scheduler.interacting { setInteracting(false) }
        if file != nil && !saveEdits() { return }
        adjustmentSheetPayload = nil
        adjustmentSheetTargets = targets
        adjustmentSheetPreset = nil
        adjustmentSheetBorrowReference = nil
        adjustmentSheetStartsPresetSave = false
        adjustmentSheetExcludedSource = nil
        adjustmentSheetExcludedIdentity = nil
        pendingAdjustmentHistory = nil
        adjustmentSheetInCollection = false
        adjustmentSheet = .paste
    }

    func requestBorrowPinejayReference(_ reference: PinejayReferenceContext) {
        guard !exporting, !lookLibraryBusy, !isEditingLocked, !aiState.isRunning,
              adjustmentSheet == nil, !geometryDraftDeparturePending,
              file != nil, geometryDraft == nil else { return }
        if quickPresetState.isPreparing { cancelQuickPreset() }
        guard ParameterValueField.resolvePendingInputs() else { return }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { return }
        adjustmentSheetPayload = nil
        adjustmentSheetTargets = nil
        adjustmentSheetPreset = nil
        adjustmentSheetBorrowReference = reference
        adjustmentSheetStartsPresetSave = false
        adjustmentSheetExcludedSource = nil
        adjustmentSheetExcludedIdentity = nil
        pendingAdjustmentHistory = nil
        adjustmentSheetInCollection = false
        adjustmentSheet = .borrowReference
    }
    var availableAdjustmentLooks: Set<String> {
        var ids = Set(films.filter { FileManager.default.isReadableFile(atPath: $0.url.path) }
            .map { $0.managedID ?? "builtin:\($0.url.lastPathComponent)" })
        ids.formUnion(MasterRecipe.allRecipes.filter { $0.isLookAvailable() }.map { "recipe:\($0.id)" })
        return ids
    }

    var adjustmentTransferFields: Set<AdjustmentTransferField> {
        settings.isHDREditing ? AdjustmentTransferField.hdrTransferFields(cameraRAW: sourceIsBayerHDR) : AdjustmentTransferField.legacyFields(analogAvailable: adjustmentAnalogAvailable)
    }

    func adjustmentTransferContext(for url: URL, sourceIsHDR: Bool? = nil) -> MacAdjustmentTransferContext {
        let raw = file == url ? rawHDRSource : try? HDRSourceInfo.probeRAW(url)
        return MacAdjustmentTransferContext(identifier: url.resolvingSymlinksInPath().standardizedFileURL.path, isRaw: !RenderEngine.isRasterInput(url),
            sourceIsHDR: sourceIsHDR ?? (file == url ? self.sourceIsHDR : ((try? probeHDRSource(url, {})) != nil)),
            sourceSupportsCameraHDR: raw != nil, sourceIsBayerHDR: raw?.isCameraRAW == true,
            sourceIsX3f: RenderEngine.isX3fInput(url),
            availableLookIDs: availableAdjustmentLooks,
            defaultExposureMode: RenderEngine.isRasterInput(url) ? .sensor : .previewDisplay,
            hasUncommittedDraft: file == url && (geometryDraft != nil || dirty), analogAvailable: adjustmentAnalogAvailable,
            defaultCaptureSharpening: file == url ? openBaselineCaptureSharpening : configuredCaptureSharpeningDefault)
    }

    var canExportAdjustmentTransfer: Bool {
        file != nil && !exporting && !aiState.isRunning && !missingFilm && !missingMasterRecipe && geometryDraft == nil
    }

    var canImportAdjustmentTransfer: Bool {
        file != nil && !exporting && !aiState.isRunning && !isEditingLocked && geometryDraft == nil
    }

    func exportAdjustmentTransferData(scope: AdjustmentTransferScope? = nil) throws -> Data {
        guard !aiState.isRunning else { throw RenderError.failed(L10n.text("当前照片的设置尚不可用。")) }
        guard !missingFilm && !missingMasterRecipe else {
            throw AdjustmentTransferError.missingLook(missingLookTransferIdentifier)
        }
        guard let file, geometryDraft == nil else { throw AdjustmentTransferError.draftRequiresPreflight }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { throw AdjustmentTransferError.draftRequiresPreflight }
        guard let committedEdit, try OriginalFileIdentity(file) == committedEdit.identity else {
            throw AdjustmentCommitError.photoChanged
        }
        let targetScope = scope ?? .custom(adjustmentTransferFields)
        let payload = try MacAdjustmentTransfer.capture(
            scope: targetScope,
            snapshot: editState(settings: settings),
            context: adjustmentTransferContext(for: file)
        )
        return try payload.encodeTransferJSONData(prettyPrinted: true)
    }

    func importAdjustmentTransfer(data: Data) throws {
        guard !isEditingLocked else { throw RenderError.failed(remoteReadOnlyReason ?? L10n.text("当前照片的设置尚不可用。")) }
        guard !aiState.isRunning else { throw RenderError.failed(L10n.text("当前照片的设置尚不可用。")) }
        guard let file, geometryDraft == nil else { throw AdjustmentTransferError.draftRequiresPreflight }
        guard ParameterValueField.resolvePendingInputs() else { throw AdjustmentTransferError.draftRequiresPreflight }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { throw AdjustmentTransferError.draftRequiresPreflight }
        let payload = try AdjustmentTransferPayload.decodeTransferJSON(data)
        let operation = try prepareAdjustmentPaste(payload: payload, targets: [file], action: .paste)
        if let targetError = operation.targets.first?.error { throw targetError }
        applyAdjustmentPaste(operation)
        if let failure = adjustmentOutcomes.first(where: { [.blocked, .failed, .conflict].contains($0.status) }) {
            throw failure.error ?? AdjustmentTransferError.incompatible("target")
        }
        pendingExternalReload = nil
        deferredExternalReloadAccept = false
    }

    func exportAdjustmentTransferPanel() {
        guard canExportAdjustmentTransfer, let file else { return }
        let panel = NSSavePanel()
        panel.title = L10n.text("导出调整参数 JSON…")
        panel.allowedContentTypes = [.json]
        panel.nameFieldStringValue = (displayFileStem ?? file.deletingPathExtension().lastPathComponent) + "-transfer.json"
        guard panel.runModal() == .OK, let output = panel.url else { return }
        do {
            let data = try exportAdjustmentTransferData()
            try data.write(to: output, options: .atomic)
            saveError = nil
            saveStatusKey = "调整已保存"
            clearSaveStatusLater()
        } catch {
            saveError = adjustmentErrorMessage(error)
        }
    }

    func importAdjustmentTransferPanel() {
        guard canImportAdjustmentTransfer else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("导入调整参数 JSON…")
        panel.allowedContentTypes = [.json]
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let input = panel.url else { return }
        do {
            let access = input.startAccessingSecurityScopedResource()
            defer { if access { input.stopAccessingSecurityScopedResource() } }
            let data = try Data(contentsOf: input)
            try importAdjustmentTransfer(data: data)
        } catch {
            saveError = adjustmentErrorMessage(error)
        }
    }

    @discardableResult func copyAdjustments(scope: AdjustmentTransferScope) throws -> AdjustmentTransferPayload {
        guard !aiState.isRunning else { throw RenderError.failed(L10n.text("当前照片的设置尚不可用。")) }
        guard !missingFilm && !missingMasterRecipe else {
            throw AdjustmentTransferError.missingLook(missingLookTransferIdentifier)
        }
        guard let file, geometryDraft == nil else { throw AdjustmentTransferError.draftRequiresPreflight }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { throw AdjustmentTransferError.draftRequiresPreflight }
        guard let committedEdit, try OriginalFileIdentity(file) == committedEdit.identity else {
            throw AdjustmentCommitError.photoChanged
        }
        let payload = try requireAdjustmentSession().copy(scope: scope, snapshot: editState(settings: settings),
            context: adjustmentTransferContext(for: file))
        adjustmentClipboard = payload
        return payload
    }

    func prepareAdjustmentPaste(payload: AdjustmentTransferPayload, targets: [URL], excludingSource: String? = nil,
                                action: AdjustmentHistoryTransaction.Action = .paste) throws -> PreparedAdjustmentTransfer {
        _ = editStore?.flushPendingCommits()
        let session = try requireAdjustmentSession()
        return try session.prepare(payload: payload, targets: adjustmentTransferTargets(targets, payload: payload, excludingSource: excludingSource), action: action)
    }

    func adjustmentTransferTargets(_ urls: [URL], payload: AdjustmentTransferPayload, excludingSource: String? = nil,
                                   excludingIdentity: String? = nil, collection: Bool = false) -> [AdjustmentTransferTarget] {
        adjustmentTransferTargetPreparation(urls, payload: payload, excludingSource: excludingSource,
            excludingIdentity: excludingIdentity, collection: collection)({ false })
    }

    func adjustmentTransferTargetPreparation(_ urls: [URL], payload: AdjustmentTransferPayload, excludingSource: String? = nil,
                                            excludingIdentity: String? = nil, collection: Bool = false,
                                            probeRAW: @escaping (URL) throws -> HDRSourceInfo? = HDRSourceInfo.probeRAW) -> (() -> Bool) -> [AdjustmentTransferTarget] {
        let activeFile = file
        let activeIdentity = committedEdit?.identity
        let activePath = activeFile?.resolvingSymlinksInPath().standardizedFileURL.path
        let source = sourceRevision
        let revision = editRevision
        let activeRaw = rawHDRSource, activeHDR = sourceIsHDR
        let activeDraft = geometryDraft != nil || dirty || hasPendingEditCommits
        let looks = availableAdjustmentLooks, photos = batchSelectionPhotos
        let store = editStore, probeHDRSource = probeHDRSource, tracker = aiModelAccessTracker
        let gpuMode = desiredEngineGPUMode, analogAvailable = adjustmentAnalogAvailable
        let defaultCaptureSharpening = configuredCaptureSharpeningDefault
        let activeBaselineCaptureSharpening = openBaselineCaptureSharpening
        let defaultsStore = captureSharpeningDefaultsStore
        let readOnlyCheck = remoteReadOnlyReasonForPath
        return { [weak self] shouldCancel in
            var targets = [AdjustmentTransferTarget]()
            for url in urls {
                if shouldCancel() { break }
                guard url.resolvingSymlinksInPath().standardizedFileURL.path != excludingSource,
                      excludingIdentity == nil || (try? MacBatchExportItem.resourceKey(url)) != excludingIdentity else { continue }
                let path = url.resolvingSymlinksInPath().standardizedFileURL.path
                let collectionPhoto = collection ? photos.values.first { $0.url.path == path } : nil
                let sourceIsHDR = Result { path == activePath ? activeHDR : try probeHDRSource(url, {}) != nil }
                let raster = RenderEngine.isRasterInput(url)
                let x3f = RenderEngine.isX3fInput(url)
                let raw = activeFile == url ? activeRaw : try? probeRAW(url)
                let targetBaselineCS = path == activePath ? activeBaselineCaptureSharpening : defaultCaptureSharpening
                var context = MacAdjustmentTransferContext(identifier: path, isRaw: !raster,
                    sourceIsHDR: (try? sourceIsHDR.get()) ?? false,
                    sourceSupportsCameraHDR: raw != nil, sourceIsBayerHDR: raw?.isCameraRAW == true,
                    sourceIsX3f: x3f,
                    availableLookIDs: looks, defaultExposureMode: raster ? .sensor : .previewDisplay,
                    hasUncommittedDraft: activeFile == url && activeDraft, analogAvailable: analogAvailable,
                    defaultCaptureSharpening: targetBaselineCS)
                if context.sourceIsBayerHDR {
                    context.validateHDRCameraRequest = { candidate in
                        guard try HDRSourceInfo.probeRAW(url)?.isCameraRAW == true else {
                            throw AdjustmentTransferError.incompatible("hdr.camera_development")
                        }
                        _ = try tracker.withReader {
                            try RenderEngine(gpuMode: gpuMode).render(url, settings: candidate, lut: nil, edge: 256)
                        }
                    }
                }
                context.validateLensRequest = { lens in
                    guard lens.distortion || lens.tca || lens.vignetting else { return }
                    var request = try store?.state(for: url)?.settings ?? RenderEngine.defaultSettings(for: url, sourceIsHDR: sourceIsHDR.get(), defaults: defaultsStore)
                    request.lensCorrection = lens
                    let frame = try tracker.withReader {
                        try RenderEngine(gpuMode: gpuMode).render(url, settings: request, lut: nil, edge: 256)
                    }
                    guard let info = frame?.lensInfo,
                          !lens.distortion || info.appliedDistortion,
                          !lens.tca || info.appliedTCA, !lens.vignetting || info.appliedVignetting else { throw AdjustmentTransferError.incompatible("lens calibration") }
                }
                var target = AdjustmentTransferTarget(url: url, defaultState: MacPhotoEditState(settings: Adjustments(), filmID: ""), context: context, expectedIdentity: collectionPhoto?.original ?? (path == activePath ? activeIdentity : nil),
                    isCurrent: { [weak self] in
                        let check = {
                            guard let self, self.sourceRevision == source else { return false }
                            guard path != excludingSource else { return false }
                            if let excludingIdentity, (try? MacBatchExportItem.resourceKey(url)) == excludingIdentity { return false }
                            if collection {
                                guard let collectionPhoto, (try? collectionPhoto.validate()) != nil else { return false }
                            }
                            if self.file?.resolvingSymlinksInPath().standardizedFileURL.path != path { return path != activePath }
                            return self.editRevision == revision && !self.dirty && !self.hasPendingEditCommits && self.geometryDraft == nil && !self.aiState.isRunning
                        }
                        return Thread.isMainThread ? check() : DispatchQueue.main.sync(execute: check)
                    }, resolveMetadata: { state in
                        if state.settings.isHDREditing {
                            guard try sourceIsHDR.get() || raw != nil else { throw HDRSettings.ModeError.unsupportedSource }
                            if let raw { try raw.validateEditDecodeVersion(state.settings.proRAWDecodeVersion) }
                            else if state.settings.proRAWDecodeVersion != nil { throw HDRSettings.ModeError.invalidSettings }
                            return state
                        }
                        guard !RenderEngine.isRasterInput(url) else { return state }
                        guard payload.source.recipe != nil || state.settings.masterRecipeID != nil ||
                              (payload[.rawDenoise]?.number ?? 0) > 0 else { return state }
                        let frame = try RenderEngine(gpuMode: gpuMode).render(url, settings: state.settings.neutralSettings, lut: nil, edge: 256)
                        guard let frame else { throw AdjustmentTransferError.incompatible("target metadata") }
                        var hydrated = state
                        hydrated.settings.resolveWhiteBalance(frame.asShotWhiteBalance)
                        hydrated.settings.resolveRawNoiseReductionSupport(frame.supportsRawNoiseReduction)
                        return hydrated
                    }, resolveDefaultState: {
                        var defaultSettings = try RenderEngine.defaultSettings(for: url, sourceIsHDR: sourceIsHDR.get(), defaults: defaultsStore)
                        if path == activePath && !raster && !x3f && defaultSettings.processing == .v4 {
                            defaultSettings.captureSharpening = activeBaselineCaptureSharpening
                        }
                        return MacPhotoEditState(settings: defaultSettings, filmID: "")
                    })
                target.validateSource = { [weak self] in
                    if let reason = (self?.remoteReadOnlyReasonForPath ?? readOnlyCheck)(path) {
                        throw RenderError.failed(reason)
                    }
                }
                targets.append(target)
            }
            return targets
        }
    }

    func applyAdjustmentPaste(_ operation: PreparedAdjustmentTransfer, skipping: Set<String> = []) {
        guard let session = adjustmentSession else { return }
        let results = session.apply(operation, skipping: skipping)
        acceptAdjustmentOutcomes(results)
        if session.transactions.contains(where: { $0.id == operation.id }) {
            lastAdjustmentTransaction = operation.id
            if operation.action == .synchronize { batchSelection.recordSynchronization(operation.id, changed: true) }
        }
        showAdjustmentTransferNotices(operation, results)
    }

    private func showAdjustmentTransferNotices(_ operation: PreparedAdjustmentTransfer, _ outcomes: [AdjustmentTransferOutcome]) {
        let notices = operation.effectiveNotices(outcomes)
        adjustmentPasteNotices = notices
        let key = notices.map(\.promptKey).joined(separator: "；")
        guard !key.isEmpty else { return }
        saveStatusKey = key
        clearSaveStatusLater()
    }

    func changeAdjustmentTransaction(_ id: UUID, undo: Bool, skipping: Set<String> = []) {
        performAdjustmentHistory(.init(transactionID: id, photo: nil, undo: undo), skipping: skipping)
    }

    func performAdjustmentHistory(_ request: AdjustmentHistoryRequest, skipping: Set<String> = []) {
        guard let session = adjustmentSession else { return }
        let current: (String) -> Bool = { [weak self] path in
            guard let self else { return false }
            return self.file?.resolvingSymlinksInPath().standardizedFileURL.path != path || (!self.dirty && !self.hasPendingEditCommits && self.geometryDraft == nil)
        }
        if let photo = request.photo {
            acceptAdjustmentOutcomes(request.undo ? session.undoPhoto(photo, transactionID: request.transactionID, isCurrent: current)
                : session.redoPhoto(photo, transactionID: request.transactionID, isCurrent: current),
                selectRestoredMaskLayer: true)
        } else {
            acceptAdjustmentOutcomes(request.undo ? session.undoTransaction(request.transactionID, skipping: skipping, isCurrent: current)
                : session.redoTransaction(request.transactionID, skipping: skipping, isCurrent: current),
                selectRestoredMaskLayer: true)
        }
    }
}
