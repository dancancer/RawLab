import RawLabKit
import RawLabNative
import AppKit
import ImageIO
import SwiftUI
import UniformTypeIdentifiers

extension EditorModel {
    var canAutoExposure: Bool {
        file != nil && result != nil && !importing && !autoExposing && !exporting &&
            !aiState.isRunning && !isEditingLocked && geometryDraft == nil && adjustmentSheet == nil
    }

    func prepareBatch() -> Bool {
        guard canExport, let file else { return false }
        setCaptureSharpeningMaskPreview(false)
        if batch?.validating == true || batch?.previewing == true { return true }
        if let batch, batch.job.started && batch.job.succeededCount < batch.job.selectedCount {
            let alert = NSAlert()
            alert.messageText = L10n.text("上次批量任务尚未完成")
            alert.informativeText = L10n.text("继续查看上次任务，或保留已导出文件并新建任务。")
            alert.addButton(withTitle: L10n.text("查看任务")); alert.addButton(withTitle: L10n.text("新建任务"))
            if alert.runModal() == .alertFirstButtonReturn { return true }
        }
        var quarantined: Error?
        do {
            if let batch {
                try batchJournal.discard(batch.job)
                quarantined = batchJournal.consumeQuarantinedError()
            }
            let lookURL = settings.isHDREditing ? nil : (settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url)
            let lookName = settings.masterRecipe?.title ?? selectedFilm?.name ?? "中性"
            var job = MacBatchExportJob(source: file, settings: settings, look: nil, lookName: lookName)
            if settings.isHDREditing { job.format = .hdrJPEG }
            job.longEdge = exportLongEdge
            let copiedLook = try batchJournal.snapshotLook(lookURL, jobID: job.id, contentIdentifier: lookURL.map { try MacBatchFrozenSettings.checksum($0) })
            job.look = copiedLook
            do {
                try batchJournal.save(job)
                quarantined = batchJournal.consumeQuarantinedError() ?? quarantined
            } catch {
                quarantined = batchJournal.consumeQuarantinedError() ?? quarantined
                if let copiedLook { try? FileManager.default.removeItem(at: copiedLook) }
                throw error
            }
            if let quarantined {
                self.error = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription))
            }
            attachBatch(job)
            return true
        } catch {
            if let quarantined {
                self.error = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription)) + "\n" + error.localizedDescription
            } else {
                self.error = error.localizedDescription
            }
            return false
        }
    }

    func attachBatch(_ job: MacBatchExportJob) {
        let preparer=job.settings.isHDREditing ? editStore.map { MacHDRBatchPreparation(source:job.source,settings:job.settings,store:$0,films:filmChoices,probeHDRSource:probeHDRSource) } : nil
        let x3fResolver = editStore.map {
            MacBatchExportJob.x3fModeResolver(store: $0, defaultMode: RenderEngine.x3fDefaultMode(for:))
        } ?? MacBatchExportJob.x3fModeResolver(directory: editDirectory, defaultMode: RenderEngine.x3fDefaultMode(for:))
        let model = BatchExportModel(job: job, journal: batchJournal, hdrPreparation: preparer, gpuMode: desiredEngineGPUMode, probeHDRSource: probeHDRSource, resolveX3fMode: x3fResolver, aiModelAccessTracker: aiModelAccessTracker, onUsage: onUsage)
        model.displayFileName = { [weak self] url in self?.displayFileName(for: url) ?? url.lastPathComponent }
        model.sourceEditingGeometry = geometryDraft != nil
        model.onActivity = { [weak self] active in
            self?.exporting = active
            self?.onBatchProtectionSourcesChanged?()
        }
        model.onDiscard = { [weak self] in
            self?.batch = nil
            self?.onBatchProtectionSourcesChanged?()
        }
        model.onQuarantineOnDiscard = { [weak self] message in self?.error = message }
        batch = model
        onBatchProtectionSourcesChanged?()
    }

    func openPanel() {
        guard !exporting, !isAgentTakeoverLocked else { return }
        ParameterValueField.cancelPendingInputs()
        let panel = NSOpenPanel()
        panel.canChooseDirectories = false; panel.allowsMultipleSelection = false
        panel.title = L10n.text("打开照片")
        panel.allowedContentTypes = DirectoryContents.supportedExtensions.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK, let url = panel.url { open(url) }
    }
    func openPinejayPhoto(_ photo: ActivePinejayPhoto) {
        registerRemotePhoto(photo)
        pendingRemotePhoto = photo
        open(photo.cacheURL)
    }

    /// 断开或切换松鸦图库时关闭画布上当前打开的旧松鸦照片。
    func closeCurrentRemotePhoto() {
        guard activeRemotePhoto != nil else { return }
        cancelQuickPreset()
        cancelHSLTarget()
        cancelCurveTarget()
        saveWork?.cancel()
        saveWork = nil
        geometryDraft = nil
        scheduler.setInteracting(false)
        pendingOpenID = UUID()
        pendingRemotePhoto = nil
        activeRemotePhoto = nil
        remoteReadOnlyReason = nil
        file = nil
        result = nil
        neutral = nil
        committedEdit = nil
        dirty = false
        error = nil
        saveError = nil
        statusState = .none
        editSnapshots = []
        quarantinedEditSnapshots = []
        pendingExternalReload = nil
        clearReferenceView(evictCache: true)
        editRevision = UUID()
        sourceRevision = UUID()
        onRemotePhotoCleared?()
    }

    private func resolveMatchingRemotePhoto(for url: URL) -> ActivePinejayPhoto? {
        let targetStd = url.standardizedFileURL
        if let pending = pendingRemotePhoto, pending.cacheURL.standardizedFileURL == targetStd {
            return pending
        }
        if let current = activeRemotePhoto, current.cacheURL.standardizedFileURL == targetStd {
            return current
        }
        return nil
    }

    private func reconcileOpenPrefetch(for url: URL, matchingRemote: ActivePinejayPhoto?) {
        if matchingRemote == nil {
            recordOpenedPhotoForPrefetch(url)
            cancelAdjacentPrefetch(unlessMatching: referenceSource(url))
        } else {
            cancelAdjacentPrefetch()
        }
    }

    func open(_ url: URL) {
        let url = (try? MacBatchExportItem.resourceKey(url)).flatMap { batchSelectionPhotos[$0]?.url } ?? url
        guard !exporting, !isAgentTakeoverLocked else {
            pendingRemotePhoto = nil
            return
        }
        let matchingRemote = resolveMatchingRemotePhoto(for: url)
        pendingRemotePhoto = matchingRemote
        cancelQuickPreset()
        pendingOpenID=UUID(); importing=false
        cancelHSLTarget()
        cancelCurveTarget()
        if file == url && result != nil, acceptedOriginalSource == referenceSource(url) {
            if activeRemotePhoto != matchingRemote {
                activeRemotePhoto = matchingRemote
                if matchingRemote == nil {
                    remoteReadOnlyReason = nil
                    onRemotePhotoCleared?()
                }
            }
            pendingRemotePhoto = nil
            return
        }
        reconcileOpenPrefetch(for: url, matchingRemote: matchingRemote)
        ParameterValueField.cancelPendingInputs()
        if geometryDraft != nil {
            requestLeavingGeometryDraft { [weak self] in
                self?.pendingRemotePhoto = matchingRemote
                self?.open(url)
            }
            return
        }
        if hasActiveInteractiveCurveOrGrading { cancelAdjustmentInteraction() }
        if scheduler.interacting { setInteracting(false) }
        AnalogBridge.trimMemory()
        guard saveEdits() else { return }
        let session: AdjustmentTransferSession
        do {
            session = try requireAdjustmentSession()
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return
        }
        var restoredRecord: MacPhotoEditRecord
        do {
            let openRepair = try editStore!.repairLegacyNormalX3fOnOpen(for: url)
            restoredRecord = openRepair.record
            if let writeError = openRepair.writeError {
                DiagnosticCenter.appErrorDiagnostics.record(
                    writeError as NSError,
                    operation: .editPersistence,
                    stage: "repairLegacyNormalX3fOnOpen"
                )
            }
            if openRepair.repaired {
                session.rememberExternalSave(restoredRecord)
            }
        } catch let unusable as UnusableEditRecordError {
            guard let cleared = recoverUnusableRecordOnOpen(url, message: unusable.localizedDescription, session: session) else {
                return
            }
            restoredRecord = cleared
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return
        }
        let info: HDRSourceInfo?
        var sdrFallback = false
        var openContext: [String: String] = [:]
        if let ext = ErrorDiagnostics.fileNameExtension(url) { openContext["extension"] = ext }
        DiagnosticCenter.recordBreadcrumb(category: "import", stage: "openStart", message: "Opening photo", context: openContext)
        do { info=try probeHDRSource(url, { sdrFallback = true }) }
        catch {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .photoImport, stage: "probeHDR", context: openContext)
            clearReferenceView(evictCache: true)
            self.error=error.localizedDescription; return
        }
        var candidate: Adjustments
        do { candidate = try restoredRecord.state?.settings ?? RenderEngine.defaultSettings(for: url, sourceIsHDR: info != nil, defaults: captureSharpeningDefaultsStore) }
        catch {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .photoImport, stage: "defaultSettings", context: openContext)
            clearReferenceView(evictCache: true)
            self.error=error.localizedDescription; return
        }
        if sdrFallback { candidate.hdr?.mode = .sdr }
        var cameraHDR = (info == nil && candidate.isHDREditing) ? try? probeCameraRAWSource(url, candidate.processing.core) : nil
        guard !candidate.isHDREditing || info != nil || cameraHDR != nil else {
            clearReferenceView(evictCache: true)
            self.error=L10n.text("此照片没有可编辑的 HDR 增益图。")
            return
        }
        if !validateHDRDecodeOnOpen(
            url: url, info: info, sdrFallback: sdrFallback, session: session,
            restoredRecord: &restoredRecord, candidate: &candidate, cameraHDR: &cameraHDR
        ) { return }
        let opening=UUID(); pendingOpenID=opening
        if candidate.isHDREditing && candidate.hdrCameraAIEnabled {
            activateOpen(url, record: restoredRecord, settings: candidate, isHDR: info != nil, cameraHDR: cameraHDR)
            return
        }
        if info != nil || candidate.isHDREditing {
            importing=true
            let snapshot=candidate
            let hdrEdge = snapshot.isHDREditing ? previewLongEdge : nil
            let hdrSource = hdrEdge.map { _ in MacReferenceSource(url, raster: RenderEngine.isRasterInput(url),
                                                               hdrFingerprint: info?.fingerprint) }
            let storedLook=restoredRecord.state?.filmID ?? ""
            let look=snapshot.masterRecipe?.lutURL(forSettingsVersion: snapshot.recipeSettingsVersion) ?? films.first(where:{ $0.id==storedLook || "builtin:\($0.url.lastPathComponent)"==storedLook })?.url
            let gpuMode = desiredEngineGPUMode
            let openIsProRAW = (info?.isProRAW ?? cameraHDR?.isProRAW) == true
            let neutralSettings = initialNeutralGeometrySettings(
                url: url, restored: restoredRecord.state, candidate: snapshot, isProRAW: openIsProRAW
            )
            queue.async { [weak self] in
                guard let self else { return }
                do {
                    let engine=try RenderEngine(gpuMode: gpuMode)
                    let neutral=try engine.render(url,settings:neutralSettings,lut:nil,edge:hdrEdge ?? 2000)
                    var preview = snapshot
                    if snapshot.isHDREditing { preview.hdr = snapshot.hdr?.previewSettings() }
                    let result=try engine.render(url,settings:preview,lut:look,edge:hdrEdge ?? 2000)
                    if let hdrSource, let hdrEdge, let neutral, neutral.hdr != nil {
                        self.geometryReferenceCache = (MacNeutralReferenceKey(source: hdrSource, settings: neutralSettings, edge: hdrEdge), neutral)
                    }
                    DispatchQueue.main.async {
                        guard self.pendingOpenID==opening else { return }
                        self.importing=false
                        self.activateOpen(url,record:restoredRecord,settings:snapshot,isHDR:info != nil,cameraHDR:cameraHDR,
                                          neutral:neutral,result:result,hdrEdge:hdrEdge,hdrSource:hdrSource)
                    }
                } catch {
                    DispatchQueue.main.async {
                        guard self.pendingOpenID==opening else { return }
                        self.importing=false
                        self.clearReferenceView(evictCache: true)
                        self.error=error.localizedDescription
                    }
                }
            }
            return
        }
        importing=false
        activateOpen(url,record:restoredRecord,settings:candidate,isHDR:false,cameraHDR:cameraHDR,sdrFallback:sdrFallback)
    }

    private func validateHDRDecodeOnOpen(
        url: URL,
        info: HDRSourceInfo?,
        sdrFallback: Bool,
        session: AdjustmentTransferSession,
        restoredRecord: inout MacPhotoEditRecord,
        candidate: inout Adjustments,
        cameraHDR: inout HDRSourceInfo?
    ) -> Bool {
        guard restoredRecord.state != nil, candidate.isHDREditing, let hdrSource = info ?? cameraHDR else {
            return true
        }
        do {
            try hdrSource.validateEditDecodeVersion(candidate.proRAWDecodeVersion)
            return true
        } catch HDRSettings.ModeError.invalidSettings {
            let message = HDRSettings.ModeError.invalidSettings.localizedDescription
            guard let cleared = recoverUnusableRecordOnOpen(url, message: message, session: session) else {
                clearReferenceView(evictCache: true)
                return false
            }
            restoredRecord = cleared
            do { candidate = try RenderEngine.defaultSettings(for: url, sourceIsHDR: info != nil, defaults: captureSharpeningDefaultsStore) }
            catch { clearReferenceView(evictCache: true); self.error = error.localizedDescription; return false }
            if sdrFallback { candidate.hdr?.mode = .sdr }
            cameraHDR = (info == nil && candidate.isHDREditing) ? try? probeCameraRAWSource(url, candidate.processing.core) : nil
            return true
        } catch {
            clearReferenceView(evictCache: true)
            self.error = error.localizedDescription
            return false
        }
    }

    private func recoverUnusableRecordOnOpen(_ url: URL, message: String, session: AdjustmentTransferSession) -> MacPhotoEditRecord? {
        let formatted = L10n.format("无法恢复调整：%@", message)
        let confirmed: Bool
        if let prompt = confirmUnusableRecordReset {
            confirmed = prompt(url, formatted)
        } else if let app = NSApp, app.windows.contains(where: \.isVisible) {
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = L10n.text("重置全部调整？")
            alert.informativeText = "\(formatted)\n\n\(L10n.text("恢复当前照片的全部调整，不改写原始照片。"))"
            let resetButton = alert.addButton(withTitle: L10n.text("重置全部调整"))
            if #available(macOS 11.0, *) { resetButton.hasDestructiveAction = true }
            alert.addButton(withTitle: L10n.text("取消"))
            confirmed = alert.runModal() == .alertFirstButtonReturn
        } else {
            confirmed = false
        }
        guard confirmed else {
            saveError = formatted
            return nil
        }
        do {
            let cleared = try session.resetToUnmodified(url)
            saveError = nil
            adjustmentHistoryRevision &+= 1
            return cleared
        } catch {
            saveError = L10n.format("无法恢复调整：%@", String(describing: error.localizedDescription))
            return nil
        }
    }

    private func resolvedOpenBaselineCaptureSharpening(
        url: URL,
        restored: MacPhotoEditState?,
        candidate: Adjustments,
        isProRAW: Bool
    ) -> CaptureSharpeningSettings {
        guard !isProRAW else { return .v4LegacyDefault }
        let openConfiguredDefault = (restored == nil && !RenderEngine.isRasterInput(url) && !RenderEngine.isX3fInput(url) && candidate.processing == .v4)
            ? candidate.captureSharpening
            : configuredCaptureSharpeningDefault
        return Self.resolveOpenBaselineCaptureSharpening(
            url: url, restored: restored, candidate: candidate, configuredDefault: openConfiguredDefault
        )
    }

    private func initialNeutralGeometrySettings(
        url: URL,
        restored: MacPhotoEditState?,
        candidate: Adjustments,
        isProRAW: Bool
    ) -> Adjustments {
        var neutral = candidate.neutralGeometrySettings
        if !RenderEngine.isRasterInput(url), !RenderEngine.isX3fInput(url), !isProRAW, neutral.processing == .v4 {
            neutral.captureSharpening = resolvedOpenBaselineCaptureSharpening(
                url: url, restored: restored, candidate: candidate, isProRAW: false
            )
        }
        return neutral
    }

    private func activateOpen(_ url: URL,record restoredRecord: MacPhotoEditRecord,settings candidate: Adjustments,
                              isHDR: Bool,cameraHDR: HDRSourceInfo?,neutral stagedNeutral: RenderedImage? = nil,result stagedResult: RenderedImage? = nil,
                              hdrEdge: Int? = nil,hdrSource: MacReferenceSource? = nil,sdrFallback: Bool = false) {
        RenderEngine.warmDefaultLensDatabase()
        resetAITask()
        cancelViewportResize()
        clearMasterRecipePreviews()
        committedEdit = restoredRecord
        let restored = restoredRecord.state
        openBaselineCaptureSharpening = resolvedOpenBaselineCaptureSharpening(
            url: url, restored: restored, candidate: candidate, isProRAW: cameraHDR?.isProRAW == true
        )
        editRevision = UUID()
        scheduler.setInteracting(false)
        sourceRevision = UUID()
        let nextRemote = (pendingRemotePhoto?.cacheURL.standardizedFileURL == url.standardizedFileURL)
            ? pendingRemotePhoto
            : ((activeRemotePhoto?.cacheURL.standardizedFileURL == url.standardizedFileURL) ? activeRemotePhoto : nil)
        pendingRemotePhoto = nil
        let hadRemote = activeRemotePhoto != nil
        activeRemotePhoto = nextRemote
        if nextRemote == nil { remoteReadOnlyReason = nil }
        if hadRemote && nextRemote == nil { onRemotePhotoCleared?() }
        file = url; sourceIsHDR=isHDR; rawHDRSource=cameraHDR; neutral=stagedNeutral; result=stagedResult
        rawSourceSupportsDetail = stagedResult?.supportsRawDetail ?? (candidate.isHDREditing ? cameraHDR?.supportsRawDetail : nil)
        captureSharpeningReport = stagedResult?.captureSharpeningReport
        if let cameraHDR {
            probedCameraRAWCache = (referenceSource(url), candidate.processing.core, cameraHDR)
        } else {
            probedCameraRAWCache = nil
        }
        pendingSDRFallbackNotice = sdrFallback
        sourceUsesSDRFallback = sdrFallback
        error=nil; previewOutdated=false; statusState = .none
        pendingImportEvent = true
        updatingMetadata = true
        settings = candidate
        if let masterRecipeID = restored?.masterRecipeID {
            settings.masterRecipeID = masterRecipeID
        }
        let filmID = restored?.filmID ?? ""
        if settings.masterRecipeID != nil {
            selectedFilmID = ""
        } else {
            selectedFilmID = films.first(where: { $0.id == filmID || "builtin:\($0.url.lastPathComponent)" == filmID })?.id ?? filmID
        }
        updatingMetadata = false
        normalizeAdjustmentNavigation()
        dirty = false
        saveStatusKey = restored == nil ? "" : "已恢复上次调整"
        processingMigrationReceipt = try? editStore?.processingMigration(for: url)
        clearSaveStatusLater()
        if let stagedResult {
            clearOpeningPreview()
            invalidateScheduledRenders()
            publishedResultTileRenderID = detailTileRenderID
            acceptedOriginalSource=referenceSource(url)
            if let hdrEdge, let hdrSource, hdrSource == acceptedOriginalSource, let stagedNeutral,
               stagedResult.hdr != nil {
                let work = renderWork(file: url, preview: settings, edge: hdrEdge, pass: .exact, verifiedSource: hdrSource)
                exactPreviewCache.useScope(work.previewScope)
                exactPreviewCache.store(neutral: stagedNeutral, result: stagedResult, for: work)
            }
            if isRecordModified(restoredRecord), restoredRecord.state == editState(settings: settings),
               settings.hdr?.missingResourceMessage == nil {
                completedEditPreview = .init(record: restoredRecord, image: stagedResult.image)
            }
            statusState = .preview(stagedResult.image.width,stagedResult.image.height,original:false)
            pendingImportEvent=false; onUsage(.photoImported)
            // 这条路径不再安排渲染，蒙版区域要在这里补画。
            refreshMaskOverlayIfNeeded()
            if settings.isHDREditing {
                if inspectorExpansionMode.allowsToolCoExpansion {
                    var nav = adjustmentNavigation
                    var expansion = inspectorExpansion
                    expansion.ensureToolExpanded(.exposure, navigation: &nav, isHDREditing: true)
                    inspectorExpansion = expansion
                    adjustmentNavigation = nav
                } else {
                    adjustmentNavigation.selectTool(.exposure)
                }
            }
        } else {
            seedOpeningPreviewIfEligible(for: url, candidate: settings)
            schedule(immediate: true)
        }
        if settings.isHDREditing { error = settings.hdr?.missingResourceMessage }
        reloadEditSnapshots()
        startProcessingMigrationIfNeeded()
    }

    static func extractOpeningPreview(for url: URL, maxPixelSize: Int = 1600) -> CGImage? {
        let raster = RenderEngine.isRasterInput(url)
        let options: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageIfAbsent: raster,
            kCGImageSourceCreateThumbnailFromImageAlways: raster,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
            kCGImageSourceShouldCache: false
        ]
        let sourceOptions: [CFString: Any] = [kCGImageSourceShouldCache: false]
        if let source = CGImageSourceCreateWithURL(url as CFURL, sourceOptions as CFDictionary),
           let thumb = CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary) {
            return thumb
        }
        if RenderEngine.isX3fInput(url) {
            return X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: maxPixelSize)
        }
        return nil
    }

    private func seedOpeningPreviewIfEligible(for url: URL, candidate: Adjustments) {
        guard !candidate.isHDREditing && candidate.geometrySettings.isIdentity else {
            clearOpeningPreview()
            return
        }
        let hasVisualAdjustments = MacEditorAdjustmentRules.isModified(
            scope: .all,
            snapshot: editState(settings: candidate),
            context: adjustmentContext
        )
        let seeded = PhotoThumbnails.shared.cachedPreview(for: url, allowUnedited: !hasVisualAdjustments)
        openingPreview = seeded?.image
        openingPreviewTask?.cancel()
        openingPreviewTask = nil
        guard !hasVisualAdjustments, seeded?.isEdited != true else { return }

        let expectedRevision = sourceRevision
        openingPreviewTask = Task.detached(priority: .userInitiated) { [weak self] in
            guard !Task.isCancelled,
                  let image = EditorModel.extractOpeningPreview(for: url),
                  !Task.isCancelled else { return }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.sourceRevision == expectedRevision,
                      self.result == nil,
                      self.error == nil,
                      !self.aiState.isRunning,
                      !self.aiRequiresExplicitRetry else { return }
                if let existing = self.openingPreview,
                   max(image.width, image.height) <= max(existing.width, existing.height) {
                    return
                }
                self.openingPreview = image
            }
        }
    }
    func autoExposure() {
        guard let file, result != nil, !importing, !autoExposing, !exporting, geometryDraft == nil else { return }
        let snapshot = settings, revision = editRevision
        let source = sourceRevision, opening = pendingOpenID
        let gpuMode = desiredEngineGPUMode
        autoExposing = true
        queue.async { [weak self] in
            let result = Result { try RenderEngine(gpuMode: gpuMode).autoExposure(file, settings: snapshot) }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.autoExposing = false
                guard self.file == file, self.sourceRevision == source, self.pendingOpenID == opening,
                      self.editRevision == revision, self.settings == snapshot else { return }
                switch result {
                case .success(let ev): self.settings.set(.exposure, to: ev)
                case .failure(let error): self.error = error.localizedDescription
                }
            }
        }
    }

    func export(png: Bool) {
        export(format: png ? .png : .jpeg)
    }

    func suggestedExportFileName(format: ExportFormat) -> String {
        let stem = displayFileStem ?? file?.deletingPathExtension().lastPathComponent ?? "photo"
        let lookName = settings.masterRecipe?.title ?? selectedFilm?.name ?? "neutral"
        return stem + "-" + lookName + "." + format.suffix
    }

    func export(format: ExportFormat) {
        guard canExport, file != nil else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [format.contentType]
        panel.nameFieldStringValue = suggestedExportFileName(format: format)
        let showJpegQuality = format.supportsJpegQuality
        let showSizeEstimate = format.supportsJpegSizeEstimation
        let showSharpening = format != .renderedDNG
        let showTiffCompression = format == .tiff
        let showColorSpace = !settings.isHDREditing && format.supportsExportColorSpace
        let showPrivacyOptions = format != .renderedDNG
        let accessoryHeight = 110
            + (showJpegQuality ? (showSizeEstimate ? 104 : 84) : 0)
            + (showSharpening ? 58 : 0)
            + (showTiffCompression ? 58 : 0)
            + (showColorSpace ? 54 : 0)
            + (showPrivacyOptions ? 102 : 0)
        let sizePicker = NSHostingView(
            rootView: ExportSizeAccessory(
                model: self,
                format: format,
                showOutputSharpening: showSharpening,
                showTiffCompression: showTiffCompression,
                showColorSpace: showColorSpace,
                showPrivacyOptions: showPrivacyOptions
            ).padding(12).frame(width: 360)
        )
        sizePicker.frame = NSRect(x: 0, y: 0, width: 360, height: accessoryHeight)
        panel.accessoryView = sizePicker
        defer { clearExportSizeEstimate() }
        guard panel.runModal() == .OK, let output = panel.url else { return }
        export(to: output,format:format)
    }

    func export(to output: URL,format: ExportFormat? = nil) {
        guard canExport, let file else { return }
        setCaptureSharpeningMaskPreview(false)
        exporting = true
        let settings = settings, lut = settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url, longEdge = exportLongEdge
        let resolvedFormat = format ?? ExportFormat.forOutput(output)
        let sharpening: OutputSharpening = resolvedFormat == .renderedDNG ? .off : exportOutputSharpening
        let compression: TiffCompression = resolvedFormat == .tiff ? exportTiffCompression : .deflate
        let colorSpace: ExportColorSpace = (!settings.isHDREditing && resolvedFormat.supportsExportColorSpace) ? exportColorSpace : .sRGB
        let jpegQuality = resolvedFormat.supportsJpegQuality ? ExportJPEGQuality.clamped(exportJpegQuality) : ExportJPEGQuality.defaultQuality
        let includeLocation = resolvedFormat != .renderedDNG && exportIncludeLocation
        let includeSerialNumbers = resolvedFormat != .renderedDNG && exportIncludeSerialNumbers
        let generation = aiGeneration
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            do {
                let activeEngine = try self.ensureEngine()
                _ = try activeEngine.render(file, settings: settings, lut: lut, edge: nil, output: output,
                                            interactive: false, exportLongEdge: longEdge, exportFormat: format,
                                            outputSharpening: sharpening, tiffCompression: compression,
                                            exportColorSpace: colorSpace,
                                            jpegQuality: jpegQuality,
                                            includeLocation: includeLocation,
                                            includeSerialNumbers: includeSerialNumbers)
                DispatchQueue.main.async {
                    DiagnosticCenter.recordBreadcrumb(
                        category: "export",
                        stage: "exportCompleted",
                        message: "Single photo export succeeded",
                        context: ["format": resolvedFormat.suffix]
                    )
                    self.exporting = false; self.statusState = .exported(output.lastPathComponent)
                    self.onUsage(.exportCompleted)
                }
            } catch {
                DispatchQueue.main.async {
                    DiagnosticCenter.appErrorDiagnostics.record(
                        error as NSError,
                        operation: .photoExport,
                        stage: "exportFile",
                        context: ["format": resolvedFormat.suffix]
                    )
                    self.exporting = false
                    self.error = error.localizedDescription
                    if self.file == file, self.settings == settings, self.aiGeneration == generation {
                        self.handleAIFailure(error)
                    }
                }
            }
        }
    }
}
