import RawLabKit
import RawLabNative
import CoreGraphics
import Foundation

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
        queue.async { [weak self] in
            guard let self else { return }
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

    func reclaimPreviewCaches() {
        clearOpeningPreview()
        clearReferenceView(evictCache: true)
        exactPreviewCache.useScope(nil)
        completedEditPreview = nil
        InspectionSamplerCache.shared.clear()
        AgentProbeSamplerCache.shared.clear()
        InspectionOverlayRenderer.shared.clear()
        clearSharpenMaskPreviewCache()
        clearCaptureSharpeningMaskPreviewCache()
        AnalogBridge.trimMemory()
        clearMaskOverlayCache()
        clearMasterRecipePreviews()
        clearDetailTiles(evictCache: true, releaseEngine: true)
        clearFocusPointCache()
        clearScopesCache()
        clearExportSizeEstimate()
        queue.async { [weak self] in
            if let self {
                self.originalCache = nil
                self.geometryReferenceCache = nil
                self.engine?.releaseSurfaceCaches()
                self.engine = nil
                self.managedEngineID = nil
            }
            HDRSourceCache.shared.clear()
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
