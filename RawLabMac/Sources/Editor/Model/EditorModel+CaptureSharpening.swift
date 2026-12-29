import CoreGraphics
import Foundation
import RawLabKit

extension EditorModel {
    var configuredCaptureSharpeningDefault: CaptureSharpeningSettings {
        CaptureSharpeningDefaults.load(from: captureSharpeningDefaultsStore).initialSettings
    }

    func observeCaptureSharpeningDefaultsStore() {
        let hadObserver = captureSharpeningDefaultsObserver != nil
        if let observer = captureSharpeningDefaultsObserver {
            NotificationCenter.default.removeObserver(observer)
            captureSharpeningDefaultsObserver = nil
        }
        let previous = lastObservedCaptureSharpeningDefault
        let current = configuredCaptureSharpeningDefault
        lastObservedCaptureSharpeningDefault = current
        if hadObserver && current != previous {
            invalidateWarmSessionCacheForCaptureSharpeningDefaultsChange()
        }
        let store = captureSharpeningDefaultsStore
        captureSharpeningDefaultsObserver = NotificationCenter.default.addObserver(
            forName: UserDefaults.didChangeNotification,
            object: store,
            queue: nil
        ) { [weak self] _ in
            guard let self else { return }
            let handle = {
                let next = self.configuredCaptureSharpeningDefault
                guard next != self.lastObservedCaptureSharpeningDefault else { return }
                self.lastObservedCaptureSharpeningDefault = next
                self.invalidateWarmSessionCacheForCaptureSharpeningDefaultsChange()
            }
            if Thread.isMainThread { handle() }
            else { DispatchQueue.main.async(execute: handle) }
        }
    }

    func invalidateWarmSessionCacheForCaptureSharpeningDefaultsChange() {
        cancelAdjacentPrefetch()
        queue.async { [weak self] in
            self?.clearWarmSessionCache()
        }
    }

    static func resolveOpenBaselineCaptureSharpening(
        url: URL,
        restored: MacPhotoEditState?,
        candidate: Adjustments,
        configuredDefault: CaptureSharpeningSettings
    ) -> CaptureSharpeningSettings {
        guard !RenderEngine.isRasterInput(url),
              !RenderEngine.isX3fInput(url),
              candidate.processing.supportsRawFrontEndV4 else {
            return .v4LegacyDefault
        }
        if let restored,
           restored.settings.captureSharpening.isLegacyV4Default ||
           restored.settings.captureSharpening.isLegacyV4SimpleOff {
            return .v4LegacyDefault
        }
        return configuredDefault
    }

    static func resolveOpenBaselineWaveletDenoise(
        url: URL,
        restored: MacPhotoEditState?,
        candidate: Adjustments,
        waveletAvailable: Bool = RenderEngine.waveletDenoiseAvailable
    ) -> WaveletDenoiseSettings {
        WaveletDenoiseSettings.resolveOpenBaseline(
            isRaw: !RenderEngine.isRasterInput(url),
            isX3f: RenderEngine.isX3fInput(url),
            isHDREditing: candidate.isHDREditing,
            restored: restored?.settings.waveletNoiseReduction,
            waveletAvailable: waveletAvailable
        )
    }

    func defaultSettingsForOpenPhoto(_ url: URL) throws -> Adjustments {
        var defaults = try RenderEngine.defaultSettings(
            for: url,
            sourceIsHDR: sourceIsHDR,
            defaults: captureSharpeningDefaultsStore
        )
        if !RenderEngine.isRasterInput(url),
           !RenderEngine.isX3fInput(url),
           defaults.processing.supportsRawFrontEndV4 {
            defaults.captureSharpening = openBaselineCaptureSharpening
        }
        if !RenderEngine.isRasterInput(url),
           !RenderEngine.isX3fInput(url),
           !defaults.isHDREditing {
            defaults.waveletNoiseReduction = openBaselineWaveletDenoise
        }
        return defaults
    }

    var captureSharpeningReport: CaptureSharpeningReport? {
        get { canvasState.captureSharpeningReport }
        set { canvasState.captureSharpeningReport = newValue }
    }

    var captureSharpeningMaskPreviewActive: Bool {
        get { canvasState.captureSharpeningMaskPreviewActive }
        set { canvasState.captureSharpeningMaskPreviewActive = newValue }
    }

    var captureSharpeningMaskPreviewImage: CGImage? {
        get { canvasState.captureSharpeningMaskPreviewImage }
        set { canvasState.captureSharpeningMaskPreviewImage = newValue }
    }

    var captureSharpeningZoomTo100RequestToken: UInt64 {
        canvasState.captureSharpeningZoomTo100RequestToken
    }

    var viewportActualZoomRatio: CGFloat {
        get { canvasState.viewportActualZoomRatio }
        set { canvasState.viewportActualZoomRatio = newValue }
    }

    var dismissProcessingSettingsToken: UInt64 {
        toolState.dismissProcessingSettingsToken
    }

    var showsCaptureSharpeningZoomHint: Bool {
        file != nil && result != nil && geometryDraft == nil &&
            viewportActualZoomRatio > 0 && viewportActualZoomRatio < 0.995
    }

