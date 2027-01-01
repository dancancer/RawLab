import RawLabKit
import RawLabNative
import AppKit
import Foundation

extension EditorModel {
    func editState(settings: Adjustments) -> MacPhotoEditState {
        let filmID = selectedFilm.map { $0.managedID ?? "builtin:\($0.url.lastPathComponent)" } ?? selectedFilmID
        return MacPhotoEditState(settings: settings, filmID: filmID, masterRecipeID: settings.masterRecipeID)
    }

    func prepareReset(scope: EditorResetScope) -> ResetPreparation {
        guard let file, let identity = try? OriginalFileIdentity(file) else { return .blocked(.sourceUnavailable) }
        let isGeometry = scope.usesGeometryDraft
        if geometryDraft != nil && !isGeometry { return .blocked(.geometryDraftActive) }
        if isGeometry && geometryDraft == nil { return .blocked(.geometryDraftRequired) }
        if scope == .tool(.geometry) && geometryDraftTab == .lens || scope == .tool(.lens) && geometryDraftTab != .lens {
            return .blocked(.geometryDraftRequired)
        }
        guard invalidGeometryDraftInputs.isEmpty else { return .blocked(.invalidDraftInputs) }
        let context = adjustmentContext
        let original = editState(settings: settings)
        var snapshot = original
        if let draft = geometryDraft {
            if case .blocked(let reason) = MacEditorAdjustmentRules.prepareReset(scope: scope, snapshot: original, context: context) {
                return .blocked(.adjustment(reason))
            }
            snapshot.settings.geometry = draft.geometry.isIdentity ? nil : draft.geometry
            snapshot.settings.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        }
        switch MacEditorAdjustmentRules.prepareReset(scope: scope, snapshot: snapshot, context: context) {
        case .unchanged: return .unchanged
        case .blocked(let reason): return .blocked(.adjustment(reason))
        case .candidate(let candidate):
            return .prepared(PreparedReset(scope: scope, source: file, identity: identity, revision: editRevision,
                                           original: original, candidate: candidate,
                                           selectedFilmID: selectedFilmID, draft: geometryDraft))
        }
    }

    @discardableResult func commitReset(_ prepared: PreparedReset) -> Bool {
        guard file == prepared.source, editRevision == prepared.revision,
              (try? OriginalFileIdentity(prepared.source)) == prepared.identity,
              editState(settings: settings) == prepared.original,
              selectedFilmID == prepared.selectedFilmID, geometryDraft == prepared.draft,
              invalidGeometryDraftInputs.isEmpty else { return false }
        if var draft = prepared.draft {
            let previousPreview = draft.previewGeometry, previousLens = draft.lens
            draft.geometry = prepared.candidate.settings.geometrySettings
            draft.lens = prepared.candidate.settings.lensSettings
            guard draft != geometryDraft else { return true }
            geometryDraft = draft
            if draft.geometry != prepared.draft?.geometry { cropAspectPreset = .free; cropAspectSwapped = false }
            geometryDraftRevision &+= 1
            if previousPreview != draft.previewGeometry || previousLens != draft.lens {
                geometryDraftPreviewReady = false
                schedule()
            }
        } else {
            guard prepared.candidate != prepared.original else { return true }
            if [.all, .group(.detail), .tool(.denoise)].contains(prepared.scope) { resetAITask() }
            updatingMetadata = true
            settings = prepared.candidate.settings
            if prepared.candidate.filmID != prepared.original.filmID { selectedFilmID = "" }
            updatingMetadata = false
            let filmOnlyReset = prepared.scope == .tool(.film)
                && agentController.appliedProposalEdit.map {
                    var b = $0.before; var a = $0.after
                    b.lutID = nil; a.lutID = nil
                    return b == a && $0.beforeFilm != $0.afterFilm
                } == true
            updateAppliedProposal(replacedWholeState: prepared.scope == .all || filmOnlyReset)
            edited()
            pendingAllResetRevision = prepared.scope == .all ? editRevision : nil
        }
        return true
    }

    func invalidateEditedThumbnail(for url: URL) {
        let path = PhotoThumbnailCacheKey.canonicalPath(for: url)
        if let editStore {
            editStore.notifyEditedInvalidation(forPaths: [path])
        } else {
            _ = PhotoThumbnails.shared.invalidateEdited(atPath: path)
        }
    }

