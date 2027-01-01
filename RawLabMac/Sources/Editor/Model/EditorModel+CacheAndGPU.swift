import RawLabKit
import RawLabNative
import CoreGraphics
import Darwin
import Foundation
import ImageIO

extension EditorModel {
    var gpuModePreference: MacGPUModePreference {
        settingsState.gpuModePreference
    }
    func setGPUModePreference(_ next: MacGPUModePreference, persist: Bool = true, defaults: UserDefaults = .standard) {
        if persist {
            defaults.set(next.rawValue, forKey: MacGPUModePreference.preferenceKey)
        }
        let current = settingsState.gpuModePreference
        let currentCore = desiredEngineGPUMode
        guard current != next || currentCore != next.coreMode else { return }
        settingsState.gpuModePreference = next
        setDesiredEngineGPUMode(next.coreMode)
        batch?.setGPUMode(next.coreMode)
        viewportTileEngine.setGPUMode(next.coreMode)
        exactPreviewCache.useScope(nil)
        clearDetailTiles(evictCache: true)
        cancelAdjacentPrefetch()
        queue.async { [weak self] in
            guard let self else { return }
            self.clearWarmSessionCache()
            self.originalCache = nil
            self.geometryReferenceCache = nil
            self.invalidateManagedEngine()
        }
        if file != nil {
            schedule(forceExact: true)
        }
    }

    var detailTiles: [PhotoDetailOverlay] {
        get { canvasState.detailTiles }
        set { canvasState.detailTiles = newValue }
    }
    var detailLoading: Bool {
        get { canvasState.detailLoading }
        set { canvasState.detailLoading = newValue }
    }
    var detailScale: CGFloat {
        get { canvasState.detailScale }
        set { canvasState.detailScale = newValue }
    }
    var detailTileCacheBytes: Int { viewportTileEngine.cachedBytes }
    var detailTileCacheCount: Int { viewportTileEngine.cachedTileCount }
    var sharpenMaskCacheBytes: Int { cachedMaskSourceData?.count ?? 0 }

    /// 主窗口关闭但程序仍运行时，统一中止在途自动调整并清理蒙版叠加、参考图与外观小图缓存。
    func handleMainWindowDisappear() {
        cancelAutoAdjust()
        exitMaskLayerIsolation(reschedule: false)
        clearMaskOverlayCache()
        clearReferenceView(evictCache: true)
        clearAllLookPreviews()
    }

    func reclaimPreviewCaches(releaseEngine: Bool = true) {
        clearOpeningPreview()
        clearReferenceView(evictCache: true)
        exactPreviewCache.useScope(nil)
        completedEditPreview = nil
        cachedReferenceSource = nil
        cachedFolderReferenceCandidates = nil
        InspectionSamplerCache.shared.clear()
        AgentProbeSamplerCache.shared.clear()
        InspectionOverlayRenderer.shared.clear()
        clearSharpenMaskPreviewCache()
        clearCaptureSharpeningMaskPreviewCache()
        AnalogBridge.trimMemory()
        clearMaskOverlayCache()
        clearAllLookPreviews()
        clearDetailTiles(evictCache: true, releaseEngine: releaseEngine)
        clearFocusPointCache()
        clearScopesCache()
        clearExportSizeEstimate()
        cancelAdjacentPrefetch()
        releaseObjectSelectMemory()
        queue.async { [weak self] in
            if let self {
                self.clearWarmSessionCache()
                if releaseEngine {
                    self.originalCache = nil
                    self.geometryReferenceCache = nil
                    self.activeManagedEngineSource = nil
                    self.activeManagedLastFrame = nil
                    self.engine?.releaseSurfaceCaches()
                    self.engine = nil
                    self.managedEngineID = nil
                }
            }
            HDRSourceCache.shared.clear()
            malloc_zone_pressure_relief(nil, 0)
        }
    }

    func ensureEngine(forceRecreate: Bool = false) throws -> RenderEngine {
        let desiredMode = desiredEngineGPUMode
        if let existing = engine {
            if managedEngineID != ObjectIdentifier(existing) {
                if forceRecreate {
                    try existing.recreateSession()
                }
                return existing
            }
            if !forceRecreate
                && existing.currentAIModelDirectory == RenderEngine.resolvedAIModelDirectory
                && existing.currentGPUMode == desiredMode {
                return existing
            }
        }
        let created = try RenderEngine(gpuMode: desiredMode)
        engine = created
        managedEngineID = ObjectIdentifier(created)
        return created
    }

