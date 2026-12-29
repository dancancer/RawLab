import RawLabKit
import RawLabNativeTypes
import Foundation
import ImageIO
import UIKit

enum ImageSourceKind {
    case raw
    case raster
}

enum EditorError: LocalizedError {
    case noImageLoaded
    case renderFailed
    case sampleNotFound

    var errorDescription: String? {
        switch self {
        case .noImageLoaded:
            return L10n.text("No image loaded.")
        case .renderFailed:
            return L10n.text("Image render failed.")
        case .sampleNotFound:
            return L10n.text("Sample RAW not found.")
        }
    }
}

extension RawEditorViewModel {
    struct RawPreviewBase {
        let buffer: Sony2FujiProcessor.Buffer
        let previewBuffer: Sony2FujiProcessor.Buffer
        let basePreviewImage: UIImage?
        let baseHistogram: Sony2FujiProcessor.RGBHistogram?
        let lutID: String?
        let lutApplied: Bool
        let orientation: CGImagePropertyOrientation?
        let rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance?
        let supportsRawDetail: Bool
        let captureSharpeningReport: CaptureSharpeningReport?
        let lensInfo: LensInfo?
    }

    struct RasterPreviewBase {
        let buffer: Sony2FujiProcessor.Buffer
        let previewBuffer: Sony2FujiProcessor.Buffer
        let basePreviewImage: UIImage?
        let baseHistogram: Sony2FujiProcessor.RGBHistogram?
        let orientation: CGImagePropertyOrientation?
    }

    static func shouldUseProgressiveRawOpen(
        sourceKind: ImageSourceKind,
        isX3f: Bool,
        settings: RawSettings
    ) -> Bool {
        sourceKind == .raw &&
        !isX3f &&
        !settings.isHDREditing &&
        settings.geometrySettings.isIdentity
    }

    func buildRawPreviewBase(url: URL, geometry: GeometrySettings = GeometrySettings(),
                             processing: ProcessingIdentity = .current, rawDetail: Bool = true,
                             captureSharpening: CaptureSharpeningSettings? = nil, x3fMode: X3fMode = .normal,
                             inputProfile: CameraInputProfileSettings? = nil,
                             exposureMode: RawExposureMode = RawSettings.default.exposureMode,
                             lens: LensCorrectionSettings = LensCorrectionSettings(),
                             waveletDenoise: WaveletDenoiseSettings = WaveletDenoiseSettings(),
                             cancelled: () -> Bool = { false }) throws -> RawPreviewBase {
        var neutral = RawSettings.default
        neutral.processing = processing
        neutral.captureSharpening = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
        neutral.waveletNoiseReduction = waveletDenoise
        neutral.x3fMode = x3fMode
        neutral.inputProfile = inputProfile
        neutral.exposureMode = exposureMode
        neutral.geometry = geometry
        neutral.lensCorrection = lens
        let comparison = try processor.developOnceMemoryIsBack(url, cancelled: cancelled) { try processor.processRaw(
            url: url,
            settings: neutral,
            previewLongEdge: previewMaxDimension,
            lutURL: nil,
            viewportPreview: true,
            cancelled: cancelled
        ) }
        if cancelled() { throw CancellationError() }
        let basePreviewImage = processor.makeUIImage(from: comparison.buffer, orientation: .up)
        let baseHistogram = processor.computeRGBHistogram(from: comparison.buffer)

        return RawPreviewBase(
            buffer: comparison.buffer,
            previewBuffer: comparison.buffer,
            basePreviewImage: basePreviewImage,
            baseHistogram: baseHistogram,
            lutID: nil,
            lutApplied: false,
            orientation: comparison.orientation,
            rawWhiteBalance: comparison.rawWhiteBalance,
            supportsRawDetail: comparison.supportsRawDetail,
            captureSharpeningReport: comparison.captureSharpeningReport,
            lensInfo: comparison.lensInfo
        )
    }