    func invalidateEditedThumbnails(forLookIDs lookIDs: Set<String>) {
        guard !lookIDs.isEmpty else { return }
        if let file, lookIDs.contains(selectedFilmID) {
            invalidateEditedThumbnail(for: file)
        }
        guard let editStore else { return }
        DispatchQueue.global(qos: .utility).async { [weak self, weak editStore] in
            guard let editStore else { return }
            let scan = editStore.scanPathsReferencingFilms(lookIDs)
            DispatchQueue.main.async {
                self?.applyFilmInvalidationScan(scan, forLookIDs: lookIDs, includeCurrentFile: false)
            }
        }
    }

    func applyFilmInvalidationScan(_ scan: MacEditPersistence.FilmReferenceScanResult,
                                   forLookIDs lookIDs: Set<String>,
                                   includeCurrentFile: Bool = true) {
        recordLookInvalidationDiagnostics(scan.diagnostics)
        var paths = scan.pathsToInvalidate
        if includeCurrentFile, let file, lookIDs.contains(selectedFilmID) {
            paths.insert(PhotoThumbnailCacheKey.canonicalPath(for: file))
        }
        if scan.registryUnreadable, let file, isRecordModified(committedEdit ?? MacPhotoEditRecord(identity: (try? OriginalFileIdentity(file)) ?? OriginalFileIdentity(path: file.path, size: 0, modified: .distantPast, fileNumber: 0), state: nil)) {
            paths.insert(PhotoThumbnailCacheKey.canonicalPath(for: file))
        }
        guard !paths.isEmpty else { return }
        if let editStore {
            editStore.notifyEditedInvalidation(forPaths: paths)
        } else {
            for path in paths { _ = PhotoThumbnails.shared.invalidateEdited(atPath: path) }
        }
    }

    var canResetAllAdjustments: Bool {
        file != nil && !busy && !exporting && !lookLibraryBusy && !geometryDraftDeparturePending &&
            !isAgentTakeoverLocked &&
            resetConfirmation == nil && resetReturnTool == nil && adjustmentSheet == nil &&
            (isAdjustmentModified(.all) || geometryDraftHasChanges)
    }

    func requestAdjustmentReset(_ scope: EditorResetScope) {
        cancelHSLTarget()
        cancelCurveTarget()
        cancelWBProbe()
        cancelPointColorEyedropper()
        cancelMaskRangeEyedropper()
        ParameterValueField.cancelPendingInputs()
        guard !busy, !exporting, !lookLibraryBusy, resetConfirmation == nil, resetReturnTool == nil else { return }
        if scope == .all, geometryDraft != nil {
            if !geometryDraftHasChanges && !isAdjustmentModified(.all) { return }
            resetReturnTool = adjustmentNavigation.tool
            resetReturnGeometryTab = geometryDraftTab
            resetSource = file
            requestLeavingGeometryDraft({ [weak self] in self?.prepareAdjustmentReset(scope) }, onStay: { [weak self] in
                self?.resetReturnTool = nil; self?.resetReturnGeometryTab = nil; self?.resetSource = nil
            })
        } else { prepareAdjustmentReset(scope) }
    }

    private func prepareAdjustmentReset(_ scope: EditorResetScope) {
        switch prepareReset(scope: scope) {
        case .unchanged:
            if [.all, .group(.detail), .tool(.denoise)].contains(scope) {
                let wasPreparing = aiManuallyRequested
                resetAITask()
                if wasPreparing { schedule() }
            }
            resumeResetToolIfReady()
        case .blocked(let reason): resetBlockedMessage = resetMessage(reason); resumeResetToolIfReady()
        case .prepared(let prepared):
            let needsConfirmation: Bool
            switch scope {
            case .all, .group, .hslAll, .allGrading, .tool(.hsl), .tool(.colorGrading): needsConfirmation = true
            case .tool(.film), .tool(.recipe): needsConfirmation = !resetConversions(prepared).isEmpty
            default: needsConfirmation = false
            }
            if needsConfirmation { resetConfirmationScope = scope; resetConfirmation = prepared }
            else if !commitReset(prepared) { resetBlockedMessage = L10n.text("照片或调整已变化，请重新确认重置。") }
        }
    }

    func finishAdjustmentReset(confirm: Bool) {
        let candidate = resetConfirmation
        resetConfirmation = nil; resetConfirmationScope = nil
        if confirm, let candidate, !commitReset(candidate) {
            resetBlockedMessage = L10n.text("照片或调整已变化，请重新确认重置。")
        }
        resumeResetToolIfReady()
    }

