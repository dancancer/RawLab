import RawLabKit
import AppKit
import SwiftUI
import UniformTypeIdentifiers

extension EditorModel {
    func setInteracting(_ value: Bool) {
        guard scheduler.interacting != value else { return }
        if value {
            cancelAdjacentPrefetch()
            beginAdjustmentInteraction()
        }
        scheduler.setInteracting(value); statusStateSlice.interactionRevision &+= 1
        guard file != nil else { refreshBusy(); return }
        if geometryDraft != nil {
            if !value && !geometryDraftPreviewReady { schedule(forceExact: true) }
            refreshBusy()
            return
        }
        if value {
            schedule()
        } else {
            finishAdjustmentInteraction()
            DiagnosticCenter.recordBreadcrumb(
                category: "adjustment",
                stage: "interactionCommitted",
                message: "Adjustment interaction committed"
            )
            schedule(forceExact: true)
            if maskOverlayEnabled { scheduleMaskOverlayAfterPhotoIfNeeded() }
        }
    }
    func schedule() {
        schedule(forceExact: false, immediate: false)
    }
    func schedule(immediate: Bool) {
        schedule(forceExact: false, immediate: immediate)
    }
    func updatePreviewLongEdge(_ edge: Int) {
        let edge = min(65535, max(1, edge))
        guard previewLongEdge != edge else { return }
        previewLongEdge = edge
        viewportResizeWork?.cancel()
        viewportResizeWork = nil
        let holdProxy = settings.isDenoiseEnabled && result?.isFullResolution == false && !fullResolution
        if holdProxy {
            let work = DispatchWorkItem { [weak self] in
                guard let self else { return }
                self.viewportResizeWork = nil
                self.renderPreviewLongEdge = self.previewLongEdge
                self.schedule()
                self.refreshBusy()
            }
            viewportResizeWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.2, execute: work)
            refreshBusy()
        } else {
            renderPreviewLongEdge = edge
            if !fullResolution || scheduler.interacting { schedule() }
        }
    }
    func cancelViewportResize() {
        viewportResizeWork?.cancel()
        viewportResizeWork = nil
        renderPreviewLongEdge = previewLongEdge
    }
    func schedule(forceExact: Bool, immediate: Bool = false) {
        guard let file else { return }
        cancelAdjacentPrefetch(unlessMatching: immediate ? referenceSource(file) : nil)
        if !masterRecipePreviewPanelVisible,
           masterRecipePreviewCache.key != nil,
           masterRecipePreviewCache.key != currentMasterRecipePreviewKey {
            clearMasterRecipePreviews()
        }
        synchronizeAI()
        if settings.activeAIDenoise && (aiState.isRunning || aiRequiresExplicitRetry) {
            clearOpeningPreview()
            invalidateScheduledRenders()
            previewOutdated = true
            refreshBusy()
            return
        }
        if !settings.isDenoiseEnabled { cancelViewportResize() }
        if missingFilm || missingMasterRecipe {
            previewOutdated = true
            invalidateEditedThumbnail(for: file)
        }
        let preview = geometryPreviewSettings
        let interactive = geometryDraft == nil && scheduler.interacting && !forceExact
        let work = renderWork(file: file, preview: preview,
                              edge: renderPreviewLongEdge,
                              pass: interactive ? .interactive : .exact)
        if interactive, !previewOutdated, let latest = scheduler.latest?.value, work.rendersSamePhoto(as: latest) { return refreshBusy() }
        // 粗略画面不进缓存；画面真的改了时，换 photoRevision 已经把缓存清掉。
        if !interactive { exactPreviewCache.useScope(work.previewScope) }
        _ = submitScheduledRender(work, fileID: file.standardizedFileURL.path, pass: work.pass)
        error = nil
        if interactive || exactPreviewCache.frames(for: work) != nil {
            if !workerActive { launchNextRender() }
            else { refreshBusy() }
        } else if immediate {
            busy = true
            if !immediateRenderScheduled {
                immediateRenderScheduled = true
                DispatchQueue.main.async { [weak self] in
                    guard let self else { return }
                    self.immediateRenderScheduled = false
                    self.launchNextRender()
                }
            }
        } else {
            busy = true
            debounceTimer?.schedule(deadline: .now() + 0.15, repeating: .never, leeway: .milliseconds(5))
        }
    }

    func renderWork(file: URL, preview: Adjustments, edge: Int?, pass: RenderPass,
                    verifiedSource: MacReferenceSource? = nil) -> RenderWork {
        _ = syncResolvedAssistantPreviewIfNeeded()
        let degradedLook = activeAgentPreviewSettings == nil && (missingFilm || missingMasterRecipe)
        let activeFilm = activeAgentPreviewFilmID.flatMap { resolvedAgentFilm(for: $0) } ?? selectedFilm
        let effectiveLUT: URL? = degradedLook ? nil : (preview.masterRecipe?.lutURL(forSettingsVersion: preview.recipeSettingsVersion) ?? activeFilm?.url)
        let source = verifiedSource ?? referenceSource(file)
        let eligibleForExactScope = activeAgentPreviewSettings == nil && !degradedLook && geometryDraft == nil && !scheduler.interacting && !preview.activeAIDenoise &&
            (!preview.isHDREditing || preview.hdr?.missingResourceMessage == nil) &&
            source.modified != nil && source.size != nil
        let lookIdentity = eligibleForExactScope ? effectiveLUT.flatMap { try? OriginalFileIdentity($0) } : nil
        let scope: MacExactPreviewCache.Scope? = eligibleForExactScope && (effectiveLUT == nil || lookIdentity != nil)
            ? .init(source: source, photoRevision: photoRevision, look: lookIdentity) : nil
        return RenderWork(file: file, settings: preview, source: source, lut: effectiveLUT,
                          edge: edge, pass: pass,
                          draftEpoch: geometryDraftEpoch, editingGeometry: geometryDraft != nil,
                          previewScope: scope, includeClipping: clippingOverlayEnabled,
                          tileRenderID: detailTileRenderID, baselineCaptureSharpening: openBaselineCaptureSharpening,
                          sourceIsProRAW: rawHDRSource?.isProRAW ?? false)
    }

    func setClippingOverlayEnabled(_ enabled: Bool) {
        guard clippingOverlayEnabled != enabled else { return }
        clippingOverlayEnabled = enabled
        guard enabled, file != nil, !settings.isHDREditing, geometryDraft == nil, result?.clipping == nil else { return }
        schedule(forceExact: !scheduler.interacting)
    }

    func launchNextRender() {
        guard !workerActive, let request = scheduler.startNext() else {
            refreshBusy()
            return
        }
        workerActive = true
        let work = request.value
        if let cached = exactPreviewCache.frames(for: work) {
            finish(request, neutral: cached.neutral, result: cached.result, failure: nil)
            return
        }
        let readerLease = aiModelAccessTracker.beginReader()
        let probeCameraRAW = self.probeCameraRAWSource
        let needsCameraHDRProbe = !sourceIsHDR && !work.source.raster &&
            (probedCameraRAWCache?.source != work.source || probedCameraRAWCache?.processing != work.settings.processing.core)
        let invalidationEpoch = currentRenderInvalidationEpoch()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            final class ProbeBox: @unchecked Sendable { var info: HDRSourceInfo? }
            let cameraHDRGroup = DispatchGroup()
            let probedCameraHDR = ProbeBox()
            if needsCameraHDRProbe {
                cameraHDRGroup.enter()
                let probeURL = work.file
                let probeProcessing = work.settings.processing.core
                DispatchQueue.global(qos: .userInitiated).async {
                    defer { cameraHDRGroup.leave() }
                    probedCameraHDR.info = try? probeCameraRAW(probeURL, probeProcessing)
                }
            }
            defer { if needsCameraHDRProbe { cameraHDRGroup.wait() } }
            do {
                let sourceReplaced = self.detectSourceReplaced(for: work.source)
                let sessionOutcome = try self.parkOrAdoptWarmSession(for: work, sourceReplaced: sourceReplaced)
                if let hit = sessionOutcome.instantHit {
                    let resolvedHDR = self.resolveInstantHitCameraHDR(
                        hit: hit, work: work, needsCameraHDRProbe: needsCameraHDRProbe,
                        cameraHDRGroup: cameraHDRGroup, probedCameraHDR: { probedCameraHDR.info })
                    DispatchQueue.main.async {
                        self.finish(request, neutral: hit.neutral, result: hit.result, failure: nil,
                                    originalSourceSize: hit.originalSourceSize, probedCameraHDR: resolvedHDR)
                    }
                    return
                }
                let activeEngine = sessionOutcome.engine
                let shouldCancelRef: () -> Bool = { [weak self] in self?.isRenderRequestSuperseded(request.id, invalidationEpoch: invalidationEpoch) ?? true }
                let shouldCancelExact: (() -> Bool)? = work.pass == .exact ? shouldCancelRef : nil
                if work.settings.isHDREditing {
                    self.originalCache = nil
                    let neutralSettings = work.effectiveNeutralGeometrySettings
                    let neutralEdge = work.edge ?? 2000
                    let key = MacNeutralReferenceKey(source: work.source, settings: neutralSettings, edge: neutralEdge)
                    let neutral: RenderedImage?
                    if let cached = self.geometryReferenceCache, cached.key == key, cached.frame.hdr != nil {
                        neutral = cached.frame
                    } else {
                        neutral = try activeEngine.render(work.file, settings: neutralSettings, lut: nil, edge: neutralEdge, shouldCancel: shouldCancelRef)
                        self.geometryReferenceCache = neutral.map { (key, $0) }
                    }
                    var preview = work.settings
                    preview.hdr = work.settings.hdr?.previewSettings()
                    let result=try activeEngine.render(work.file,settings:preview,lut:nil,edge:work.edge,
                        interactive:work.pass == .interactive, shouldCancel: shouldCancelExact)
                    if needsCameraHDRProbe { cameraHDRGroup.wait() }
                    let hdrProbe: HDRSourceInfo?? = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                    DispatchQueue.main.async { self.finish(request,neutral:neutral,result:result,failure:nil,probedCameraHDR:hdrProbe) }
                    return
                }
                let originalKey = MacNeutralReferenceKey(source: work.source, settings: work.effectiveNeutralSettings, edge: nil)
                let key = MacNeutralReferenceKey(source: work.source, settings: work.effectiveNeutralGeometrySettings, edge: nil)
                let requiresOriginal = work.editingGeometry || key.usesOriginal || !work.settings.lensSettings.isEnabled
                let needOriginal = requiresOriginal && (self.originalCache?.key != originalKey || self.originalCache?.frame.histogram.count != 3)
                let needInitialNeutral = self.originalCache?.key.source != work.source && self.geometryReferenceCache?.key.source != work.source
                let result: RenderedImage?
                let neutral: RenderedImage?
                let origSize: CGSize?
                let resolvedCameraHDR: HDRSourceInfo??
                if (needOriginal || needInitialNeutral) && !work.editingGeometry {
                    if try self.renderProgressiveColdOpenIfEligible(
                        work: work, request: request, activeEngine: activeEngine,
                        adoptedWarm: sessionOutcome.adoptedWarm, needInitialNeutral: needInitialNeutral,
                        shouldCancelRef: shouldCancelRef, cameraHDRGroup: cameraHDRGroup,
                        needsCameraHDRProbe: needsCameraHDRProbe, probedCameraHDR: { probedCameraHDR.info },
                        isSuperseded: { self.isRenderRequestSuperseded(request.id, invalidationEpoch: invalidationEpoch) }
                    ) {
                        let earlyCameraHDR: HDRSourceInfo?? = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                        DispatchQueue.main.async { self.finish(request, neutral: nil, result: nil, failure: nil, probedCameraHDR: earlyCameraHDR) }
                        return
                    }
                    result = try activeEngine.render(work.file, settings: work.settings, lut: work.lut,
                                                     edge: work.edge, output: nil,
                                                     interactive: work.pass == .interactive,
                                                     viewportPreview: work.edge != nil,
                                                     includeClipping: work.includeClipping,
                                                     shouldCancel: shouldCancelExact)
                    if needsCameraHDRProbe { cameraHDRGroup.wait() }
                    let earlyCameraHDR: HDRSourceInfo?? = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                    if let result {
                        DispatchQueue.main.async {
                            self.publishEarlyResult(request, result: result, probedCameraHDR: earlyCameraHDR)
                        }
                    }
                    if self.isRenderRequestSuperseded(request.id, invalidationEpoch: invalidationEpoch) {
                        DispatchQueue.main.async {
                            self.finish(request, neutral: nil, result: nil, failure: nil, probedCameraHDR: earlyCameraHDR)
                        }
                        return
                    }
                    guard let resolvedNeutral = try self.resolveInitialNeutralReferences(
                        work: work, originalKey: originalKey, key: key, renderOriginal: requiresOriginal,
                        activeEngine: activeEngine, shouldCancel: shouldCancelRef,
                        isSuperseded: { self.isRenderRequestSuperseded(request.id, invalidationEpoch: invalidationEpoch) }
                    ) else {
                        DispatchQueue.main.async { self.finish(request, neutral: nil, result: nil, failure: nil, probedCameraHDR: earlyCameraHDR) }
                        return
                    }
                    neutral = resolvedNeutral
                    origSize = self.originalCache.map {
                        CGSize(width: CGFloat($0.frame.nativeWidth ?? $0.frame.pixelWidth),
                               height: CGFloat($0.frame.nativeHeight ?? $0.frame.pixelHeight))
                    }
                    resolvedCameraHDR = earlyCameraHDR
                } else {
                    if needOriginal {
                        self.originalCache = nil
                        if self.geometryReferenceCache?.key.source != work.source { self.geometryReferenceCache = nil }
                        let origEngine = try self.neutralReferenceEngine(for: work, activeEngine: activeEngine, includeLensDifference: true)
                        if let original = try origEngine.render(work.file, settings: work.effectiveNeutralSettings, lut: nil, edge: nil,
                                                                referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false, shouldCancel: shouldCancelRef) {
                            self.originalCache = (originalKey, original)
                        }
                    }
                    if work.editingGeometry || key.usesOriginal {
                        neutral = self.originalCache?.frame
                    } else if let cached = self.geometryReferenceCache, cached.frame.histogram.count == 3,
                              cached.key.canServe(key, fullResolution: cached.frame.isFullResolution) {
                        neutral = cached.frame
                        self.geometryReferenceCache = (key, cached.frame)
                    } else {
                        let geomEngine = try self.neutralReferenceEngine(for: work, activeEngine: activeEngine, includeLensDifference: false)
                        neutral = try geomEngine.render(work.file, settings: work.effectiveNeutralGeometrySettings, lut: nil, edge: nil,
                                                        referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false, shouldCancel: shouldCancelRef)
                        if let neutral { self.geometryReferenceCache = (key, neutral) }
                    }
                    result = try activeEngine.render(work.file, settings: work.settings, lut: work.lut,
                                                     edge: work.edge, output: nil, interactive: work.pass == .interactive,
                                                     viewportPreview: work.edge != nil, includeClipping: work.includeClipping, shouldCancel: shouldCancelExact)
                    origSize = self.originalCache.map {
                        CGSize(width: CGFloat($0.frame.nativeWidth ?? $0.frame.pixelWidth),
                               height: CGFloat($0.frame.nativeHeight ?? $0.frame.pixelHeight))
                    }
                    if needsCameraHDRProbe { cameraHDRGroup.wait() }
                    resolvedCameraHDR = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                }
                self.recordCompletedWarmSessionFrame(work: work, activeEngine: activeEngine, neutral: neutral,
                                                     result: result, originalSourceSize: origSize, probedCameraHDR: resolvedCameraHDR)
                DispatchQueue.main.async {
                    self.finish(request, neutral: neutral, result: result, failure: nil,
                                originalSourceSize: origSize, probedCameraHDR: resolvedCameraHDR)
                }
            } catch {
                let failure: Error? = Self.isCancellationError(error) ? nil : error
                DispatchQueue.main.async { self.finish(request, neutral: nil, result: nil, failure: failure) }
            }
        }
        refreshBusy()
    }

    private static func isCancellationError(_ error: Error) -> Bool {
        (error as? RenderError)?.isCancelled == true || (error as? HDRNativeError)?.status == SONY2FUJI_STATUS_CANCELLED
    }

    func publishEarlyResult(_ request: RenderRequest<RenderWork>, result: RenderedImage, probedCameraHDR: HDRSourceInfo??, isProgressivePreview: Bool = false) {
        let sameFile = request.value.file.standardizedFileURL == file?.standardizedFileURL
        if let probedCameraHDR, sameFile {
            probedCameraRAWCache = (request.value.source, request.value.settings.processing.core, probedCameraHDR)
            rawHDRSource = probedCameraHDR
        }
        guard workerActive, scheduler.latest?.id == request.id, sameFile,
              request.value.source == file.map({ referenceSource($0) }) else { return }
        let degradedLook = activeAgentPreviewSettings == nil && (missingFilm || missingMasterRecipe)
        guard request.value.draftEpoch == geometryDraftEpoch,
              (!degradedLook || request.value.lut == nil) else { return }
        if request.value.pass == .interactive && request.value.edge != renderPreviewLongEdge { return }
        clearOpeningPreview()
        if !request.value.editingGeometry { pendingGeometryPresentation = nil }
        var publishedResult = result
        if publishedResult.lensInfo == nil, !request.value.source.raster, let prevLens = self.result?.lensInfo {
            publishedResult.lensInfo = prevLens
        }
        self.result = publishedResult
        self.publishedResultTileRenderID = (!isProgressivePreview && request.value.pass == .exact) ? request.value.tileRenderID : nil
        if request.value.pass == .interactive { clearDetailTiles() }
        if request.value.settings.geometrySettings.isIdentity {
            self.sourceNativeSize = CGSize(
                width: CGFloat(result.nativeWidth ?? result.pixelWidth),
                height: CGFloat(result.nativeHeight ?? result.pixelHeight)
            )
        }
        let nextSupportsDetail = request.value.source.raster ? false : result.supportsRawDetail
        if rawSourceSupportsDetail != nextSupportsDetail { rawSourceSupportsDetail = nextSupportsDetail }
        if !isProgressivePreview {
            let nextCSReport = request.value.source.raster ? nil : result.captureSharpeningReport
            if captureSharpeningReport != nextCSReport { captureSharpeningReport = nextCSReport }
            previewOutdated = degradedLook
        } else {
            previewOutdated = true
        }
        if !request.value.settings.isHDREditing {
            updatingMetadata = true
            settings.resolveWhiteBalance(result.asShotWhiteBalance)
            settings.resolveRawNoiseReductionSupport(result.supportsRawNoiseReduction)
            updatingMetadata = false
        }
        if pendingImportEvent {
            pendingImportEvent = false
            onUsage(.photoImported)
        }
        statusState = (request.value.pass == .interactive || isProgressivePreview)
            ? .interactive(result.pixelWidth, result.pixelHeight)
            : .preview(result.pixelWidth, result.pixelHeight, original: result.isFullResolution)
    }

    private func finish(_ request: RenderRequest<RenderWork>, neutral: RenderedImage?, result: RenderedImage?, failure: Error?, originalSourceSize: CGSize? = nil, probedCameraHDR: HDRSourceInfo?? = nil) {
        workerActive = false
        if failure == nil, (result != nil || neutral != nil) {
            acceptedOriginalSource = request.value.source
            if let neutral, let result {
                exactPreviewCache.store(neutral: neutral, result: result, for: request.value)
            }
        }
        if let probedCameraHDR, request.value.file.standardizedFileURL == file?.standardizedFileURL {
            probedCameraRAWCache = (request.value.source, request.value.settings.processing.core, probedCameraHDR)
            rawHDRSource = probedCameraHDR
        }
        let completion = scheduler.finish(request)
        let sameFile = request.value.file.standardizedFileURL == file?.standardizedFileURL
        switch completion {
        case .publishInteractive, .publishExact:
            if sameFile, request.value.source != file.map({ referenceSource($0) }) {
                clearReferenceView(evictCache: true)
                if scheduler.latest?.id == request.id {
                    previewOutdated = true; error = L10n.text("预览未更新")
                }
                break
            }
            let degradedLook = activeAgentPreviewSettings == nil && (missingFilm || missingMasterRecipe)
            guard sameFile, request.value.draftEpoch == geometryDraftEpoch,
                  (!degradedLook || request.value.lut == nil) else { break }
            if completion == .publishInteractive && request.value.edge != renderPreviewLongEdge { break }
            if let failure {
                if completion == .publishExact || scheduler.latest?.id == request.id {
                    clearOpeningPreview()
                    var failContext: [String: String] = ["hdr": String(request.value.settings.isHDREditing)]
                    if let ext = ErrorDiagnostics.fileNameExtension(request.value.file) { failContext["extension"] = ext }
                    DiagnosticCenter.appErrorDiagnostics.record(
                        failure as NSError,
                        operation: .preview,
                        stage: "renderPreview",
                        context: failContext
                    )
                    self.previewOutdated = true
                    self.error = failure.localizedDescription
                    self.handleAIFailure(failure)
                    if self.committedEdit?.state == self.editState(settings: request.value.settings) {
                        self.invalidateEditedThumbnail(for: request.value.file)
                    }
                }
            } else if let neutral, let result {
                clearOpeningPreview()
                let previousCanvas = geometryCanvasSize
                if !request.value.editingGeometry, pendingGeometryPresentation != nil { pendingGeometryPresentation = nil }
                self.neutral = neutral
                var publishedResult = result
                if publishedResult.lensInfo == nil, completion == .publishInteractive, !request.value.source.raster,
                   let prevLens = self.result?.lensInfo { publishedResult.lensInfo = prevLens }
                self.result = publishedResult
                self.publishedResultTileRenderID = completion == .publishExact ? request.value.tileRenderID : nil
                if completion == .publishInteractive && (!detailTiles.isEmpty || detailLoading) { clearDetailTiles() }
                if let originalSourceSize {
                    if self.sourceNativeSize != originalSourceSize { self.sourceNativeSize = originalSourceSize }
                } else if request.value.settings.geometrySettings.isIdentity {
                    let nextSize = CGSize(
                        width: CGFloat(result.nativeWidth ?? result.pixelWidth),
                        height: CGFloat(result.nativeHeight ?? result.pixelHeight)
                    )
                    if self.sourceNativeSize != nextSize { self.sourceNativeSize = nextSize }
                }
                if request.value.settings.isHDREditing { self.error = request.value.settings.hdr?.missingResourceMessage }
                if completion == .publishExact { previewOutdated = degradedLook }
                if request.value.settings.activeAIDenoise && !self.aiState.isRunning {
                    self.aiState = .ready
                    self.aiIdentity = try? AIWorkIdentity(request.value.file, settings: request.value.settings)
                }
                if let draft = geometryDraft,
                   request.value.settings.geometrySettings == draft.previewGeometry,
                   request.value.settings.lensSettings == draft.lens {
                    if previousCanvas != geometryCanvasSize, let ratio = cropAspectRatio {
                        let rect = CropInteraction.dragging(CropInteraction.rect(from: draft.geometry), handle: .bottomRight,
                            translation: .zero, canvasSize: geometryCanvasSize, ratio: ratio)
                        updateGeometryDraft { $0 = CropInteraction.applying(rect: rect, to: $0) }
                    }
                    geometryDraftPreviewReady = true
                }
                if pendingImportEvent {
                    pendingImportEvent = false
                    onUsage(.photoImported)
                }
                if pendingSDRFallbackNotice {
                    pendingSDRFallbackNotice = false
                    saveStatusKey = "此照片的 HDR 需 macOS 15 才能编辑，已按 SDR 打开。"
                    clearSaveStatusLater()
                }
                let nextSupportsDetail = request.value.source.raster ? false : result.supportsRawDetail
                if rawSourceSupportsDetail != nextSupportsDetail { rawSourceSupportsDetail = nextSupportsDetail }
                let nextCSReport = request.value.source.raster ? nil : result.captureSharpeningReport
                if captureSharpeningReport != nextCSReport { captureSharpeningReport = nextCSReport }
                if !request.value.settings.isHDREditing {
                    updatingMetadata = true
                    settings.resolveWhiteBalance(result.asShotWhiteBalance)
                    settings.resolveRawNoiseReductionSupport(result.supportsRawNoiseReduction)
                    updatingMetadata = false
                }
                hslAcceptedRequest = request
                hslAcceptedSettings = settings
                shareCompletedEditPreview()
                refreshScopesIfNeeded()
                if completion == .publishInteractive {
                    statusState = .interactive(result.pixelWidth, result.pixelHeight)
                } else {
                    DiagnosticCenter.recordBreadcrumb(
                        category: "preview",
                        stage: "exactPreviewRendered",
                        message: "Exact preview rendered",
                        context: [
                            "width": String(result.pixelWidth),
                            "height": String(result.pixelHeight),
                            "fullResolution": String(result.isFullResolution),
                            "hdr": String(request.value.settings.isHDREditing),
                        ].merging(result.x3fNotice.isEmpty ? [:] : ["x3fNotice": result.x3fNotice]) { value, _ in value }
                    )
                    statusState = .preview(result.pixelWidth, result.pixelHeight, original: result.isFullResolution)
                    scheduleDetailTilesIfNeeded()
                    if maskOverlayEnabled && maskOverlayImage == nil {
                        refreshMaskOverlayIfNeeded()
                    }
                }
            }
        case .discard, .ignored:
            break
        }
        launchNextRender()
        if pendingMaskOverlayRefresh && !workerActive && !scheduler.isBusy && !immediateRenderScheduled {
            pendingMaskOverlayRefresh = false
            refreshMaskOverlayIfNeeded()
        }
        refreshBusy()
        startProcessingMigrationIfNeeded()
        if !workerActive && masterRecipePreviewPanelVisible {
            pumpNextMasterRecipePreview()
        }
        if !workerActive && !scheduler.isBusy {
            scheduleAdjacentPrefetchIfIdle()
        }
    }

    /// 屏幕上的完整画面属于当前调整时，直接交给缩略图，省掉一次渲染。
    /// 缩略图只认已经写进磁盘的记录，所以要等保存完成；只改了不起作用的蒙版时不会再有新画面，由保存完成时补交。
    func shareCompletedEditPreview() {
        guard !hasPendingEditCommits, !previewOutdated, publishedResultTileRenderID == photoRevision,
              let result, let shown = hslAcceptedRequest?.value, !shown.editingGeometry,
              let committedEdit, isRecordModified(committedEdit), committedEdit.state == editState(settings: shown.settings),
              shown.lut == nil || shown.previewScope?.look == shown.lut.flatMap({ try? OriginalFileIdentity($0) }) else { return }
        completedEditPreview = .init(record: committedEdit, image: result.image)
    }

    func refreshBusy() {
        busy = workerActive || scheduler.isBusy || viewportResizeWork != nil
        updateRenderProgress()
        resumeHSLTargetKeys()
        resumeCurveTargetKeys()
    }

    var currentMasterRecipePreviewKey: MasterRecipePreviewKey? {
        guard let file else { return nil }
        return MasterRecipePreviewPlan.makeKey(
            sourceID: "\(file.standardizedFileURL.path)#\(sourceRevision.uuidString)",
            settings: geometryPreviewSettings,
            isRaw: !RenderEngine.isRasterInput(file)
        )
    }

    func liveMasterRecipePreview(for recipeID: String) -> NSImage? {
        // Read `masterRecipePreviews` first so SwiftUI `@Observable` always subscribes to
        // `\SettingsState.masterRecipePreviews` even on initial mount when `cache.key` is `nil`.
        guard let live = masterRecipePreviews[recipeID],
              masterRecipePreviewCache.key == currentMasterRecipePreviewKey else {
            return nil
        }
        return live
    }

    func setMasterRecipePreviewPanelVisible(_ visible: Bool) {
        masterRecipePreviewPanelVisible = visible
        if visible {
            scheduleMasterRecipePreviews(immediate: true)
        } else {
            masterRecipePreviewDebounce?.cancel()
            masterRecipePreviewDebounce = nil
            masterRecipePreviewQueue.removeAll()
            masterRecipePreviewCache.cancelInFlight()
        }
    }

    func clearMasterRecipePreviews() {
        masterRecipePreviewDebounce?.cancel()
        masterRecipePreviewDebounce = nil
        masterRecipePreviewQueue.removeAll()
        masterRecipePreviewBatchKey = nil
        masterRecipePreviewBatchGeneration = 0
        masterRecipePreviewCache.clear()
        if !settingsState.masterRecipePreviews.isEmpty {
            settingsState.masterRecipePreviews = [:]
        }
    }

    func scheduleMasterRecipePreviews(immediate: Bool = false) {
        masterRecipePreviewDebounce?.cancel()
        masterRecipePreviewDebounce = nil
        guard let key = currentMasterRecipePreviewKey else {
            clearMasterRecipePreviews()
            return
        }
        guard masterRecipePreviewPanelVisible else {
            if masterRecipePreviewCache.key != key {
                clearMasterRecipePreviews()
            }
            return
        }
        guard let batch = masterRecipePreviewCache.prepare(for: key) else {
            if settingsState.masterRecipePreviews.count != masterRecipePreviewCache.images.count {
                settingsState.masterRecipePreviews = masterRecipePreviewCache.images
            }
            return
        }
        if settingsState.masterRecipePreviews.count != masterRecipePreviewCache.images.count {
            settingsState.masterRecipePreviews = masterRecipePreviewCache.images
        }
        masterRecipePreviewBatchKey = key
        masterRecipePreviewBatchGeneration = batch.generation
        masterRecipePreviewQueue = batch.pending
        if immediate {
            pumpNextMasterRecipePreview()
            return
        }
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.masterRecipePreviewDebounce = nil
            self.pumpNextMasterRecipePreview()
        }
        masterRecipePreviewDebounce = work
        DispatchQueue.main.asyncAfter(
            deadline: .now() + .milliseconds(MasterRecipePreviewPlan.refreshDebounceMilliseconds),
            execute: work
        )
    }

    func pumpNextMasterRecipePreview() {
        guard masterRecipePreviewPanelVisible,
              !masterRecipePreviewRunning,
              !workerActive,
              !scheduler.isBusy,
              !scheduler.interacting,
              let file,
              let key = masterRecipePreviewBatchKey,
              key == currentMasterRecipePreviewKey,
              masterRecipePreviewCache.generation == masterRecipePreviewBatchGeneration,
              !masterRecipePreviewQueue.isEmpty else { return }
        let recipe = masterRecipePreviewQueue.removeFirst()
        let generation = masterRecipePreviewBatchGeneration
        let preview = MasterRecipePreviewPlan.previewSettings(from: geometryPreviewSettings, recipe: recipe, isRaw: !RenderEngine.isRasterInput(file))
        let lut = recipe.lutURL()
        let edge = MasterRecipePreviewPlan.thumbnailLongEdge
        masterRecipePreviewRunning = true
        queue.async { [weak self] in
            guard let self else { return }
            var rendered: NSImage?
            do {
                let activeEngine = try self.ensureEngine(forceRecreate: false)
                if let frame = try activeEngine.render(
                    file, settings: preview, lut: lut, edge: edge, interactive: true,
                    viewportPreview: true, includeStatistics: false, includeClipping: false) {
                    rendered = NSImage(cgImage: frame.image, size: NSSize(width: frame.pixelWidth, height: frame.pixelHeight))
                }
            } catch {
                if !Self.isCancellationError(error) {
                    var failContext: [String: String] = ["recipe": recipe.id]
                    if let ext = ErrorDiagnostics.fileNameExtension(file) { failContext["extension"] = ext }
                    DiagnosticCenter.appErrorDiagnostics.record(
                        error as NSError, operation: .preview, stage: "renderMasterRecipePreview", context: failContext)
                }
            }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.masterRecipePreviewRunning = false
                if let rendered,
                   self.masterRecipePreviewCache.accept(rendered, for: recipe.id, generation: generation, key: key) {
                    self.settingsState.masterRecipePreviews = self.masterRecipePreviewCache.images
                }
                self.pumpNextMasterRecipePreview()
            }
        }
    }
}

