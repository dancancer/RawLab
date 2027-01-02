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
        stopLocalMaskOverlay()
        localMaskOverlayCache.removeAll()
        localMaskOverlayImage = nil
    }

    func clearMaskIsolationPreviewCaches() {
        viewportEngine.clearPreviewCache()
        clearDetailState(releaseRaster: false, keepRequest: true)
    }

    private func stopLocalMaskOverlay() {
        localMaskOverlayEpoch &+= 1
        localMaskOverlayWorkItem?.cancel()
        localMaskOverlayWorkItem = nil
        localMaskOverlayDragging = false
        localMaskOverlayNext = nil
    }

    func updateLocalMaskOverlay(
        visible: Bool,
        settings: RawSettings,
        layerID: String? = nil,
        interactive: Bool = false,
        maxLongEdge: Int = 1024
    ) {
        guard visible, hasImage, !settings.isHDREditing, !settings.localMaskSettings.isEmpty else {
            stopLocalMaskOverlay()
            localMaskOverlayImage = nil
            return
        }
        if interactive, localMaskOverlayDragging {
            // 手指移动比画一张蒙版区域快，每次都取消重来的话，停下之前什么也看不到。
            localMaskOverlayNext = { [weak self] in
                self?.updateLocalMaskOverlay(
                    visible: true,
                    settings: settings,
                    layerID: layerID,
                    interactive: true,
                    maxLongEdge: maxLongEdge
                )
            }
            return
        }
        stopLocalMaskOverlay()

        let longEdge: Int
        if maxLongEdge > 1024 {
            longEdge = maxLongEdge
        } else {
            longEdge = min(1024, max(384, interactive ? 512 : min(previewLongEdge, 1024)))
        }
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

        let epoch = localMaskOverlayEpoch
        localMaskOverlayDragging = interactive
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
                } else if let buffer = try buffer ?? file?.withReadAccess({
                    // 以 HDR 打开的照片没有留下 SDR 画面，转为按 SDR 编辑后要自己读一次。
                    try processor.loadRasterBuffer(url: $0, previewLongEdge: longEdge).buffer
                }) {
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
                let next = self.localMaskOverlayNext
                self.localMaskOverlayDragging = false
                self.localMaskOverlayNext = nil
                next?()
            }
        }

        localMaskOverlayWorkItem = item
        let delay: TimeInterval = interactive ? 0.03 : 0.0
        if delay > 0 {
            renderQueue.asyncAfter(deadline: .now() + delay, execute: item)
        } else {
            renderQueue.async(execute: item)
        }
    }

    private static let subjectMaskQueue = DispatchQueue(label: "com.rawlab.subject-mask", qos: .userInitiated)

    var objectMaskPackage: ObjectMaskModelPackage? {
        ObjectMaskModelPackage.shared
    }

    func makeObjectMaskCore(package: ObjectMaskModelPackage?) -> ObjectMaskCore? {
        guard ObjectMaskSession.catalogKey != nil else { return nil }
        return package.map { pkg in ObjectMaskSession { try pkg.directory() } }
    }

    func loadObjectMaskPicture(
        settings: RawSettings,
        request: SubjectMaskRequest,
        deliver: @escaping (Result<CGImage, Error>) -> Void
    ) {
        guard hasImage, let sourceFile else {
            deliver(.failure(ObjectMaskFailure.failed))
            return
        }
        // Core ML 编码器与裁切 SAM 需要约 700 MB 空闲内存：先释放非必要预览缓存。
        viewportEngine.reclaimMemory(
            releaseRaster: true,
            keepRequest: true,
            preservePrewarmFrameID: acceptedPreviewFrameID
        )
        clearSharpenMaskPreviewCache()
        clearCaptureSharpeningMaskPreviewCache()
        clearMasterRecipePreviews()
        releaseReferenceProcessorForMemory()

        let isRaw = sourceKind == .raw
        let developed = isDeveloped(for: settings)
        let processor = self.processor
        let lease = AIModelAccessTracker.shared.beginReader()
        renderQueue.async {
            defer { lease.end() }
            deliver(Result {
                try request.checkCancellation()
                do {
                    let picture = try sourceFile.withReadAccess { url in
                        try processor.maskSpaceImage(
                            url: url,
                            isRaw: isRaw,
                            settings: settings,
                            longEdge: ObjectMaskSession.imageLongEdge,
                            developed: developed,
                            cancelled: { request.isCancelled }
                        )
                    }
                    // 解码用过的内存也要过几秒才收回，模型在剩余不到这么多时不肯读照片。
                    processor.makeRoom(for: 700 << 20, cancelled: { request.isCancelled })
                    return picture
                } catch SubjectMaskFailure.outOfMemory {
                    throw ObjectMaskFailure.outOfMemory
                }
            })
        }
    }

    /// 屏幕上的画面和识别用的图从同一份解码好的 RAW 出来。渲染失败时会话已经销毁，没有这一份。
    private func isDeveloped(for settings: RawSettings) -> Bool {
        !previewFailed && settings.subjectMaskInputSettings() == currentPreviewSettings.subjectMaskInputSettings()
    }

    func restoreObjectMaskDetailIfNeeded() {
        guard hasImage, let request = viewportEngine.lastDetailRequest else { return }
        updateDetailRequest(request)
    }

    func updateObjectSelectOverlay(settings: RawSettings?, layerID: String?, fineEdge: Bool) {
        guard let settings else {
            updateLocalMaskOverlay(visible: false, settings: .default)
            return
        }
        updateLocalMaskOverlay(
            visible: true,
            settings: settings,
            layerID: layerID,
            interactive: false,
            maxLongEdge: fineEdge ? 2048 : 1024
        )
    }

    @MainActor
    func detectSubject(settings: RawSettings, request: SubjectMaskRequest) async throws -> LocalMaskRaster {
        guard hasImage, let sourceFile else { throw SubjectMaskFailure.failed }
        let isRaw = sourceKind == .raw
        let developed = isDeveloped(for: settings)
        let processor = self.processor
        let detect = detectSubjectOperation
        return try await withCheckedThrowingContinuation { continuation in
            renderQueue.async {
                let image = Result {
                    try request.checkCancellation()
                    return try sourceFile.withReadAccess {
                        try processor.maskSpaceImage(url: $0, isRaw: isRaw, settings: settings,
                                                     longEdge: SubjectMaskDetector.imageLongEdge, developed: developed,
                                                     cancelled: { request.isCancelled })
                    }
                }
                // 识别不占用渲染队列，期间仍可继续调整照片。
                Self.subjectMaskQueue.async {
                    continuation.resume(with: Result { try detect(image.get(), request) })
                }
            }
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