    func resumeResetToolIfReady() {
        guard resetConfirmation == nil, let tool = resetReturnTool else { return }
        guard file == resetSource else { resetReturnTool = nil; resetReturnGeometryTab = nil; resetSource = nil; return }
        guard !busy, pendingGeometryPresentation == nil else { return }
        if tool.usesGeometryDraft {
            guard beginGeometryDraft(tab: resetReturnGeometryTab ?? (tool == .lens ? .lens : .crop)) else { return }
        }
        adjustmentNavigation.selectTool(tool)
        normalizeAdjustmentNavigation()
        resetReturnTool = nil; resetReturnGeometryTab = nil; resetSource = nil
    }

    func resetConversions(_ prepared: PreparedReset) -> [String] {
        let before = prepared.original.settings, after = prepared.candidate.settings
        guard before.hasLegacyRecipeTint, after.masterRecipeID == nil else { return [] }
        var changes = [String]()
        for parameter in [AdjustmentParameter.exposure, .contrast, .highlights, .shadows, .saturation, .temperature, .tint,
                          .blackPoint, .whitePoint, .vibrance, .clarity, .dehaze] {
            if before[keyPath: parameter.spec.keyPath] != after[keyPath: parameter.spec.keyPath] { changes.append(parameter.spec.title) }
        }
        if before.whiteBalanceMode != after.whiteBalanceMode { changes.append(L10n.text("白平衡")) }
        if before.hslSettings != after.hslSettings { changes.append("HSL") }
        if before.toneCurve != after.toneCurve || before.curveSettings != after.curveSettings { changes.append(L10n.text("曲线")) }
        if before.gradingSettings != after.gradingSettings { changes.append(L10n.text("颜色分级")) }
        return changes
    }

    private func resetMessage(_ reason: ResetBlockedReason) -> String {
        switch reason {
        case .adjustment(.missingAsShotWhiteBalance): return L10n.text("缺少拍摄时白平衡数据，无法保留配方效果。")
        case .adjustment(.unrepresentableRecipe): return L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
        case .adjustment(.invalidSnapshot("masterRecipe")), .adjustment(.invalidSnapshot("masterRecipeID")):
            return L10n.text("当前配方不可用，无法安全重置外观。")
        case .geometryDraftActive, .geometryDraftRequired, .invalidDraftInputs: return L10n.text("预览尚未就绪，请稍后重试。")
        default: return L10n.text("当前照片或调整记录无效，无法安全重置。")
        }
    }

    func edited(from old: Adjustments? = nil) {
        renewEditRevision(from: old ?? settings)
        guard file != nil else { return }
        synchronizeAI()
        dirty = true
        saveStatusKey = ""
        saveWork?.cancel()
        saveWork = nil
        if !scheduler.interacting {
            let work = DispatchWorkItem { [weak self] in
                self?.saveWork = nil
                _ = self?.saveEditsAsync()
            }
            saveWork = work
            DispatchQueue.main.async(execute: work)
        }
        schedule()
    }

    @discardableResult func saveEditsAsync() -> Bool {
        saveWork?.cancel()
        saveWork = nil
        guard file != nil, dirty else { return true }
        let clearsMigration = pendingAllResetRevision == editRevision
        guard !scheduler.interacting,
              commitAdjustmentAsync(editState(settings: settings), clearsProcessingMigration: clearsMigration) else { return false }
        dirty = false
        return true
    }

    @discardableResult func saveEdits() -> Bool {
        saveWork?.cancel()
        saveWork = nil
        let flushedOK = editStore?.flushPendingCommits() ?? true
        guard flushedOK else { return false }
        guard file != nil else { return true }
        guard dirty else { return true }
        let clearsMigration = pendingAllResetRevision == editRevision
        guard !scheduler.interacting,
              commitAdjustment(editState(settings: settings), clearsProcessingMigration: clearsMigration) else { return false }
        dirty = false
        return true
    }

    @discardableResult func saveEditsOrConfirmClose() -> Bool {
        saveEditsOrConfirmDeparture(confirmTitleKey: "不保存并关闭")
    }

    @discardableResult func saveEditsOrConfirmSwitchPhoto() -> Bool {
        saveEditsOrConfirmDeparture(confirmTitleKey: "不保存并继续")
    }

