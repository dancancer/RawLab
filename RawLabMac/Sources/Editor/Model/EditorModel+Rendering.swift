import RawLabKit
import AppKit
import SwiftUI
import UniformTypeIdentifiers

extension EditorModel {
    func setInteracting(_ value: Bool) {
        guard scheduler.interacting != value else { return }
        if value { beginAdjustmentInteraction() }
        scheduler.setInteracting(value)
        guard file != nil else { refreshBusy(); return }
        if geometryDraft != nil {
            // Focus and crop-only edits reuse the transformed canvas. Transform
            // updates schedule their own exact pass; ending a gesture flushes it.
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
            if maskOverlayEnabled { refreshMaskOverlayIfNeeded() }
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
            // 连续改变布局时沿用当前降噪尺度，停稳后只计算最后一个尺寸。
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
        let interactive = geometryDraft == nil && scheduler.interacting && !forceExact && preview.geometrySettings.isIdentity
        let work = renderWork(file: file, preview: preview,
                              edge: renderPreviewLongEdge,
                              pass: interactive ? .interactive : .exact)
        exactPreviewCache.useScope(work.previewScope)
        _ = submitScheduledRender(work, fileID: file.standardizedFileURL.path, pass: work.pass)
        error = nil
        if interactive || exactPreviewCache.frames(for: work) != nil {
            // 拖动时由串行队列限流。命中精确帧时也可以直接发布。
            if !workerActive { launchNextRender() }
            else { refreshBusy() }
        } else if immediate {
            // 首次打开跳过 150ms 防抖，在当前主线程事务末尾（0ms）立即启动渲染，同时合并同帧同步参数更新。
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
        let degradedLook = activeAgentPreviewSettings == nil && (missingFilm || missingMasterRecipe)
        let activeFilm = activeAgentPreviewFilmID.flatMap { resolvedAgentFilm(for: $0) } ?? selectedFilm
        let effectiveLUT: URL? = degradedLook ? nil : (preview.masterRecipe?.lutURL(forSettingsVersion: preview.recipeSettingsVersion) ?? activeFilm?.url)
        let source = verifiedSource ?? referenceSource(file)
        let lookIdentity = effectiveLUT.flatMap { try? OriginalFileIdentity($0) }
        // AI 降噪仍需由原生层校验模型和磁盘缓存；外观缺失降级预览与助手零写入预览不写入精确帧缓存。
        let scope: MacExactPreviewCache.Scope? = activeAgentPreviewSettings == nil && !degradedLook && geometryDraft == nil && !scheduler.interacting && !preview.activeAIDenoise &&
            (!preview.isHDREditing || preview.hdr?.missingResourceMessage == nil) &&
            source.modified != nil && source.size != nil && (effectiveLUT == nil || lookIdentity != nil)
            ? .init(source: source, editRevision: editRevision, look: lookIdentity) : nil
        return RenderWork(file: file, settings: preview, source: source, lut: effectiveLUT,
                          edge: edge, pass: pass,
                          draftEpoch: geometryDraftEpoch, editingGeometry: geometryDraft != nil,
                          previewScope: scope, includeClipping: clippingOverlayEnabled)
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
                let sourceReplaced: Bool
                if let previous = self.originalCache?.key.source,
                   previous.url == work.source.url, previous != work.source {
                    // The core RAW cache omits inode. A same-path replacement must
                    // cross a client session boundary even when size/mtime agree.
                    sourceReplaced = true
                } else {
                    sourceReplaced = false
                }
                if sourceReplaced {
                    DispatchQueue.main.async { [weak self] in
                        self?.clearReferenceView(evictCache: true)
                    }
                }
                let activeEngine = try self.ensureEngine(forceRecreate: sourceReplaced)
                if work.settings.isHDREditing {
                    self.originalCache = nil
                    let neutralSettings = work.settings.neutralGeometrySettings
                    let neutralEdge = work.edge ?? 2000
                    let key = MacNeutralReferenceKey(source: work.source, settings: neutralSettings, edge: neutralEdge)
                    let neutral: RenderedImage?
                    if let cached = self.geometryReferenceCache, cached.key == key, cached.frame.hdr != nil {
                        neutral = cached.frame
                    } else {
                        neutral = try activeEngine.render(work.file, settings: neutralSettings, lut: nil, edge: neutralEdge)
                        self.geometryReferenceCache = neutral.map { (key, $0) }
                    }
                    var preview = work.settings
                    preview.hdr = work.settings.hdr?.previewSettings()
                    let result=try activeEngine.render(work.file,settings:preview,lut:nil,edge:work.edge,
                        interactive:work.pass == .interactive)
                    if needsCameraHDRProbe { cameraHDRGroup.wait() }
                    let hdrProbe: HDRSourceInfo?? = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                    DispatchQueue.main.async { self.finish(request,neutral:neutral,result:result,failure:nil,probedCameraHDR:hdrProbe) }
                    return
                }
                // nil edge requests the immutable baseline; Q8 caps its long edge (never enlarges).
                let originalKey = MacNeutralReferenceKey(source: work.source, settings: work.settings.neutralSettings, edge: nil)
                let needOriginal = self.originalCache?.key != originalKey || self.originalCache?.frame.histogram.count != 3
                // Q8：SDR 参考帧是与面板尺寸无关的固定封顶基准（edge: nil + 长边上限），
                // 缓存键必须同样用 edge: nil——渲染、键与 canServe 判定三者对齐；
                // 否则面板尺寸每变一次都会重渲染同一张封顶基准并清空核内 RAW 缓存。
                let key = MacNeutralReferenceKey(source: work.source, settings: work.settings, edge: nil)
                let result: RenderedImage?
                let neutral: RenderedImage?
                let origSize: CGSize?
                let resolvedCameraHDR: HDRSourceInfo??
                if needOriginal && !work.editingGeometry {
                    // 打开新图时先渲染并立即发布当前可见预览 result，不等 4096px original/neutral 阻塞首帧；
                    // 若期间已有更新请求（例如快速切图或拖动滑杆），直接跳过不再需要的 4096px 参考帧渲染。
                    result = try activeEngine.render(work.file, settings: work.settings, lut: work.lut,
                                                     edge: work.edge, output: nil,
                                                     interactive: work.pass == .interactive,
                                                     viewportPreview: work.edge != nil,
                                                     includeClipping: work.includeClipping)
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
                    self.originalCache = nil
                    self.geometryReferenceCache = nil
                    if let original = try activeEngine.render(work.file, settings: work.settings.neutralSettings, lut: nil, edge: nil,
                                                              referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
                                                              includeClipping: false) {
                        self.originalCache = (originalKey, original)
                    }
                    if key.usesOriginal {
                        neutral = self.originalCache?.frame
                    } else if self.isRenderRequestSuperseded(request.id, invalidationEpoch: invalidationEpoch) {
                        DispatchQueue.main.async {
                            self.finish(request, neutral: nil, result: nil, failure: nil, probedCameraHDR: earlyCameraHDR)
                        }
                        return
                    } else {
                        neutral = try activeEngine.render(work.file, settings: work.settings.neutralGeometrySettings,
                                                          lut: nil, edge: nil,
                                                          referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
                                                          includeClipping: false)
                        if let neutral { self.geometryReferenceCache = (key, neutral) }
                    }
                    origSize = self.originalCache.map {
                        CGSize(width: CGFloat($0.frame.nativeWidth ?? $0.frame.pixelWidth),
                               height: CGFloat($0.frame.nativeHeight ?? $0.frame.pixelHeight))
                    }
                    resolvedCameraHDR = earlyCameraHDR
                } else {
                    if needOriginal {
                        self.originalCache = nil
                        self.geometryReferenceCache = nil
                        if let original = try activeEngine.render(work.file, settings: work.settings.neutralSettings, lut: nil, edge: nil,
                                                                  referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
                                                                  includeClipping: false) {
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
                        neutral = try activeEngine.render(work.file, settings: work.settings.neutralGeometrySettings,
                                                          lut: nil, edge: nil,
                                                          referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
                                                          includeClipping: false)
                        if let neutral { self.geometryReferenceCache = (key, neutral) }
                    }
                    result = try activeEngine.render(work.file, settings: work.settings, lut: work.lut,
                                                     edge: work.edge, output: nil,
                                                     interactive: work.pass == .interactive,
                                                     viewportPreview: work.edge != nil,
                                                     includeClipping: work.includeClipping)
                    origSize = self.originalCache.map {
                        CGSize(width: CGFloat($0.frame.nativeWidth ?? $0.frame.pixelWidth),
                               height: CGFloat($0.frame.nativeHeight ?? $0.frame.pixelHeight))
                    }
                    if needsCameraHDRProbe { cameraHDRGroup.wait() }
                    resolvedCameraHDR = needsCameraHDRProbe ? .some(probedCameraHDR.info) : nil
                }
                DispatchQueue.main.async {
                    self.finish(request, neutral: neutral, result: result, failure: nil,
                                originalSourceSize: origSize, probedCameraHDR: resolvedCameraHDR)
                }
            } catch {
                DispatchQueue.main.async {
                    self.finish(request, neutral: nil, result: nil, failure: error)
                }
            }
        }
        refreshBusy()
    }

    private func publishEarlyResult(_ request: RenderRequest<RenderWork>, result: RenderedImage, probedCameraHDR: HDRSourceInfo??) {
        let sameFile = request.value.file.standardizedFileURL == file?.standardizedFileURL
        if let probedCameraHDR, sameFile {
            probedCameraRAWCache = (request.value.source, request.value.settings.processing.core, probedCameraHDR)
            rawHDRSource = probedCameraHDR
        }
        guard workerActive, scheduler.latest?.id == request.id, sameFile,
              request.value.source == file.map({ referenceSource($0) }) else { return }
        let degradedLook = missingFilm || missingMasterRecipe
        guard request.value.draftEpoch == geometryDraftEpoch,
              (!degradedLook || request.value.lut == nil) else { return }
        if request.value.pass == .interactive && request.value.edge != renderPreviewLongEdge { return }
        clearOpeningPreview()
        if !request.value.editingGeometry { pendingGeometryPresentation = nil }
        self.result = result
        if request.value.settings.geometrySettings.isIdentity {
            self.sourceNativeSize = CGSize(
                width: CGFloat(result.nativeWidth ?? result.pixelWidth),
                height: CGFloat(result.nativeHeight ?? result.pixelHeight)
            )
        }
        rawSourceSupportsDetail = request.value.source.raster ? false : result.supportsRawDetail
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
        statusState = request.value.pass == .interactive
            ? .interactive(result.pixelWidth, result.pixelHeight)
            : .preview(result.pixelWidth, result.pixelHeight, original: result.isFullResolution)
    }

    private func finish(_ request: RenderRequest<RenderWork>, neutral: RenderedImage?, result: RenderedImage?, failure: Error?, originalSourceSize: CGSize? = nil, probedCameraHDR: HDRSourceInfo?? = nil) {
        workerActive = false
        if failure == nil {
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
            let degradedLook = missingFilm || missingMasterRecipe
            guard sameFile, request.value.draftEpoch == geometryDraftEpoch,
                  (!degradedLook || request.value.lut == nil) else { break }
            // 拖动仍可显示较早参数，但窗口尺寸变化后不能发布旧尺寸。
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
                if !request.value.editingGeometry { pendingGeometryPresentation = nil }
                self.neutral = neutral
                self.result = result
                if let originalSourceSize {
                    self.sourceNativeSize = originalSourceSize
                } else if request.value.settings.geometrySettings.isIdentity {
                    self.sourceNativeSize = CGSize(
                        width: CGFloat(result.nativeWidth ?? result.pixelWidth),
                        height: CGFloat(result.nativeHeight ?? result.pixelHeight)
                    )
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
                    // A new orientation/perspective/lens canvas can change its
                    // physical aspect. Keep the user's chosen ratio in that canvas.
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
                rawSourceSupportsDetail = request.value.source.raster ? false : result.supportsRawDetail
                if !request.value.settings.isHDREditing {
                    updatingMetadata = true
                    settings.resolveWhiteBalance(result.asShotWhiteBalance)
                    settings.resolveRawNoiseReductionSupport(result.supportsRawNoiseReduction)
                    updatingMetadata = false
                }
                if completion == .publishExact, !request.value.editingGeometry,
                   !degradedLook,
                   let committedEdit, isRecordModified(committedEdit),
                   committedEdit.state == editState(settings: request.value.settings),
                   request.value.lut == nil || request.value.previewScope?.look == request.value.lut.flatMap({ try? OriginalFileIdentity($0) }) {
                    completedEditPreview = (committedEdit, result.image)
                }
                hslAcceptedRequest = request
                hslAcceptedSettings = settings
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
                        ]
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
        refreshBusy()
        startProcessingMigrationIfNeeded()
        if !workerActive && masterRecipePreviewPanelVisible {
            pumpNextMasterRecipePreview()
        }
    }

    func refreshBusy() {
        busy = workerActive || scheduler.isBusy || viewportResizeWork != nil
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
        let preview = MasterRecipePreviewPlan.previewSettings(from: geometryPreviewSettings, recipe: recipe)
        let lut = recipe.lutURL()
        let edge = MasterRecipePreviewPlan.thumbnailLongEdge
        masterRecipePreviewRunning = true
        queue.async { [weak self] in
            guard let self else { return }
            let rendered: NSImage? = (try? self.ensureEngine(forceRecreate: false)).flatMap { activeEngine in
                guard let frame = try? activeEngine.render(
                    file,
                    settings: preview,
                    lut: lut,
                    edge: edge,
                    interactive: true,
                    viewportPreview: true,
                    includeStatistics: false,
                    includeClipping: false
                ) else { return nil }
                return NSImage(cgImage: frame.image, size: NSSize(width: frame.pixelWidth, height: frame.pixelHeight))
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

struct MacExactPreviewCache {
    struct Scope: Equatable {
        let source: MacReferenceSource
        let editRevision: UUID
        let look: OriginalFileIdentity?
    }

    private var scope: Scope?
    private var entries: [(edge: Int?, neutral: RenderedImage, result: RenderedImage, bytes: Int)] = []
    private static let budget = 512 * 1024 * 1024

    mutating func useScope(_ scope: Scope?) {
        guard self.scope != scope else { return }
        self.scope = scope
        entries.removeAll()
    }

    func frames(for work: EditorModel.RenderWork) -> (neutral: RenderedImage, result: RenderedImage)? {
        guard work.pass == .exact, scope != nil, work.previewScope == scope,
              let entry = entries.first(where: { $0.edge == work.edge }) else { return nil }
        if work.includeClipping && entry.result.clipping == nil { return nil }
        return (entry.neutral, entry.result)
    }

    mutating func store(neutral: RenderedImage, result: RenderedImage, for work: EditorModel.RenderWork) {
        guard work.pass == .exact, scope != nil, work.previewScope == scope,
              (result.hdr != nil || result.histogram.count == 3),
              (neutral.hdr != nil || neutral.histogram.count == 3) else { return }
        // Q8：SDR 对照帧已按长边上限封顶，按封顶后的实际尺寸计入预算；条目本身只记
        // 结果帧字节，共享的基准帧由 totalBytes 按图像对象身份去重后计费一次，
        // 避免同一张基准在多个档位条目里被乘算（Should#3）。
        entries.removeAll { $0.edge == work.edge }
        entries.append((work.edge, neutral, result, Self.bytes(result)))
        while entries.count > 3 || totalBytes > Self.budget { entries.removeFirst() }
    }

    /// 预算核算视角：结果帧合计 + 每张不同的共享基准帧计费一次（含封顶后的参考帧尺寸）。
    var totalBytes: Int {
        var countedNeutrals = Set<ObjectIdentifier>()
        return entries.reduce(0) { $0 + $1.bytes }
            + entries.reduce(into: 0) { total, entry in
                if countedNeutrals.insert(ObjectIdentifier(entry.neutral.storageIdentity)).inserted {
                    total += Self.bytes(entry.neutral)
                }
            }
    }

    static func bytes(_ frame: RenderedImage) -> Int {
        let mask = frame.clipping.map { $0.bytesPerRow * $0.height } ?? 0
        return frame.estimatedByteCount + mask + (frame.hdr?.image.byteCount ?? 0)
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
            // Keep `tileEngine` strictly confined to the serial tile queue so
            // `releaseSurfaceCaches()` cannot mutate dictionaries during an in-flight tile render.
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
    func clearDetailTiles(evictCache: Bool = false) {
        if evictCache {
            viewportTileEngine.reset(forNewSource: false)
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
        guard let file,
              let result,
              !settings.isHDREditing,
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
        let lut: URL? = (missingFilm || missingMasterRecipe) ? nil : (settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url)
        let expectedFile = file.standardizedFileURL
        let expectedEditRev = editRevision
        let expectedDraftRev = geometryDraftRevision
        viewportTileEngine.request(
            file: file,
            settings: settings,
            lut: lut,
            nativeSize: CGSize(width: nativeW, height: nativeH),
            request: effectiveRequest,
            renderID: editRevision
        ) { [weak self] overlays, loading in
            guard let self else { return }
            guard self.file?.standardizedFileURL == expectedFile,
                  self.editRevision == expectedEditRev,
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