final class MacViewportTileEngine {
    private let lock = NSLock()
    private let queue = DispatchQueue(label: "rawlab.mac.viewport.tiles", qos: .userInitiated)
    private let cache = ViewportTileCache(byteBudget: 112 * 1024 * 1024, maxCount: 36)
    private var tileEngine: RenderEngine?
    private var generation: UInt64 = 0
    private var desiredGPUMode: sony2fuji_gpu_mode = MacGPUModePreference.current().coreMode

    var cachedBytes: Int { lock.withLock { cache.totalBytes } }
    var cachedTileCount: Int { lock.withLock { cache.tiles.count } }

    func setGPUMode(_ mode: sony2fuji_gpu_mode) {
        let changed = lock.withLock { () -> Bool in
            guard desiredGPUMode != mode else { return false }
            desiredGPUMode = mode
            generation &+= 1
            _ = cache.resetIfFrameChanged(nil)
            return true
        }
        guard changed else { return }
        queue.async { [weak self] in
            guard let self else { return }
            self.tileEngine?.releaseSurfaceCaches()
            self.tileEngine = nil
        }
    }

    func reset(forNewSource: Bool) {
        lock.withLock {
            generation &+= 1
            _ = cache.resetIfFrameChanged(nil)
        }
        if forNewSource {
            queue.async { [weak self] in
                guard let self else { return }
                self.tileEngine?.releaseSurfaceCaches()
                self.tileEngine = nil
            }
        }
    }