    private func saveEditsOrConfirmDeparture(confirmTitleKey: String) -> Bool {
        // 先结束正在进行的交互手势，避免照片正常时误把拖动中的修改判为保存失败
        if scheduler.interacting { setInteracting(false) }
        if saveEdits() { return true }
        guard !unsavedDeparturePromptActive else { return false }
        unsavedDeparturePromptActive = true
        defer { unsavedDeparturePromptActive = false }

        let reason = saveError
        let confirmTitle = L10n.text(confirmTitleKey)
        let discard: Bool
        if let prompt = confirmDiscardUnsavedChanges {
            discard = prompt(confirmTitle, reason)
        } else if let app = NSApp, app.isRunning {
            app.activate(ignoringOtherApps: true)
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = L10n.text("调整没有保存")
            let hint = L10n.text("照片可能被移走、删除，或所在的硬盘已断开。")
            if let reason, !reason.isEmpty {
                alert.informativeText = "\(reason)\n\n\(hint)"
            } else {
                alert.informativeText = hint
            }
            // 默认选中“取消”，防止误丢未保存的调整
            let cancelButton = alert.addButton(withTitle: L10n.text("取消"))
            cancelButton.keyEquivalent = "\r"
            let discardButton = alert.addButton(withTitle: confirmTitle)
            discardButton.keyEquivalent = ""
            if #available(macOS 11.0, *) { discardButton.hasDestructiveAction = true }
            discard = alert.runModal() == .alertSecondButtonReturn
        } else {
            discard = false
        }
        guard discard else { return false }
        discardUnsavedChangesForDeparture()
        return true
    }

    func discardUnsavedChangesForDeparture() {
        // 仅清理内存中的未保存标记，不写盘、不动编辑库里原有调整
        saveWork?.cancel()
        saveWork = nil
        scheduler.setInteracting(false)
        interactionEntry = nil
        pendingAllResetRevision = nil
        dirty = false
    }

    func clearSaveStatusLater(after seconds: Double = 3) {
        let message = saveStatusKey
        DispatchQueue.main.asyncAfter(deadline: .now() + seconds) { [weak self] in
            if self?.saveStatusKey == message { self?.saveStatusKey = "" }
        }
    }

    @discardableResult func applyCurrentSettings(to urls: [URL]) throws -> Int {
        guard file != nil, !exporting, !aiState.isRunning, !lookLibraryBusy, !missingFilm, !missingMasterRecipe, geometryDraft == nil else {
            throw RenderError.failed(L10n.text("当前照片的设置尚不可用。"))
        }
        let sourcePath = file!.resolvingSymlinksInPath().standardizedFileURL.path
        let targets = Array(Set(urls.map { $0.resolvingSymlinksInPath().standardizedFileURL })).filter { $0.path != sourcePath }
        guard !targets.isEmpty else { return 0 }
        guard saveEdits(), let file else { throw AdjustmentTransferError.draftRequiresPreflight }
        let payload = try MacAdjustmentTransfer.capture(scope: .standard(isHDR: settings.isHDREditing), snapshot: editState(settings: settings),
            context: adjustmentTransferContext(for: file))
        let operation = try prepareAdjustmentPaste(payload: payload, targets: targets, excludingSource: sourcePath)
        applyAdjustmentPaste(operation)
        if let failure = adjustmentOutcomes.first(where: { [.blocked, .failed, .conflict].contains($0.status) }) {
            throw failure.error ?? AdjustmentTransferError.incompatible("target")
        }
        let count = adjustmentOutcomes.filter { $0.status == .applied || $0.status == .unchanged }.count
        statusState = .applied(count)
        return count
    }

    func confirmApplySettings(to url: URL, directory: Bool) {
        guard canApplySettings, adjustmentSheet == nil, let file else { return }
        do {
            let targets = directory ? try DirectoryContents.read(url).photos : [url]
            try presentApplySettings(to: targets, sourceFile: file)
        } catch { self.error = error.localizedDescription }
    }

    func confirmApplySettings(to urls: [URL]) {
        guard canApplySettings, adjustmentSheet == nil, let file else { return }
        do {
            try presentApplySettings(to: urls, sourceFile: file)
        } catch { self.error = error.localizedDescription }
    }

    private func presentApplySettings(to rawTargets: [URL], sourceFile: URL) throws {
        let sourcePath = sourceFile.resolvingSymlinksInPath().standardizedFileURL.path
        let targets = rawTargets.filter { $0.resolvingSymlinksInPath().standardizedFileURL.path != sourcePath }
        guard !targets.isEmpty else { throw RenderError.failed(L10n.text("没有可处理目标，请重新选择照片。")) }
        guard ParameterValueField.resolvePendingInputs(), saveEdits() else { return }
        adjustmentSheetPayload = try MacAdjustmentTransfer.capture(scope: .standard(isHDR: settings.isHDREditing),
            snapshot: editState(settings: settings), context: adjustmentTransferContext(for: sourceFile))
        adjustmentSheetTargets = targets
        adjustmentSheetExcludedSource = sourcePath
        pendingAdjustmentHistory = nil
        adjustmentSheetInCollection = false; adjustmentSheet = .paste
    }
}