    func neutralReferenceEngine(
        for work: RenderWork,
        activeEngine: RenderEngine,
        includeLensDifference: Bool
    ) throws -> RenderEngine {
        let effectiveNeutral = work.effectiveNeutralSettings
        let captureSharpeningDiffers = !work.source.raster
            && !RenderEngine.isX3fInput(work.file)
            && work.settings.processing.supportsRawFrontEndV4
            && work.settings.captureSharpening != effectiveNeutral.captureSharpening
        let rawCacheDiffersFromNeutral = !work.settings.usesAsShotWhiteBalance
            || work.settings.exposureMode != effectiveNeutral.exposureMode
            || work.settings.rawNoiseReduction != 0
            || work.settings.activeAIDenoise
            || captureSharpeningDiffers
            || (includeLensDifference && work.settings.lensSettings.isEnabled)
        let isolateNeutral = !work.source.raster
            && managedEngineID == ObjectIdentifier(activeEngine)
            && rawCacheDiffersFromNeutral
        return isolateNeutral ? try RenderEngine(gpuMode: activeEngine.currentGPUMode) : activeEngine
    }

    func resolveInitialNeutralReferences(
        work: RenderWork,
        originalKey: MacNeutralReferenceKey,
        key: MacNeutralReferenceKey,
        renderOriginal: Bool,
        activeEngine: RenderEngine,
        shouldCancel: @escaping () -> Bool,
        isSuperseded: () -> Bool
    ) throws -> RenderedImage?? {
        originalCache = nil
        geometryReferenceCache = nil
        let refEngine = try neutralReferenceEngine(
            for: work, activeEngine: activeEngine, includeLensDifference: renderOriginal)
        if renderOriginal {
            if let original = try refEngine.render(
                work.file, settings: work.effectiveNeutralSettings, lut: nil, edge: nil,
                referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false,
                shouldCancel: shouldCancel
            ) {
                originalCache = (originalKey, original)
            }
            if key.usesOriginal {
                return .some(originalCache?.frame)
            }
            if isSuperseded() { return nil }
        }
        let resolved = try refEngine.render(
            work.file, settings: work.effectiveNeutralGeometrySettings, lut: nil, edge: nil,
            referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false,
            shouldCancel: shouldCancel
        )
        if let resolved { geometryReferenceCache = (key, resolved) }
        return .some(resolved)
    }

    static func directoryByteCount(at directory: URL) -> Int64 {
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles]
        ) else {
            return 0
        }
        var total: Int64 = 0
        for case let fileURL as URL in enumerator {
            guard let values = try? fileURL.resourceValues(forKeys: keys),
                  values.isRegularFile == true else { continue }
            total += Int64(values.fileSize ?? 0)
        }
        return total
    }

    nonisolated static func editedThumbnailCacheBytesOnDisk(at directory: URL) -> Int64 {
        MacEditedPreviewCacheStore.sizeBytes(at: directory)
    }

    nonisolated static func purgeEditedThumbnailCacheDiskFiles(at directory: URL) {
        MacEditedPreviewCacheStore.clearDiskCache(at: directory)
    }

    static func clearEditedThumbnailCacheFiles(at directory: URL) {
        purgeEditedThumbnailCacheDiskFiles(at: directory)
        PhotoThumbnails.shared.clearEditedThumbnails()
        NotificationCenter.default.post(
            name: didClearEditedThumbnailCacheNotification,
            object: directory,
            userInfo: [MacEditedPreviewCacheStore.didClearDiskAlreadyUserInfoKey: true]
        )
    }

    static func clearEditedThumbnailCacheFilesAsync(at directory: URL) async {
        await Task.detached(priority: .utility) {
            purgeEditedThumbnailCacheDiskFiles(at: directory)
        }.value
        await MainActor.run {
            PhotoThumbnails.shared.clearEditedThumbnails()
            NotificationCenter.default.post(
                name: didClearEditedThumbnailCacheNotification,
                object: directory,
                userInfo: [MacEditedPreviewCacheStore.didClearDiskAlreadyUserInfoKey: true]
            )
        }
    }

    func editedThumbnailCacheBytes() -> Int64 {
        Self.editedThumbnailCacheBytesOnDisk(at: editedThumbnailCacheDirectory)
    }

    func clearEditedThumbnailCache() {
        completedEditPreview = nil
        Self.clearEditedThumbnailCacheFiles(at: editedThumbnailCacheDirectory)
    }

    func clearEditedThumbnailCacheAsync() async {
        completedEditPreview = nil
        await Self.clearEditedThumbnailCacheFilesAsync(at: editedThumbnailCacheDirectory)
    }

    func invalidateManagedEngine() {
        if let existing = engine, managedEngineID == ObjectIdentifier(existing) {
            engine = nil
            managedEngineID = nil
            activeManagedEngineSource = nil
            activeManagedLastFrame = nil
        }
    }

    func clearSharpenMaskPreviewCache() {
        sharpenMaskRequestEpoch &+= 1
        sharpenMaskPreviewActive = false
        sharpenMaskOverlay = nil
        cachedMaskSourceFrameID = nil
        cachedMaskSourceSize = (0, 0)
        cachedMaskSourceData = nil
    }

    func setSharpenMaskPreview(_ active: Bool) {
        guard active != sharpenMaskPreviewActive else {
            if active { refreshSharpenMaskPreviewIfNeeded() }
            return
        }
        sharpenMaskPreviewActive = active
        if active {
            if captureSharpeningMaskPreviewActive { setCaptureSharpeningMaskPreview(false) }
            refreshSharpenMaskPreviewIfNeeded()
        } else {
            sharpenMaskRequestEpoch &+= 1
            sharpenMaskOverlay = nil
        }
    }

    func refreshSharpenMaskPreviewIfNeeded() {
        guard sharpenMaskPreviewActive, let frame = result, !settings.isHDREditing, geometryDraft == nil else {
            sharpenMaskOverlay = nil
            return
        }
        let source = sourceRevision
        let radius = settings.sharpenV2Settings.radius
        let masking = settings.sharpenV2Settings.masking
        let cgImage = frame.image
        let frameID = ObjectIdentifier(cgImage)
        sharpenMaskRequestEpoch &+= 1
        let epoch = sharpenMaskRequestEpoch
        let cached = (cachedMaskSourceFrameID == frameID) ? cachedMaskSourceData : nil
        let cachedSize = cachedMaskSourceSize
        sharpenMaskQueue.async { [weak self] in
            let prepared: (width: Int, height: Int, data: Data)? = if let cached, cachedSize.width > 0, cachedSize.height > 0 {
                (cachedSize.width, cachedSize.height, cached)
            } else {
                RenderEngine.extractRGBA8Preview(from: cgImage)
            }
            guard let prepared,
                  let maskImage = RenderEngine.renderSharpenMaskPreview(fromRGBA8: prepared.data,
                      width: prepared.width, height: prepared.height, radius: radius, masking: masking) else {
                return
            }
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == source, self.sharpenMaskRequestEpoch == epoch,
                      self.sharpenMaskPreviewActive else { return }
                self.cachedMaskSourceFrameID = frameID
                self.cachedMaskSourceSize = (prepared.width, prepared.height)
                self.cachedMaskSourceData = prepared.data
                self.sharpenMaskOverlay = maskImage
            }
        }
    }
}

