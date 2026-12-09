import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import UIKit

extension RawEditorViewModel {
    struct LocalMaskOverlayCacheKey: Hashable {
        let sourceRevision: UUID
        let localMasks: LocalMaskStackSettings
        let spotHeal: SpotHealSettings
        let geometry: GeometrySettings
        let lens: LensCorrectionSettings
        let layerID: String?
        let longEdge: Int

        func hash(into hasher: inout Hasher) {
            hasher.combine(sourceRevision)
            hasher.combine(localMasks)
            hasher.combine(spotHeal)
            hasher.combine(geometry.cropX)
            hasher.combine(geometry.cropY)
            hasher.combine(geometry.cropWidth)
            hasher.combine(geometry.cropHeight)
            hasher.combine(geometry.quarterTurns)
            hasher.combine(geometry.flipHorizontal)
            hasher.combine(geometry.flipVertical)
            hasher.combine(geometry.straightenDegrees)
            hasher.combine(geometry.perspectiveHorizontal)
            hasher.combine(geometry.perspectiveVertical)
            hasher.combine(lens.distortion)
            hasher.combine(lens.tca)
            hasher.combine(lens.vignetting)
            hasher.combine(lens.autoCrop)
            hasher.combine(lens.profileID)
            hasher.combine(layerID)
            hasher.combine(longEdge)
        }
    }

    func clearLocalMaskOverlayCache() {
        localMaskOverlayEpoch &+= 1
        localMaskOverlayWorkItem?.cancel()
        localMaskOverlayWorkItem = nil
        localMaskOverlayCache.removeAll()
        localMaskOverlayImage = nil
    }

    func updateLocalMaskOverlay(
        visible: Bool,
        settings: RawSettings,
        layerID: String? = nil,
        interactive: Bool = false
    ) {
        guard visible, hasImage, !settings.isHDREditing, !settings.localMaskSettings.isEmpty else {
            localMaskOverlayEpoch &+= 1
            localMaskOverlayWorkItem?.cancel()
            localMaskOverlayWorkItem = nil
            localMaskOverlayImage = nil
            return
        }

        let longEdge = min(1024, max(384, interactive ? 512 : min(previewLongEdge, 1024)))
        let key = LocalMaskOverlayCacheKey(
            sourceRevision: sourceRevision,
            localMasks: settings.localMaskSettings,
            spotHeal: settings.spotHealSettings,
            geometry: settings.geometrySettings,
            lens: settings.lensSettings,
            layerID: layerID,
            longEdge: longEdge
        )

        if let cached = localMaskOverlayCache[key] {
            localMaskOverlayImage = cached
            return
        }

        localMaskOverlayEpoch &+= 1
        let epoch = localMaskOverlayEpoch
        localMaskOverlayWorkItem?.cancel()

        let source = sourceRevision
        let file = sourceFile
        let isRaw = sourceKind == .raw
        let buffer = draftBuffer ?? draftPreviewBuffer
        let look = lutURL(for: settings)
        let processor = self.processor

        let item = DispatchWorkItem { [weak self] in
            guard let self else { return }
            let isCancelled = { [weak self] () -> Bool in
                guard let self else { return true }
                return self.sourceRevision != source || self.localMaskOverlayEpoch != epoch
            }
            if isCancelled() { return }

            let rendered: UIImage?
            do {
                if isRaw, let file {
                    rendered = try file.withReadAccess { url in
                        try processor.renderMaskOverlay(
                            url: url,
                            buffer: nil,
                            settings: settings,
                            previewLongEdge: CGFloat(longEdge),
                            lutURL: look,
                            layerIndex: -1,
                            layerID: layerID,
                            opacity: 0.55,
                            cancelled: isCancelled
                        )
                    }
                } else if let buffer {
                    rendered = try processor.renderMaskOverlay(
                        url: nil,
                        buffer: buffer,
                        settings: settings,
                        previewLongEdge: CGFloat(longEdge),
                        lutURL: look,
                        layerIndex: -1,
                        layerID: layerID,
                        opacity: 0.55,
                        cancelled: isCancelled
                    )
                } else {
                    rendered = nil
                }
            } catch {
                rendered = nil
            }

            self.resultDelivery {
                guard self.sourceRevision == source, self.localMaskOverlayEpoch == epoch else { return }
                if let rendered {
                    if self.localMaskOverlayCache.count >= 2 {
                        self.localMaskOverlayCache.removeAll(keepingCapacity: true)
                    }
                    self.localMaskOverlayCache[key] = rendered
                    self.localMaskOverlayImage = rendered
                }
            }
        }

        localMaskOverlayWorkItem = item
        let delay: TimeInterval = interactive ? 0.06 : 0.0
        if delay > 0 {
            renderQueue.asyncAfter(deadline: .now() + delay, execute: item)
        } else {
            renderQueue.async(execute: item)
        }
    }

    func sampleLocalMaskStage4Range(
        outputPoint: CGPoint,
        settings: RawSettings,
        completion: @escaping (Stage4RangeSample?) -> Void
    ) {
        guard hasImage, !isBusy, !settings.isHDREditing,
              outputPoint.x.isFinite, outputPoint.y.isFinite,
              (0.0...1.0).contains(outputPoint.x), (0.0...1.0).contains(outputPoint.y) else {
            completion(nil)
            return
        }

        let source = sourceRevision
        let file = sourceFile
        let isRaw = sourceKind == .raw
        let buffer = draftBuffer ?? draftPreviewBuffer
        let edge = CGFloat(min(1024, max(384, previewLongEdge)))
        let processor = self.processor

        renderQueue.async { [weak self] in
            guard let self else { return }
            var sample: Stage4RangeSample? = nil
            do {
                if isRaw, let file {
                    sample = try file.withReadAccess { url in
                        try processor.sampleStage4Range(
                            url: url,
                            buffer: nil,
                            settings: settings,
                            previewLongEdge: edge,
                            outputPoint: outputPoint
                        )
                    }
                } else if let buffer {
                    sample = try processor.sampleStage4Range(
                        url: nil,
                        buffer: buffer,
                        settings: settings,
                        previewLongEdge: edge,
                        outputPoint: outputPoint
                    )
                }
            } catch {
                sample = nil
            }
            let delivered = sample
            self.resultDelivery {
                guard self.sourceRevision == source else {
                    completion(nil)
                    return
                }
                completion(delivered)
            }
        }
    }
}