    func buildRasterPreviewBase(url: URL, geometry: GeometrySettings = GeometrySettings(),
                                processing: ProcessingIdentity = .current, lens: LensCorrectionSettings = LensCorrectionSettings()) throws -> RasterPreviewBase {
        var neutral = RawSettings.default
        neutral.processing = processing
        let rasterBase = try processor.loadRasterBuffer(url: url, applyingOrientation: true,
                                                        previewLongEdge:Int(previewMaxDimension))
        let baseBuffer = try processor.processBuffer(
            buffer: rasterBase.buffer,
            settings: neutral,
            previewLongEdge: previewMaxDimension,
            lutURL: nil
        )
        var previewBuffer = try processor.processBuffer(
            buffer: rasterBase.buffer,
            settings: neutral,
            previewLongEdge: interactivePreviewMaxDimension,
            lutURL: nil
        )
        previewBuffer.sourceLensMetadata = rasterBase.buffer.sourceLensMetadata
        neutral.geometry = geometry
        neutral.lensCorrection = lens
        let comparison = geometry.isIdentity && !lens.isEnabled && !lens.hasDefringeSettings ? baseBuffer : try processor.processBuffer(
            buffer: rasterBase.buffer, settings: neutral, previewLongEdge: previewMaxDimension, lutURL: nil)
        let basePreviewImage = processor.makeUIImage(from: comparison, orientation: .up)
        let baseHistogram = processor.computeRGBHistogram(from: comparison)

        return RasterPreviewBase(
            buffer: rasterBase.buffer,
            previewBuffer: previewBuffer,
            basePreviewImage: basePreviewImage,
            baseHistogram: baseHistogram,
            orientation: rasterBase.orientation
        )
    }
}