    var showsCaptureSharpeningControls: Bool {
        EditorAdjustmentRules.showsCaptureSharpeningControls(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            sourceSupportsCaptureSharpening: effectiveRawSourceSupportsDetail,
            isCameraRawHDR: sourceIsBayerHDR
        )
    }

    var canEditCaptureSharpening: Bool {
        EditorAdjustmentRules.canEditCaptureSharpening(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            locked: geometryDraft != nil,
            sourceSupportsCaptureSharpening: effectiveRawSourceSupportsDetail,
            isCameraRawHDR: sourceIsBayerHDR
        )
    }

    var showsCaptureSharpeningLegacyNotice: Bool {
        file != nil &&
            !RenderEngine.isRasterInput(file) &&
            !RenderEngine.isX3fInput(file) &&
            effectiveRawSourceSupportsDetail &&
            (!settings.isHDREditing || sourceIsBayerHDR) &&
            !settings.processing.supportsRawFrontEndV4
    }

    var showsCaptureSharpeningCard: Bool {
        showsCaptureSharpeningControls || showsCaptureSharpeningLegacyNotice
    }

    var canTransferCaptureSharpening: Bool {
        !settings.isHDREditing && showsCaptureSharpeningControls
    }

    func updateCaptureSharpening(_ mutate: (inout CaptureSharpeningSettings) -> Void) {
        guard canEditCaptureSharpening else { return }
        promoteActiveAdjustmentTool(.captureSharpening)
        var next = settings
        mutate(&next.captureSharpening)
        guard next.captureSharpening.isValid, next != settings else { return }
        settings = next
    }

    func upgradeProcessingToV4ForCaptureSharpening() {
        guard showsCaptureSharpeningLegacyNotice, geometryDraft == nil, !busy else { return }
        var next = settings
        next.processing = .v4
        next.captureSharpening = configuredCaptureSharpeningDefault
        settings = next
    }

    func zoomToActualSizeForCaptureSharpening() {
        guard file != nil, geometryDraft == nil else { return }
        canvasState.captureSharpeningZoomTo100RequestToken &+= 1
        if !fullResolution { fullResolution = true }
    }

    func jumpToCaptureSharpeningTool() {
        toolState.dismissProcessingSettingsToken &+= 1
        guard showsCaptureSharpeningCard else { return }
        selectAdjustmentTool(.captureSharpening)
    }

    func clearCaptureSharpeningMaskPreviewCache() {
        _ = bumpCaptureSharpeningMaskEpoch()
        captureSharpeningMaskPreviewActive = false
        captureSharpeningMaskPreviewImage = nil
    }

    func setCaptureSharpeningMaskPreview(_ active: Bool) {
        if active {
            guard canEditCaptureSharpening,
                  settings.captureSharpening.enabled,
                  file != nil,
                  geometryDraft == nil,
                  !exporting else {
                clearCaptureSharpeningMaskPreviewCache()
                return
            }
            if sharpenMaskPreviewActive { setSharpenMaskPreview(false) }
            if !captureSharpeningMaskPreviewActive {
                captureSharpeningMaskPreviewActive = true
            }
            refreshCaptureSharpeningMaskPreviewIfNeeded()
        } else {
            guard captureSharpeningMaskPreviewActive || captureSharpeningMaskPreviewImage != nil else { return }
            clearCaptureSharpeningMaskPreviewCache()
        }
    }

    func refreshCaptureSharpeningMaskPreviewIfNeeded() {
        guard captureSharpeningMaskPreviewActive,
              canEditCaptureSharpening,
              settings.captureSharpening.enabled,
              let file,
              geometryDraft == nil,
              !exporting else {
            _ = bumpCaptureSharpeningMaskEpoch()
            captureSharpeningMaskPreviewImage = nil
            return
        }
        let source = sourceRevision
        let snapshot = settings
        let degradedLook = missingFilm || missingMasterRecipe
        let lut: URL? = degradedLook ? nil : (settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url)
        let maxEdge = min(renderPreviewLongEdge, 1280)
        let epoch = bumpCaptureSharpeningMaskEpoch()
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self, self.isCaptureSharpeningMaskEpochCurrent(epoch) else { return }
            let image: CGImage?
            do {
                let activeEngine = try self.ensureEngine()
                image = try activeEngine.renderCaptureSharpeningMaskPreview(
                    file,
                    settings: snapshot,
                    lut: lut,
                    maxOutputLongEdge: maxEdge,
                    interactive: true
                )
            } catch {
                image = nil
            }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.sourceRevision == source,
                      self.isCaptureSharpeningMaskEpochCurrent(epoch),
                      self.captureSharpeningMaskPreviewActive,
                      self.canEditCaptureSharpening,
                      self.settings.captureSharpening.enabled,
                      self.geometryDraft == nil,
                      !self.exporting else { return }
                self.captureSharpeningMaskPreviewImage = image
            }
        }
    }

    private func bumpCaptureSharpeningMaskEpoch() -> UInt64 {
        captureSharpeningMaskEpochLock.withLock {
            captureSharpeningMaskRequestEpoch &+= 1
            return captureSharpeningMaskRequestEpoch
        }
    }

    private func isCaptureSharpeningMaskEpochCurrent(_ epoch: UInt64) -> Bool {
        captureSharpeningMaskEpochLock.withLock {
            captureSharpeningMaskRequestEpoch == epoch
        }
    }
}
