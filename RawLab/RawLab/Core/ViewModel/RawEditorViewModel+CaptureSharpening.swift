import Foundation
import RawLabKit
import UIKit

extension RawEditorViewModel {
    private static let captureSharpeningMaskQueue = DispatchQueue(
        label: "com.rawlab.capture-sharpening-mask",
        qos: .userInitiated
    )

    var captureSharpeningReport: CaptureSharpeningReport? {
        get { settingsState.captureSharpeningReport }
        set { settingsState.captureSharpeningReport = newValue }
    }

    var captureSharpeningMaskPreviewActive: Bool {
        get { canvasState.captureSharpeningMaskPreviewActive }
        set { canvasState.captureSharpeningMaskPreviewActive = newValue }
    }

    var captureSharpeningMaskPreviewImage: UIImage? {
        get { canvasState.captureSharpeningMaskPreviewImage }
        set { canvasState.captureSharpeningMaskPreviewImage = newValue }
    }

    var defaultCaptureSharpening: CaptureSharpeningSettings {
        settingsState.openedCaptureSharpeningDefault
    }

    var defaultWaveletDenoise: WaveletDenoiseSettings {
        settingsState.openedWaveletDenoiseDefault
    }

    static func openedWaveletDenoiseDefault(
        isRaw: Bool,
        isX3f: Bool,
        hasSavedEdit: Bool,
        settings: RawSettings,
        waveletAvailable: Bool = RawLabCoreBackends.waveletDenoiseAvailable
    ) -> WaveletDenoiseSettings {
        WaveletDenoiseSettings.resolveOpenBaseline(
            isRaw: isRaw,
            isX3f: isX3f,
            isHDREditing: settings.isHDREditing,
            restored: hasSavedEdit ? settings.waveletNoiseReduction : nil,
            waveletAvailable: waveletAvailable
        )
    }

    static func openedCaptureSharpeningDefault(
        isRaw: Bool,
        isX3f: Bool,
        hasSavedEdit: Bool,
        settings: RawSettings,
        defaults: CaptureSharpeningDefaults
    ) -> CaptureSharpeningSettings {
        guard isRaw, !isX3f, settings.processing.supportsRawFrontEndV4 else {
            return .v4LegacyDefault
        }
        if hasSavedEdit,
           settings.captureSharpening.isLegacyV4Default ||
           settings.captureSharpening.isLegacyV4SimpleOff {
            return .v4LegacyDefault
        }
        return defaults.initialSettings
    }

    static func resolvedOpenBaselineCaptureSharpening(
        isRaw: Bool,
        isX3f: Bool,
        savedState: PhotoEditState?,
        openedDefault: CaptureSharpeningSettings,
        settings: RawSettings
    ) -> CaptureSharpeningSettings {
        guard isRaw, !isX3f, settings.processing.supportsRawFrontEndV4 else {
            return .v4LegacyDefault
        }
        if let savedState,
           savedState.settings.captureSharpening.isLegacyV4Default ||
           savedState.settings.captureSharpening.isLegacyV4SimpleOff {
            return .v4LegacyDefault
        }
        return openedDefault
    }

    func baselineCaptureSharpening(for processing: ProcessingIdentity) -> CaptureSharpeningSettings {
        guard sourceKind == .raw, !sourceIsX3f, processing.supportsRawFrontEndV4 else {
            return .v4LegacyDefault
        }
        return openBaselineCaptureSharpening
    }

    func clearCaptureSharpeningMaskPreviewCache() {
        captureSharpeningMaskRequestEpoch &+= 1
        captureSharpeningMaskPreviewActive = false
        captureSharpeningMaskPreviewImage = nil
    }

    func setCaptureSharpeningMaskPreview(_ active: Bool, settings: RawSettings) {
        if active == captureSharpeningMaskPreviewActive {
            if active {
                updateCaptureSharpeningMaskPreviewIfNeeded(settings: settings)
            }
            return
        }
        captureSharpeningMaskPreviewActive = active
        if active {
            updateCaptureSharpeningMaskPreviewIfNeeded(settings: settings)
        } else {
            captureSharpeningMaskRequestEpoch &+= 1
            captureSharpeningMaskPreviewImage = nil
        }
    }

    func updateCaptureSharpeningMaskPreviewIfNeeded(settings: RawSettings) {
        guard captureSharpeningMaskPreviewActive,
              sourceKind == .raw,
              !sourceIsX3f,
              rawSourceSupportsDetail,
              settings.processing.supportsRawFrontEndV4,
              !settings.activeAIDenoise,
              (!settings.isHDREditing || isCameraRawHDR),
              let sourceFile else {
            captureSharpeningMaskPreviewImage = nil
            return
        }
        let source = sourceRevision
        captureSharpeningMaskRequestEpoch &+= 1
        let epoch = captureSharpeningMaskRequestEpoch
        let processor = self.processor
        let lutURL = self.lutURL(for: settings)
        let maxEdge = max(640, min(previewLongEdge, Int(previewMaxDimension)))
        Self.captureSharpeningMaskQueue.async { [weak self] in
            let maskImage: UIImage? = sourceFile.withReadAccess { url in
                processor.renderCaptureSharpeningMaskPreview(
                    url: url,
                    settings: settings,
                    lutURL: lutURL,
                    maxLongEdge: maxEdge
                )
            }
            DispatchQueue.main.async {
                guard let self,
                      self.sourceRevision == source,
                      self.captureSharpeningMaskRequestEpoch == epoch,
                      self.captureSharpeningMaskPreviewActive else {
                    return
                }
                self.captureSharpeningMaskPreviewImage = maskImage
            }
        }
    }
}