extension RawEditorViewModel {
    @discardableResult
    func importImage(
        from source: PhotoImportSource,
        identity: PhotoIdentity? = nil,
        settings: RawSettings = .default,
        x3fModeOverride: X3fMode? = nil,
        retainedInput: PhotoSourceFile? = nil,
        diagnosticContext: [String: String] = [:],
        onImported: (() -> Void)? = nil,
        onSettingsRestored: ((RawSettings) -> Void)? = nil
    ) -> UUID {
        cancelQueuedSettingsSave()
        clearReferenceView(evictCache: true)
        adjustmentInteraction = nil
        adjustmentInteractionRejected = false
        statusMessage = nil
        hdrResourceNotice = hdrResourceNotice.afterUndeliveredFrame
        sdrDegradedLookNoticeKey = nil
        isBusy = true
        let importRevision = UUID()
        if activeImportRevision==nil { importPreviousRevision=sourceRevision }
        activeImportCancellation?.cancel()
        let cancellation = ImportCancellation()
        activeImportCancellation = cancellation
        activeImportRevision = importRevision
        sourceRevision = importRevision
        invalidatePreviewRequests()
        clearDetailState(releaseRaster: true, keepRequest: false)
        renderQueue.async { [weak self] in
            self?.processor.clearHDRSessionCache()
        }
        previewLongEdge = Int(previewMaxDimension)
        requestedPreviewLongEdge = previewLongEdge

        let sourceKind: ImageSourceKind = source.isRaw ? .raw : .raster
        let input = retainedInput ?? sourceFile.flatMap { $0.matches(source.url) ? $0 : nil }
            ?? .externallyManaged(source.url)

        importQueue.async {
            input.withReadAccess { inputURL in
                defer { PhotoImportFile.release(inputURL) }
                let didStart = inputURL.startAccessingSecurityScopedResource()
                defer {
                    if didStart {
                        inputURL.stopAccessingSecurityScopedResource()
                    }
                }

                var failedSource: PhotoSourceFile?
                var importIdentity = identity
                var attemptedX3fMode = X3fMode.legacy
                var stage = "restoreEdits"
                var context = diagnosticContext
                context["sourceKind"] = source.isRaw ? "raw" : "raster"
                do {
                    if cancellation.isCancelled { throw CancellationError() }
                    let resolvedIdentity = identity ?? (try? PhotoIdentity.fallback(for: inputURL))
                    importIdentity = resolvedIdentity
                    let isX3f = source.isRaw && (
                        inputURL.pathExtension.lowercased() == "x3f" ||
                        URL(fileURLWithPath: source.displayName).pathExtension.lowercased() == "x3f"
                    )
                    let openRepair: OpenX3fRepairResult<PhotoEditRecord>? = try resolvedIdentity.flatMap { id in
                        if x3fModeOverride == nil {
                            return try self.editPersistence?.repairLegacyNormalX3fOnOpen(for: id, isX3f: isX3f)
                        }
                        return try self.editPersistence.map { store in
                            OpenX3fRepairResult(record: try store.readState(for: id, isX3f: isX3f), repaired: false)
                        }
                    }
                    if let writeError = openRepair?.writeError {
                        ErrorDiagnostics.log(writeError, operation: .editPersistence, stage: "repairLegacyNormalX3fOnOpen")
                    }
                    let record = openRepair?.record
                    let repairedOnOpen = openRepair?.repaired == true
                    if record?.state == nil, let resolvedIdentity {
                        _ = try self.editPersistence?.unverifiedAssetEdit(for: resolvedIdentity)
                    }
                    if cancellation.isCancelled { throw CancellationError() }
                    let state = record?.state; let openCSDefaults = CaptureSharpeningDefaults.load()
                    var restoredSettings = try state?.settings ?? self.processor.defaultSettings(
                        for: inputURL, isRaw: source.isRaw, x3fModeOverride: x3fModeOverride, captureSharpeningDefaults: openCSDefaults)
                    if let x3fModeOverride { restoredSettings.x3fMode = x3fModeOverride }
                    let openedCSDefault = Self.openedCaptureSharpeningDefault(isRaw: source.isRaw, isX3f: isX3f, hasSavedEdit: state != nil, settings: restoredSettings, defaults: openCSDefaults)
                    let openBaselineCS = Self.resolvedOpenBaselineCaptureSharpening(isRaw: source.isRaw, isX3f: isX3f, savedState: state, openedDefault: openedCSDefault, settings: restoredSettings)
                    let openBaselineWavelet = Self.openedWaveletDenoiseDefault(isRaw: source.isRaw, isX3f: isX3f, hasSavedEdit: state != nil, settings: restoredSettings)
                    attemptedX3fMode = restoredSettings.x3fMode
                    context["restoredEdits"] = String(state != nil)
                    context["mode"] = restoredSettings.isHDREditing ? "hdr" : "sdr"
                    if inputURL.pathExtension.lowercased() == "x3f" { context["x3fMode"] = attemptedX3fMode.rawValue }
                    if cancellation.isCancelled { throw CancellationError() }
                    stage = "cacheSource"
                    let sourceFile = try PhotoSourceFile.copy(inputURL)
                    failedSource = sourceFile
                    if cancellation.isCancelled { throw CancellationError() }
                    try sourceFile.withReadAccess { localURL in
                        stage = "probeHDR"
                        let hdrInfo = sourceKind == .raster
                            ? try HDRSourceInfo.probe(localURL)
                            : try HDRSourceInfo.probeRAW(localURL, processing: restoredSettings.processing.core)
                        if cancellation.isCancelled { throw CancellationError() }
                        let isProRAW = hdrInfo?.isProRAW == true
                        if state != nil, restoredSettings.isHDREditing, let hdrInfo {
                            try hdrInfo.validateEditDecodeVersion(restoredSettings.proRAWDecodeVersion)
                        } else if isProRAW, restoredSettings.isHDREditing {
                            try HDRSourceInfo.validatedProRAWDecodeVersion(restoredSettings.proRAWDecodeVersion)
                        }
                        let cameraHDR = hdrInfo?.isDevelopedRAW == true
                        let rasterHDR = hdrInfo != nil && !cameraHDR
                        if rasterHDR && state == nil { restoredSettings.hdr=HDRSettings() }
                        context["mode"] = restoredSettings.isHDREditing ? "hdr" : "sdr"
                        stage = "renderPreview"
                        let importContext = context.merging(ErrorDiagnostics.fileContext(localURL)) { first, _ in first }
                        DiagnosticCenter.recordBreadcrumb(
                            category: "import",
                            stage: "importPreviewStart",
                            message: "Starting iOS photo preview pipeline",
                            context: importContext
                        )
                        let restoredSettings=restoredSettings
                        let missingLook = !self.isLookAvailable(for: restoredSettings)
                        if let hdr=restoredSettings.hdr,restoredSettings.isHDREditing {
                            let edited=try self.processor.processHDR(url:localURL,settings:hdr.previewSettings(),
                                previewLongEdge:Int(self.previewMaxDimension), processing:restoredSettings.processing,
                                rawDetail:restoredSettings.rawDetail, captureSharpening:restoredSettings.captureSharpening,
                                cancelled:{ cancellation.isCancelled })
                            let hdrCaptureSharpeningReport = self.processor.getCaptureSharpeningReport()
                            if cancellation.isCancelled { throw CancellationError() }
                            let neutral = hdr.neutralGeometrySettings
                            let original=try self.processor.processHDR(url:localURL,settings:neutral,
                                previewLongEdge:Int(self.previewMaxDimension), processing:restoredSettings.processing,
                                rawDetail:openBaselineCS.enabled, captureSharpening:openBaselineCS,
                                cancelled:{ cancellation.isCancelled })
                            if cancellation.isCancelled { throw CancellationError() }
                            let presentation=try HDRPresentation(edited), reference=try HDRPresentation(original)
                            self.resultDelivery {
                                guard self.activeImportRevision==importRevision else { return }
                                self.invalidatePreviewRequests(); self.activeImportRevision=nil; self.importPreviousRevision=nil
                                if self.activeImportCancellation === cancellation { self.activeImportCancellation = nil }
                                self.sourceFile=sourceFile; self.sourceKind=sourceKind; self.sourceIdentity=resolvedIdentity
                                self.sourceDisplayName=source.displayName; self.sourceIsHDR=rasterHDR
                                self.rawHDRSource = cameraHDR ? hdrInfo : nil
                                self.restoredSettings=restoredSettings; self.currentPreviewSettings=restoredSettings; self.pendingSettings=nil
                                self.sourceOrientation = .up; self.draftBuffer=nil; self.draftPreviewBuffer=nil
                                self.hdrPresentation=presentation; self.hdrReference=reference
                                self.previewImage=UIImage(cgImage:presentation.sdrImage); self.basePreviewImage=UIImage(cgImage:reference.sdrImage)
                                self.histogram=nil; self.baseHistogram=nil
                                self.basePreviewGeometry=hdr.geometry; self.basePreviewProcessing=restoredSettings.processing
                                self.rawWhiteBalance=nil
                                self.rawSourceSupportsDetail = cameraHDR && (hdrInfo?.isCameraRAW == true && hdrInfo?.supportsRawDetail == true); self.captureSharpeningReport = hdrCaptureSharpeningReport; self.settingsState.openedCaptureSharpeningDefault = openedCSDefault; self.openBaselineCaptureSharpening = openBaselineCS; self.settingsState.openedWaveletDenoiseDefault = openBaselineWavelet; self.openBaselineWaveletDenoise = openBaselineWavelet
                                self.lensInfo=nil
                                self.nativeImageSize=CGSize(width:edited.outputNativeWidth,height:edited.outputNativeHeight)
                                self.hasImage=true; self.isBusy=false; self.sourceRevision=UUID()
                                self.statusMessage = hdr.missingResourceMessage
                                self.hdrResourceNotice = .delivered(isHDREditing: true, missingMessage: hdr.missingResourceMessage)
                                self.recordImportedComparison(settings:restoredSettings)
                                self.acceptImportedEditRecord(record, settings: restoredSettings, repairedOnOpen: repairedOnOpen)
                                self.persistedEditorSettings=nil; self.failedDraftSource=nil
                                if self.editPersistence != nil { self.setEditNotice(state == nil ? .idle : .restored) }
                                ErrorDiagnostics.app.recordImportSuccess(attemptID: importRevision, context: importContext)
                                onSettingsRestored?(restoredSettings); self.importedPhotoRevision = UUID(); onImported?()
                            }
                        } else if sourceKind == .raw {
                            if Self.shouldUseProgressiveRawOpen(sourceKind: sourceKind, isX3f: isX3f, settings: restoredSettings) {
                                try self.importProgressiveSDRRaw(
                                    localURL: localURL, sourceFile: sourceFile, source: source, resolvedIdentity: resolvedIdentity,
                                    record: record, restoredSettings: restoredSettings, hadSavedState: state != nil,
                                    openedCSDefault: openedCSDefault, openBaselineCS: openBaselineCS, openBaselineWavelet: openBaselineWavelet,
                                    repairedOnOpen: repairedOnOpen, missingLook: missingLook, rasterHDR: rasterHDR, cameraHDR: cameraHDR,
                                    hdrInfo: hdrInfo, importRevision: importRevision, cancellation: cancellation, importContext: importContext,
                                    x3fModeOverride: x3fModeOverride, onImported: onImported, onSettingsRestored: onSettingsRestored)
                            } else {
                                let comparisonNeutral = Self.neutralComparisonSettings(for: restoredSettings, baseline: openBaselineCS, baselineWavelet: openBaselineWavelet)
                                let rawBase = try self.buildRawPreviewBase(url: localURL, geometry: restoredSettings.geometrySettings, processing: restoredSettings.processing, rawDetail: openBaselineCS.enabled, captureSharpening: openBaselineCS, x3fMode: restoredSettings.x3fMode, inputProfile: restoredSettings.inputProfile, exposureMode: comparisonNeutral.exposureMode, lens: restoredSettings.lensSettings, waveletDenoise: openBaselineWavelet, cancelled: { cancellation.isCancelled })
                                if cancellation.isCancelled { throw CancellationError() }
                                let lutURL = self.lutURL(for: restoredSettings)
                                let previewResult: Sony2FujiProcessor.ProcessResult
                                if restoredSettings == comparisonNeutral && lutURL == nil {
                                    previewResult = Sony2FujiProcessor.ProcessResult(
                                        buffer: rawBase.buffer, orientation: rawBase.orientation,
                                        rawWhiteBalance: rawBase.rawWhiteBalance, lensInfo: rawBase.lensInfo,
                                        supportsRawDetail: rawBase.supportsRawDetail, captureSharpeningReport: rawBase.captureSharpeningReport
                                    )
                                } else {
                                    previewResult = try self.processor.developOnceMemoryIsBack(localURL, cancelled: { cancellation.isCancelled }) { try self.processor.processRaw(
                                        url: localURL, settings: restoredSettings,
                                        previewLongEdge: self.previewMaxDimension, lutURL: lutURL,
                                        viewportPreview: true, cancelled: { cancellation.isCancelled }
                                    ) }
                                }
                                if cancellation.isCancelled { throw CancellationError() }
                                let adjustedImage = self.processor.makeUIImage(
                                    from: previewResult.buffer,
                                    orientation: previewResult.orientation ?? rawBase.orientation
                                )
                                let adjustedHistogram = self.processor.computeRGBHistogram(from: previewResult.buffer)
                                self.resultDelivery {
                                    guard self.activeImportRevision == importRevision else { return }
                                    self.invalidatePreviewRequests()
                                    self.activeImportRevision = nil; self.importPreviousRevision = nil
                                    if self.activeImportCancellation === cancellation { self.activeImportCancellation = nil }
                                    self.hdrPresentation = nil; self.hdrReference = nil; self.sourceIsHDR = rasterHDR
                                    self.rawHDRSource = cameraHDR ? hdrInfo : nil
                                    self.hdrResourceNotice = .delivered(isHDREditing: false, missingMessage: nil)
                                    self.sourceFile = sourceFile; self.sourceKind = sourceKind; self.sourceIdentity = resolvedIdentity
                                    self.sourceDisplayName = source.displayName
                                    self.restoredSettings = restoredSettings; self.currentPreviewSettings = restoredSettings; self.pendingSettings = nil
                                    self.sourceOrientation = previewResult.orientation ?? rawBase.orientation
                                    self.draftBuffer = rawBase.buffer; self.draftPreviewBuffer = rawBase.previewBuffer
                                    self.basePreviewImage = rawBase.basePreviewImage; self.baseHistogram = rawBase.baseHistogram
                                    self.basePreviewGeometry = restoredSettings.geometrySettings; self.basePreviewProcessing = restoredSettings.processing
                                    self.rawWhiteBalance = previewResult.rawWhiteBalance ?? rawBase.rawWhiteBalance
                                    self.rawSourceSupportsDetail = previewResult.supportsRawDetail
                                    self.captureSharpeningReport = previewResult.captureSharpeningReport ?? rawBase.captureSharpeningReport
                                    self.settingsState.openedCaptureSharpeningDefault = openedCSDefault
                                    self.openBaselineCaptureSharpening = openBaselineCS
                                    self.settingsState.openedWaveletDenoiseDefault = openBaselineWavelet
                                    self.openBaselineWaveletDenoise = openBaselineWavelet
                                    self.lensInfo = previewResult.lensInfo
                                    self.previewImage = adjustedImage; self.nativeImageSize = previewResult.buffer.nativeSize; self.histogram = adjustedHistogram
                                    self.hasImage = rawBase.basePreviewImage != nil || adjustedImage != nil
                                    self.isBusy = false; self.sourceRevision = UUID()
                                    self.recordImportedComparison(settings: restoredSettings)
                                    self.acceptImportedEditRecord(record, settings: restoredSettings, repairedOnOpen: repairedOnOpen)
                                    self.persistedEditorSettings = nil; self.failedDraftSource = nil
                                    if self.editPersistence != nil { self.setEditNotice(state == nil ? .idle : .restored) }
                                    onSettingsRestored?(restoredSettings)
                                    self.startProcessingMigrationIfNeeded(settings: restoredSettings)
                                    if x3fModeOverride != nil { self.queueSettingsSave(restoredSettings) }
                                    if self.hasImage && adjustedImage != nil {
                                        ErrorDiagnostics.app.recordImportSuccess(attemptID: importRevision, context: importContext)
                                        self.importedPhotoRevision = UUID()
                                        onImported?()
                                    }
                                    if missingLook {
                                        self.sdrDegradedLookNoticeKey = "\(self.sourceRevision):\(restoredSettings.masterRecipeID ?? ""):\(restoredSettings.lutID ?? "")"
                                        self.statusMessage = L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
                                    }
                                    if adjustedImage == nil {
                                        self.reportError(EditorError.renderFailed, operation: .photoImport, stage: "renderPreview",
                                                         attemptID: importRevision, context: importContext, message: L10n.text("无法生成预览"))
                                    }
                                }
                            }
                        } else {
                            let rasterBase = try self.buildRasterPreviewBase(url: localURL, geometry: restoredSettings.geometrySettings, processing: restoredSettings.processing, lens: restoredSettings.lensSettings)
                            if cancellation.isCancelled { throw CancellationError() }
                            let adjustedBuffer = try self.processor.processBuffer(
                                buffer: rasterBase.buffer,
                                settings: restoredSettings,
                                previewLongEdge: self.previewMaxDimension,
                                lutURL: self.lutURL(for: restoredSettings)
                            )
                            if cancellation.isCancelled { throw CancellationError() }
                            let adjustedImage = self.processor.makeUIImage(
                                from: adjustedBuffer,
                                orientation: rasterBase.orientation
                            )
                            let adjustedHistogram = self.processor.computeRGBHistogram(from: adjustedBuffer)

                            self.resultDelivery {
                                guard self.activeImportRevision == importRevision else { return }
                                self.invalidatePreviewRequests()
                                self.activeImportRevision = nil
                                self.importPreviousRevision=nil
                                if self.activeImportCancellation === cancellation { self.activeImportCancellation = nil }
                                self.hdrPresentation=nil; self.hdrReference=nil; self.sourceIsHDR=rasterHDR
                                self.rawHDRSource = cameraHDR ? hdrInfo : nil
                                self.hdrResourceNotice = .delivered(isHDREditing: false, missingMessage: nil)
                                self.sourceFile = sourceFile
                                self.sourceKind = sourceKind
                                self.sourceIdentity = resolvedIdentity
                                self.sourceDisplayName = source.displayName
                                self.restoredSettings = restoredSettings
                                self.currentPreviewSettings = restoredSettings
                                self.pendingSettings = nil
                                self.sourceOrientation = rasterBase.orientation
                                self.draftBuffer = rasterBase.buffer
                                self.draftPreviewBuffer = rasterBase.previewBuffer
                                self.basePreviewImage = rasterBase.basePreviewImage
                                self.baseHistogram = rasterBase.baseHistogram
                                self.basePreviewGeometry = restoredSettings.geometrySettings
                                self.basePreviewProcessing = restoredSettings.processing
                                self.rawWhiteBalance = nil
                                self.rawSourceSupportsDetail = false; self.captureSharpeningReport = nil; self.settingsState.openedCaptureSharpeningDefault = .v4LegacyDefault; self.openBaselineCaptureSharpening = .v4LegacyDefault; self.settingsState.openedWaveletDenoiseDefault = WaveletDenoiseSettings(); self.openBaselineWaveletDenoise = WaveletDenoiseSettings()
                                self.lensInfo = adjustedBuffer.lensInfo
                                self.previewImage = adjustedImage
                                self.nativeImageSize = adjustedBuffer.nativeSize
                                self.histogram = adjustedHistogram
                                self.hasImage = rasterBase.basePreviewImage != nil || adjustedImage != nil
                                self.isBusy = false
                                self.sourceRevision = UUID()
                                self.recordImportedComparison(settings: restoredSettings)
                                self.acceptImportedEditRecord(record, settings: restoredSettings, repairedOnOpen: repairedOnOpen)
                                self.persistedEditorSettings = nil
                                self.failedDraftSource = nil
                                if self.editPersistence != nil { self.setEditNotice(state == nil ? .idle : .restored) }
                                onSettingsRestored?(restoredSettings)
                                self.startProcessingMigrationIfNeeded(settings: restoredSettings)
                                if self.hasImage && adjustedImage != nil {
                                    ErrorDiagnostics.app.recordImportSuccess(attemptID: importRevision, context: importContext)
                                    self.importedPhotoRevision = UUID()
                                    onImported?()
                                }
                                if missingLook {
                                    self.sdrDegradedLookNoticeKey = "\(self.sourceRevision):\(restoredSettings.masterRecipeID ?? ""):\(restoredSettings.lutID ?? "")"
                                    self.statusMessage = L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
                                }
                                if adjustedImage == nil {
                                    self.reportError(EditorError.renderFailed, operation: .photoImport, stage: "renderPreview",
                                                     attemptID: importRevision, context: importContext, message: L10n.text("无法生成预览"))
                                }
                            }
                        }
                    }
                } catch {
                    if error is CancellationError || cancellation.isCancelled {
                        self.resultDelivery {
                            guard self.activeImportRevision == importRevision else { return }
                            self.invalidatePreviewRequests()
                            self.activeImportRevision = nil
                            if self.activeImportCancellation === cancellation { self.activeImportCancellation = nil }
                            self.isBusy = false
                            if let previous = self.importPreviousRevision { self.sourceRevision = previous }
                            self.importPreviousRevision = nil
                        }
                        return
                    }
                    let isUnusableRecord: Bool
                    if error is UnusableEditRecordError {
                        isUnusableRecord = true
                    } else if case HDRSettings.ModeError.invalidSettings = error, context["restoredEdits"] == "true" {
                        isUnusableRecord = true
                    } else {
                        isUnusableRecord = false
                    }
                    if isUnusableRecord, failedSource == nil {
                        failedSource = try? PhotoSourceFile.copy(inputURL)
                    }
                    let failureStage = stage
                    let content = failedSource?.withReadAccess { ErrorDiagnostics.fileContext($0, inspectContent: true) }
                        ?? ErrorDiagnostics.fileContext(inputURL)
                    let failureContext = context.merging(content) { first, _ in first }
                    self.resultDelivery {
                        guard self.activeImportRevision == importRevision else { return }
                        self.invalidatePreviewRequests()
                        self.activeImportRevision = nil
                        self.clearReferenceView(evictCache: true)
                        let canRecover = isUnusableRecord && importIdentity != nil && failedSource != nil && self.editPersistence != nil
                        let customMessage = canRecover
                            ? "\(error.localizedDescription)\n\n\(L10n.text("恢复当前照片的全部调整，不改写原始照片。"))"
                            : nil
                        let presented = self.reportError(error, operation: .photoImport, stage: failureStage,
                                                         attemptID: importRevision, context: failureContext,
                                                         message: customMessage)
                        self.isBusy = false
                        if let previous=self.importPreviousRevision { self.sourceRevision=previous }
                        self.importPreviousRevision=nil
                        if presented, canRecover, let targetIdentity = importIdentity, let retainedSource = failedSource {
                            self.resetUnusableImportRecord = { [weak self] restored in
                                guard let self else { return }
                                do {
                                    if let session = self.adjustmentSession {
                                        _ = try session.resetToUnmodified(targetIdentity)
                                    } else if let store = self.editPersistence {
                                        _ = try store.resetToUnmodified(targetIdentity)
                                    }
                                    self.adjustmentHistoryRevision = UUID()
                                    let mergedRestore: ((RawSettings) -> Void)? = (onSettingsRestored == nil && restored == nil) ? nil : { restoredSettings in
                                        onSettingsRestored?(restoredSettings)
                                        restored?(restoredSettings)
                                    }
                                    self.importImage(from: source, identity: targetIdentity, settings: settings,
                                        x3fModeOverride: x3fModeOverride, retainedInput: retainedSource,
                                        diagnosticContext: diagnosticContext, onImported: onImported,
                                        onSettingsRestored: mergedRestore)
                                } catch {
                                    _ = self.reportError(error, operation: .editPersistence, stage: "resetUnusableRecord")
                                }
                            }
                        } else if presented, source.isRaw, source.url.pathExtension.lowercased() == "x3f",
                           attemptedX3fMode == .normal, let failedSource {
                            self.retryLegacyX3fImport = { [weak self] restored in
                                self?.importImage(from: source, identity: importIdentity, settings: settings,
                                    x3fModeOverride: .legacy, retainedInput: failedSource, diagnosticContext: diagnosticContext,
                                    onImported: onImported, onSettingsRestored: restored)
                            }
                        }
                    }
                }
            }
        }
        return importRevision
    }