struct MacExactPreviewCache {
    struct Scope: Equatable {
        let source: MacReferenceSource
        let photoRevision: UUID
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
        entries.removeAll { $0.edge == work.edge }
        entries.append((work.edge, neutral, result, Self.bytes(result)))
        while entries.count > 3 || totalBytes > Self.budget { entries.removeFirst() }
    }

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

extension MacWarmPhotoSessionCache {
    static let prefetchMinHeadroomBytes: UInt64 = 768 * 1024 * 1024
    static let parkMinHeadroomBytes: UInt64 = 512 * 1024 * 1024
    static let oversizedRasterPrefetchPixels: UInt64 = 40_000_000
    static let oversizedRasterMinHeadroomBytes: UInt64 = 2048 * 1024 * 1024

    static func processFootprintBytes() -> UInt64 {
        var info = task_vm_info_data_t()
        var count = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<integer_t>.size)
        let kr = withUnsafeMutablePointer(to: &info) { ptr in
            ptr.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &count)
            }
        }
        return kr == KERN_SUCCESS ? info.phys_footprint : 0
    }

    static func hasHeadroom(
        forPrefetch: Bool,
        candidatePixels: UInt64? = nil,
        footprintBytes: UInt64 = processFootprintBytes(),
        physicalMemoryBytes: UInt64 = ProcessInfo.processInfo.physicalMemory
    ) -> Bool {
        let admissionLimit = physicalMemoryBytes / 2
        guard footprintBytes < admissionLimit else { return false }
        let headroom = admissionLimit - footprintBytes
        if forPrefetch {
            if headroom < prefetchMinHeadroomBytes { return false }
            if let pixels = candidatePixels, pixels > oversizedRasterPrefetchPixels,
               headroom < oversizedRasterMinHeadroomBytes {
                return false
            }
            return true
        }
        return headroom >= parkMinHeadroomBytes
    }

    static func rasterPixelCount(at url: URL) -> UInt64? {
        guard let src = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
              let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
              let w = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.uint64Value,
              let h = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.uint64Value,
              w > 0, h > 0 else { return nil }
        let (product, overflow) = w.multipliedReportingOverflow(by: h)
        return overflow ? UInt64.max : product
    }
}