    func request(
        file: URL,
        settings: Adjustments,
        lut: URL?,
        nativeSize: CGSize,
        request: PhotoDetailRequest,
        renderID: UUID,
        completion: @escaping ([PhotoDetailOverlay], Bool) -> Void
    ) {
        let specs = ViewportNative.pyramidTiles(
            visibleRect: request.overscanRect,
            fullNativeSize: nativeSize,
            zoomScale: request.zoomScale,
            baseScale: request.baseScale,
            tileSize: ViewportNative.defaultTileSize,
            overscanRing: 0
        )
        guard !specs.isEmpty else {
            if Thread.isMainThread { completion([], false) }
            else { DispatchQueue.main.async { completion([], false) } }
            return
        }

        let (expectedGen, cachedOverlays, missingSpecs): (UInt64, [PhotoDetailOverlay], [PhotoDetailTileSpec]) = lock.withLock {
            generation &+= 1
            let gen = generation
            _ = cache.resetIfFrameChanged(renderID)
            var hits: [PhotoDetailOverlay] = []
            var missing: [PhotoDetailTileSpec] = []
            var hitKeys: [PhotoDetailTileKey] = []
            for spec in specs {
                if let overlay = cache.tiles[spec.key] {
                    hits.append(overlay)
                    hitKeys.append(spec.key)
                } else {
                    missing.append(spec)
                }
            }
            cache.touch(hitKeys)
            return (gen, hits, missing)
        }

        if missingSpecs.isEmpty {
            if Thread.isMainThread { completion(cachedOverlays, false) }
            else { DispatchQueue.main.async { completion(cachedOverlays, false) } }
            return
        }

        if Thread.isMainThread { completion(cachedOverlays, true) }
        else { DispatchQueue.main.async { completion(cachedOverlays, true) } }
        let keepKeys = Set(specs.map(\.key))
        queue.async { [weak self] in
            guard let self else { return }
            var currentOverlays = cachedOverlays
            for spec in missingSpecs {
                let stillValid = self.lock.withLock { self.generation == expectedGen }
                guard stillValid else { return }
                do {
                    let activeTileEngine: RenderEngine
                    let targetGPUMode = self.lock.withLock { self.desiredGPUMode }
                    if let existing = self.tileEngine,
                       existing.currentAIModelDirectory == RenderEngine.resolvedAIModelDirectory,
                       existing.currentGPUMode == targetGPUMode {
                        activeTileEngine = existing
                    } else {
                        let created = try RenderEngine(gpuMode: targetGPUMode)
                        self.tileEngine = created
                        activeTileEngine = created
                    }
                    let rendered = try activeTileEngine.renderViewportTile(
                        file,
                        settings: settings,
                        lut: lut,
                        normalizedRect: spec.normalizedRect,
                        maxOutputLongEdge: spec.maxOutputLongEdge
                    )
                    let stillCurrent = self.lock.withLock { self.generation == expectedGen }
                    guard stillCurrent else { return }
                    let overlay = PhotoDetailOverlay(
                        cgImage: rendered.image,
                        beforeCGImage: nil,
                        hdr: nil,
                        beforeHDR: nil,
                        normalizedRect: rendered.normalizedRect,
                        pixelSize: CGSize(width: rendered.image.width, height: rendered.image.height),
                        fullNativeSize: rendered.fullNativeSize,
                        renderID: renderID,
                        tileKey: spec.key
                    )
                    self.lock.withLock {
                        _ = self.cache.store(overlay, keepKeys: keepKeys)
                    }
                    currentOverlays.removeAll { $0.tileKey == spec.key }
                    currentOverlays.append(overlay)
                } catch {
                    continue
                }
            }
            let finishedCurrent = self.lock.withLock { self.generation == expectedGen }
            guard finishedCurrent else { return }
            DispatchQueue.main.async { completion(currentOverlays, false) }
        }
    }
}