    private func importProgressiveSDRRaw(
        localURL: URL,
        sourceFile: PhotoSourceFile,
        source: PhotoImportSource,
        resolvedIdentity: PhotoIdentity?,
        record: PhotoEditRecord?,
        restoredSettings: RawSettings,
        hadSavedState: Bool,
        openedCSDefault: CaptureSharpeningSettings,
        openBaselineCS: CaptureSharpeningSettings,
        openBaselineWavelet: WaveletDenoiseSettings,
        repairedOnOpen: Bool,
        missingLook: Bool,
        rasterHDR: Bool,
        cameraHDR: Bool,
        hdrInfo: HDRSourceInfo?,
        importRevision: UUID,
        cancellation: ImportCancellation,
        importContext: [String: String],
        x3fModeOverride: X3fMode?,
        onImported: (() -> Void)?,
        onSettingsRestored: ((RawSettings) -> Void)?
    ) throws {
        let lutURL = self.lutURL(for: restoredSettings)
        let stage1 = try self.processor.processRaw(
            url: localURL,
            settings: restoredSettings,
            previewLongEdge: self.previewMaxDimension,
            lutURL: lutURL,
            interactive: true,
            viewportPreview: true,
            includeLensInfo: false,
            preferBinaryParams: false,
            cancelled: { cancellation.isCancelled }
        )
        if cancellation.isCancelled { throw CancellationError() }
        let stage1Image = self.processor.makeUIImage(from: stage1.buffer, orientation: stage1.orientation)
        self.resultDelivery {
            guard self.activeImportRevision == importRevision else { return }
            self.invalidatePreviewRequests()
            self.activeImportRevision = nil
            self.importPreviousRevision = nil
            if self.activeImportCancellation === cancellation { self.activeImportCancellation = nil }
            self.hdrPresentation = nil; self.hdrReference = nil; self.sourceIsHDR = rasterHDR
            self.rawHDRSource = cameraHDR ? hdrInfo : nil
            self.hdrResourceNotice = .delivered(isHDREditing: false, missingMessage: nil)
            self.sourceFile = sourceFile
            self.sourceKind = .raw
            self.sourceIdentity = resolvedIdentity
            self.sourceDisplayName = source.displayName
            self.restoredSettings = restoredSettings
            self.currentPreviewSettings = restoredSettings
            self.committedPreviewSettings = restoredSettings
            self.pendingSettings = nil
            self.sourceOrientation = stage1.orientation
            self.draftBuffer = nil
            self.draftPreviewBuffer = nil
            self.basePreviewImage = nil
            self.baseHistogram = nil
            self.basePreviewGeometry = restoredSettings.geometrySettings
            self.basePreviewProcessing = restoredSettings.processing
            self.basePreviewLens = restoredSettings.lensSettings
            self.comparisonReferenceKey = nil
            self.rawWhiteBalance = stage1.rawWhiteBalance
            self.rawSourceSupportsDetail = stage1.supportsRawDetail
            self.captureSharpeningReport = nil
            self.settingsState.openedCaptureSharpeningDefault = openedCSDefault
            self.openBaselineCaptureSharpening = openBaselineCS
            self.settingsState.openedWaveletDenoiseDefault = openBaselineWavelet
            self.openBaselineWaveletDenoise = openBaselineWavelet
            self.lensInfo = nil
            self.previewImage = stage1Image
            self.nativeImageSize = stage1.buffer.nativeSize
            self.sourceNativeSize = stage1.buffer.nativeSize
            self.histogram = nil
            self.hasImage = stage1Image != nil
            self.isBusy = false
            self.sourceRevision = UUID()
            self.acceptImportedEditRecord(record, settings: restoredSettings, repairedOnOpen: repairedOnOpen)
            self.persistedEditorSettings = nil
            self.failedDraftSource = nil
            if self.editPersistence != nil { self.setEditNotice(hadSavedState ? .restored : .idle) }
            onSettingsRestored?(restoredSettings)
            self.startProcessingMigrationIfNeeded(settings: restoredSettings)
            if x3fModeOverride != nil { self.queueSettingsSave(restoredSettings) }
            if self.hasImage && stage1Image != nil {
                ErrorDiagnostics.app.recordImportSuccess(attemptID: importRevision, context: importContext)
                self.importedPhotoRevision = UUID()
                // Silently upgrade Stage 1 fast half-size preview to exact full-resolution preview on the same processor.
                self.updatePreview(settings: restoredSettings, includeHistogram: true, quality: .final, histogramDelay: 0)
                onImported?()
            }
            if missingLook {
                self.sdrDegradedLookNoticeKey = "\(self.sourceRevision):\(restoredSettings.masterRecipeID ?? ""):\(restoredSettings.lutID ?? "")"
                self.statusMessage = L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
            }
            if stage1Image == nil {
                self.reportError(EditorError.renderFailed, operation: .photoImport, stage: "renderPreview",
                                 attemptID: importRevision, context: importContext, message: L10n.text("无法生成预览"))
            }
        }
    }

    func cancelImageImport(_ requestID: UUID? = nil) {
        if requestID == nil {
            retryLegacyX3fImport = nil
            resetUnusableImportRecord = nil
        }
        guard let activeImportRevision,
              requestID == nil || requestID == activeImportRevision else { return }
        self.activeImportRevision = nil
        activeImportCancellation?.cancel()
        activeImportCancellation = nil
        invalidatePreviewRequests()
        clearReferenceView(evictCache: true)
        sourceRevision = importPreviousRevision ?? UUID()
        importPreviousRevision=nil
        isBusy = false
        if var metadata = editRecordMetadata, let source = editorEditSource,
           metadata.source.file == source.file, metadata.source.identity == source.identity {
            metadata.source = source
            editRecordMetadata = metadata
        }
    }
}