extension EditorModel {
    var detailTileRenderID: UUID {
        activeAgentPreviewSettings != nil ? agentController.previewOverrideRevision : photoRevision
    }

    func clearDetailTiles(evictCache: Bool = false, releaseEngine: Bool = false) {
        if evictCache || releaseEngine {
            viewportTileEngine.reset(forNewSource: releaseEngine)
        }
        detailTiles = []
        detailLoading = false
        detailScale = 1
    }

    func updateDetailRequest(_ request: PhotoDetailRequest?) {
        activeDetailRequest = request
        guard let request else {
            if !fullResolution {
                clearDetailTiles()
            }
            return
        }
        scheduleDetailTilesIfNeeded(explicitRequest: request)
    }

    func scheduleDetailTilesIfNeeded(explicitRequest: PhotoDetailRequest? = nil) {
        let preview = geometryPreviewSettings
        let tileRenderID = detailTileRenderID
        guard let file,
              let result,
              publishedResultTileRenderID == tileRenderID,
              !preview.isHDREditing,
              geometryDraft == nil,
              !scheduler.interacting else {
            clearDetailTiles()
            return
        }
        let nativeW = CGFloat(result.nativeWidth ?? result.pixelWidth)
        let nativeH = CGFloat(result.nativeHeight ?? result.pixelHeight)
        guard nativeW > 0, nativeH > 0 else {
            clearDetailTiles()
            return
        }
        let effectiveRequest: PhotoDetailRequest
        if let req = explicitRequest ?? activeDetailRequest {
            effectiveRequest = req
        } else if fullResolution, max(Int(nativeW), Int(nativeH)) > max(result.pixelWidth, result.pixelHeight) {
            let nativeLong = max(nativeW, nativeH)
            let baseLong = CGFloat(max(1, max(result.pixelWidth, result.pixelHeight)))
            let baseScale = baseLong / max(1, nativeLong)
            effectiveRequest = PhotoDetailRequest(
                visibleRect: CGRect(x: 0.25, y: 0.25, width: 0.5, height: 0.5),
                overscanRect: CGRect(x: 0.25, y: 0.25, width: 0.5, height: 0.5),
                zoomScale: 1.0,
                baseScale: baseScale,
                maxOutputLongEdge: ViewportNative.defaultTileSize
            )
        } else {
            clearDetailTiles()
            return
        }
        let degradedLook = activeAgentPreviewSettings == nil && (missingFilm || missingMasterRecipe)
        let activeFilm = activeAgentPreviewFilmID.flatMap { resolvedAgentFilm(for: $0) } ?? selectedFilm
        let lut: URL? = degradedLook ? nil : (preview.masterRecipe?.lutURL(forSettingsVersion: preview.recipeSettingsVersion) ?? activeFilm?.url)
        let expectedFile = file.standardizedFileURL
        let expectedEditRev = editRevision
        let expectedDraftRev = geometryDraftRevision
        viewportTileEngine.request(
            file: file,
            settings: preview,
            lut: lut,
            nativeSize: CGSize(width: nativeW, height: nativeH),
            request: effectiveRequest,
            renderID: tileRenderID
        ) { [weak self] overlays, loading in
            guard let self else { return }
            guard self.file?.standardizedFileURL == expectedFile,
                  self.editRevision == expectedEditRev,
                  self.detailTileRenderID == tileRenderID,
                  self.publishedResultTileRenderID == tileRenderID,
                  self.geometryDraftRevision == expectedDraftRev,
                  (self.fullResolution || self.activeDetailRequest != nil) else {
                return
            }
            self.detailTiles = overlays
            self.detailLoading = loading
            self.detailScale = effectiveRequest.zoomScale
        }
    }
}
