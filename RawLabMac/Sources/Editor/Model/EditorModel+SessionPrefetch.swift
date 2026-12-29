import RawLabKit
import RawLabNative
import Foundation

struct MacWarmPhotoSession {
    struct CachedFrame {
        let normalizedSettings: Adjustments; let baselineCaptureSharpening: CaptureSharpeningSettings
        let baselineWaveletDenoise: WaveletDenoiseSettings
        let lut: URL?
        let lutIdentity: OriginalFileIdentity?
        let inputProfileIdentity: OriginalFileIdentity?
        let edge: Int?
        let includeClipping: Bool
        let result: RenderedImage
        let neutral: RenderedImage
        let originalSourceSize: CGSize?
        let probedCameraHDR: HDRSourceInfo?
        let probedCameraHDRProcessing: sony2fuji_processing_version?

        func matches(
            _ work: EditorModel.RenderWork,
            inputProfileDirectory: URL = CameraInputProfileStore.directory
        ) -> Bool {
            guard work.pass == .exact,
                  !work.editingGeometry,
                  !work.settings.isHDREditing,
                  !work.settings.activeAIDenoise,
                  edge == work.edge,
                  (!work.includeClipping || (includeClipping && result.clipping != nil)),
                  baselineCaptureSharpening == work.baselineCaptureSharpening && baselineWaveletDenoise == work.baselineWaveletDenoise,
                  lut == work.lut else {
                return false
            }
            if let lut {
                guard let lutIdentity,
                      let currentIdentity = try? OriginalFileIdentity(lut),
                      lutIdentity == currentIdentity else {
                    return false
                }
            }
            let currentInputProfileIdentity = MacWarmPhotoSession.dcpInputProfileIdentity(
                for: work.settings,
                isRaster: work.source.raster,
                directory: inputProfileDirectory
            )
            guard inputProfileIdentity == currentInputProfileIdentity else {
                return false
            }
            return normalizedSettings == MacWarmPhotoSession.normalizedSettings(
                work.settings,
                isRaster: work.source.raster
            )
        }
    }

    let source: MacReferenceSource
    let engine: RenderEngine
    var originalCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?
    var geometryReferenceCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?
    var lastFrame: CachedFrame?

    static func dcpInputProfileIdentity(
        for settings: Adjustments,
        isRaster: Bool,
        directory: URL = CameraInputProfileStore.directory
    ) -> OriginalFileIdentity? {
        guard !isRaster,
              !settings.isHDREditing,
              settings.processing.supportsRawFrontEndV4,
              let profile = settings.inputProfile,
              profile.source == .dcpFile,
              let url = CameraInputProfileStore.resolveURLIfValid(for: profile, in: directory) else {
            return nil
        }
        return try? OriginalFileIdentity(url)
    }

    static func normalizedSettings(_ settings: Adjustments, isRaster: Bool) -> Adjustments {
        var normalized = settings
        if isRaster {
            let savedTemp = normalized.temperature
            let savedTint = normalized.tint
            let savedMode = normalized.whiteBalanceMode
            normalized.resolveWhiteBalance(nil)
            normalized.whiteBalanceMode = savedMode
            normalized.temperature = savedTemp
            normalized.tint = savedTint
        } else {
            normalized.resolveWhiteBalance(nil)
            if !normalized.isHDREditing && normalized.whiteBalanceMode == .asShot {
                if normalized.masterRecipe != nil { normalized.temperature = 6500 }
                else { normalized.resetWhiteBalance() }
            }
        }
        normalized.resolveRawNoiseReductionSupport(true)
        return normalized
    }
}

struct MacWarmPhotoSessionCache {
    static let maxStandbyCount = 2

    private var entries: [MacWarmPhotoSession] = []

    var count: Int { entries.count }

    func contains(source: MacReferenceSource, gpuMode: sony2fuji_gpu_mode, aiModelDirectory: URL?) -> Bool {
        entries.contains {
            $0.source == source
                && $0.engine.currentGPUMode == gpuMode
                && $0.engine.currentAIModelDirectory == aiModelDirectory
        }
    }

    mutating func park(_ session: MacWarmPhotoSession) {
        evict(matchingURL: session.source.url)
        entries.append(session)
        while entries.count > Self.maxStandbyCount {
            let evicted = entries.removeFirst()
            evicted.engine.releaseSurfaceCaches()
        }
    }

    mutating func take(
        source: MacReferenceSource,
        gpuMode: sony2fuji_gpu_mode,
        aiModelDirectory: URL?
    ) -> MacWarmPhotoSession? {
        evictStale(matchingURL: source.url, keeping: source)
        guard let index = entries.firstIndex(where: { $0.source == source }) else {
            return nil
        }
        let entry = entries.remove(at: index)
        guard entry.engine.currentGPUMode == gpuMode,
              entry.engine.currentAIModelDirectory == aiModelDirectory else {
            entry.engine.releaseSurfaceCaches()
            return nil
        }
        return entry
    }

    mutating func evict(matchingURL url: URL) {
        let standardized = url.standardizedFileURL
        var remaining: [MacWarmPhotoSession] = []
        remaining.reserveCapacity(entries.count)
        for entry in entries {
            if entry.source.url == standardized {
                entry.engine.releaseSurfaceCaches()
            } else {
                remaining.append(entry)
            }
        }
        entries = remaining
    }

    mutating func evictStale(matchingURL url: URL, keeping source: MacReferenceSource) {
        let standardized = url.standardizedFileURL
        var remaining: [MacWarmPhotoSession] = []
        remaining.reserveCapacity(entries.count)
        for entry in entries {
            if entry.source.url == standardized && entry.source != source {
                entry.engine.releaseSurfaceCaches()
            } else {
                remaining.append(entry)
            }
        }
        entries = remaining
    }

    mutating func clear() {
        for entry in entries {
            entry.engine.releaseSurfaceCaches()
        }
        entries.removeAll()
    }
}

extension EditorModel {
    static let adjacentPrefetchDebounceMilliseconds = 250

    var warmSessionCacheCount: Int {
        queue.sync { warmSessionCache.count }
    }

    func updateBrowsingFolderPhotos(_ photos: [URL]?) {
        guard let photos, !photos.isEmpty else { return }
        browsingFolderPhotos = photos
    }

    func recordOpenedPhotoForPrefetch(_ url: URL) {
        let nextStd = url.standardizedFileURL
        if let previousStd = lastOpenedStandardizedURL, previousStd != nextStd {
            let folderPhotos = resolvedPrefetchFolderPhotos(for: nextStd)
            if let prevIndex = folderPhotos.firstIndex(where: { $0.standardizedFileURL == previousStd }),
               let nextIndex = folderPhotos.firstIndex(where: { $0.standardizedFileURL == nextStd }) {
                if nextIndex < prevIndex {
                    browsingDirection = -1
                } else if nextIndex > prevIndex {
                    browsingDirection = 1
                }
            }
        }
        lastOpenedStandardizedURL = nextStd
    }

    private func resolvedPrefetchFolderPhotos(for currentURL: URL) -> [URL] {
        let currentStd = currentURL.standardizedFileURL
        if !browsingFolderPhotos.isEmpty,
           browsingFolderPhotos.contains(where: { $0.standardizedFileURL == currentStd }) {
            return browsingFolderPhotos
        }
        let folder = currentStd.deletingLastPathComponent().standardizedFileURL
        let folderPath = folder.path
        let modified = (try? FileManager.default.attributesOfItem(atPath: folderPath))?[.modificationDate] as? Date
        if let cached = cachedFolderReferenceCandidates,
           cached.folderPath == folderPath,
           cached.modified == modified {
            return cached.photos
        }
        let photos = (try? DirectoryContents.read(folder).photos) ?? []
        cachedFolderReferenceCandidates = (folderPath, modified, photos)
        return photos
    }

    func cancelAdjacentPrefetch(unlessMatching openingSource: MacReferenceSource? = nil) {
        prefetchDebounceWork?.cancel()
        prefetchDebounceWork = nil
        prefetchControlLock.withLock {
            if let openingSource, inFlightPrefetchSource == openingSource {
                return
            }
            prefetchCancelEpoch &+= 1
            inFlightPrefetchSource = nil
        }
    }

    func clearWarmSessionCache() {
        warmSessionCache.clear()
    }

    func detectSourceReplaced(for source: MacReferenceSource) -> Bool {
        guard let previous = activeManagedEngineSource ?? originalCache?.key.source ?? geometryReferenceCache?.key.source,
              previous.url == source.url, previous != source else {
            return false
        }
        DispatchQueue.main.async { [weak self] in
            self?.clearReferenceView(evictCache: true)
        }
        return true
    }

    func resolveInstantHitCameraHDR(
        hit: MacWarmPhotoSession.CachedFrame,
        work: RenderWork,
        needsCameraHDRProbe: Bool,
        cameraHDRGroup: DispatchGroup,
        probedCameraHDR: () -> HDRSourceInfo?
    ) -> HDRSourceInfo?? {
        guard needsCameraHDRProbe else { return nil }
        if hit.probedCameraHDRProcessing == work.settings.processing.core {
            return .some(hit.probedCameraHDR)
        }
        cameraHDRGroup.wait()
        return .some(probedCameraHDR())
    }

    func parkOrAdoptWarmSession(
        for work: RenderWork,
        sourceReplaced: Bool
    ) throws -> (engine: RenderEngine, adoptedWarm: Bool, instantHit: MacWarmPhotoSession.CachedFrame?) {
        let desiredMode = desiredEngineGPUMode
        let aiDir = RenderEngine.resolvedAIModelDirectory
        if sourceReplaced {
            warmSessionCache.evict(matchingURL: work.source.url)
            activeManagedEngineSource = nil
            activeManagedLastFrame = nil
            let recreated = try ensureEngine(forceRecreate: true)
            if managedEngineID == ObjectIdentifier(recreated), !work.settings.isHDREditing {
                activeManagedEngineSource = work.source
            }
            return (recreated, false, nil)
        }

        if let existing = engine, managedEngineID != ObjectIdentifier(existing) {
            return (existing, false, nil)
        }

        let switchingSource = activeManagedEngineSource != nil && activeManagedEngineSource != work.source
        let adopted: MacWarmPhotoSession? = (!work.settings.isHDREditing && (switchingSource || engine == nil))
            ? warmSessionCache.take(source: work.source, gpuMode: desiredMode, aiModelDirectory: aiDir)
            : nil

        if switchingSource,
           let existing = engine,
           managedEngineID == ObjectIdentifier(existing),
           let outgoingSource = activeManagedEngineSource {
            if activeManagedLastFrame != nil,
               existing.currentGPUMode == desiredMode,
               existing.currentAIModelDirectory == aiDir,
               MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: false) {
                warmSessionCache.park(MacWarmPhotoSession(
                    source: outgoingSource,
                    engine: existing,
                    originalCache: originalCache,
                    geometryReferenceCache: geometryReferenceCache,
                    lastFrame: activeManagedLastFrame
                ))
            } else {
                if !MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: false) {
                    warmSessionCache.clear()
                }
                existing.releaseSurfaceCaches()
            }
            engine = nil
            managedEngineID = nil
            activeManagedEngineSource = nil
            activeManagedLastFrame = nil
            originalCache = nil
            geometryReferenceCache = nil
        }

        if let adopted {
            engine = adopted.engine
            managedEngineID = ObjectIdentifier(adopted.engine)
            activeManagedEngineSource = adopted.source
            originalCache = adopted.originalCache
            geometryReferenceCache = adopted.geometryReferenceCache
            activeManagedLastFrame = adopted.lastFrame
            let instantHit = adopted.lastFrame.flatMap {
                $0.matches(work, inputProfileDirectory: adopted.engine.inputProfileDirectory) ? $0 : nil
            }
            return (adopted.engine, true, instantHit)
        }

        let activeEngine = try ensureEngine(forceRecreate: false)
        if managedEngineID == ObjectIdentifier(activeEngine) {
            if work.settings.isHDREditing {
                activeManagedEngineSource = nil
                activeManagedLastFrame = nil
            } else if activeManagedEngineSource != work.source {
                activeManagedEngineSource = work.source
                activeManagedLastFrame = nil
            }
        }
        return (activeEngine, false, nil)
    }

    func recordCompletedWarmSessionFrame(
        work: RenderWork,
        activeEngine: RenderEngine,
        neutral: RenderedImage?,
        result: RenderedImage?,
        originalSourceSize: CGSize?,
        probedCameraHDR: HDRSourceInfo??
    ) {
        guard managedEngineID == ObjectIdentifier(activeEngine),
              !work.settings.isHDREditing else {
            return
        }
        activeManagedEngineSource = work.source
        guard work.pass == .exact,
              !work.editingGeometry,
              !work.settings.activeAIDenoise,
              let neutral, let result,
              neutral.histogram.count == 3,
              result.histogram.count == 3 else {
            return
        }
        let lutIdentity = work.lut.flatMap { try? OriginalFileIdentity($0) }
        if work.lut != nil && lutIdentity == nil {
            return
        }
        let hdrInfo: HDRSourceInfo?
        let hdrProcessing: sony2fuji_processing_version?
        if let probedCameraHDR {
            hdrInfo = probedCameraHDR
            hdrProcessing = work.settings.processing.core
        } else if activeManagedLastFrame?.probedCameraHDRProcessing == work.settings.processing.core {
            hdrInfo = activeManagedLastFrame?.probedCameraHDR
            hdrProcessing = activeManagedLastFrame?.probedCameraHDRProcessing
        } else {
            hdrInfo = nil
            hdrProcessing = nil
        }
        let inputProfileIdentity = MacWarmPhotoSession.dcpInputProfileIdentity(
            for: work.settings,
            isRaster: work.source.raster,
            directory: activeEngine.inputProfileDirectory
        )
        activeManagedLastFrame = MacWarmPhotoSession.CachedFrame(
            normalizedSettings: MacWarmPhotoSession.normalizedSettings(work.settings, isRaster: work.source.raster),
            baselineCaptureSharpening: work.baselineCaptureSharpening, baselineWaveletDenoise: work.baselineWaveletDenoise,
            lut: work.lut,
            lutIdentity: lutIdentity,
            inputProfileIdentity: inputProfileIdentity,
            edge: work.edge,
            includeClipping: work.includeClipping && result.clipping != nil,
            result: result,
            neutral: neutral,
            originalSourceSize: originalSourceSize,
            probedCameraHDR: hdrInfo,
            probedCameraHDRProcessing: hdrProcessing
        )
    }

    func shouldRunProgressiveStage1(
        work: RenderWork,
        adoptedWarm: Bool,
        needInitialNeutral: Bool
    ) -> Bool {
        guard !adoptedWarm,
              needInitialNeutral,
              !work.source.raster,
              !RenderEngine.isX3fInput(work.file),
              work.pass == .exact,
              !work.editingGeometry,
              work.edge != nil,
              !work.settings.isHDREditing,
              !work.settings.activeAIDenoise,
              work.settings.geometrySettings.isIdentity,
              work.settings.rawNoiseReduction == 0,
              work.settings.chromaNoiseReduction == 0 else {
            return false
        }
        return true
    }

    func renderProgressiveColdOpenIfEligible(
        work: RenderWork,
        request: RenderRequest<RenderWork>,
        activeEngine: RenderEngine,
        adoptedWarm: Bool,
        needInitialNeutral: Bool,
        shouldCancelRef: @escaping () -> Bool,
        cameraHDRGroup: DispatchGroup,
        needsCameraHDRProbe: Bool,
        probedCameraHDR: () -> HDRSourceInfo?,
        isSuperseded: () -> Bool
    ) throws -> Bool {
        guard shouldRunProgressiveStage1(work: work, adoptedWarm: adoptedWarm, needInitialNeutral: needInitialNeutral) else {
            return false
        }
        if let stage1 = try activeEngine.render(
            work.file,
            settings: work.settings,
            lut: work.lut,
            edge: work.edge,
            output: nil,
            interactive: true,
            viewportPreview: true,
            includeStatistics: false,
            includeClipping: false,
            shouldCancel: shouldCancelRef
        ) {
            if needsCameraHDRProbe { cameraHDRGroup.wait() }
            let earlyCameraHDR: HDRSourceInfo?? = needsCameraHDRProbe ? .some(probedCameraHDR()) : nil
            DispatchQueue.main.async {
                self.publishEarlyResult(request, result: stage1, probedCameraHDR: earlyCameraHDR, isProgressivePreview: true)
            }
        }
        return isSuperseded()
    }

    func scheduleAdjacentPrefetchIfIdle() {
        prefetchDebounceWork?.cancel()
        prefetchDebounceWork = nil
        guard prefetchEnabled,
              !workerActive,
              !scheduler.isBusy,
              !scheduler.interacting,
              let currentFile = file,
              hasResult,
              !previewOutdated,
              !importing,
              !exporting,
              !autoExposing,
              !matchingProcessing,
              geometryDraft == nil,
              !settings.isHDREditing,
              !aiState.isRunning,
              editStore != nil else {
            return
        }
        let expectedSourceRevision = sourceRevision
        let workItem = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.prefetchDebounceWork = nil
            self.startAdjacentPrefetch(expectedSourceRevision: expectedSourceRevision, currentFile: currentFile)
        }
        prefetchDebounceWork = workItem
        DispatchQueue.main.asyncAfter(
            deadline: .now() + .milliseconds(Self.adjacentPrefetchDebounceMilliseconds),
            execute: workItem
        )
    }

    private func startAdjacentPrefetch(expectedSourceRevision: UUID, currentFile: URL) {
        guard prefetchEnabled,
              sourceRevision == expectedSourceRevision,
              file?.standardizedFileURL == currentFile.standardizedFileURL,
              !workerActive,
              !scheduler.isBusy,
              !scheduler.interacting,
              hasResult,
              !previewOutdated,
              !importing,
              !exporting,
              !autoExposing,
              !matchingProcessing,
              geometryDraft == nil,
              !settings.isHDREditing,
              !aiState.isRunning,
              let store = editStore else {
            return
        }
        let folderPhotos = resolvedPrefetchFolderPhotos(for: currentFile)
        let currentStd = currentFile.standardizedFileURL
        guard let index = folderPhotos.firstIndex(where: { $0.standardizedFileURL == currentStd }) else {
            return
        }
        let targetIndex = index + (browsingDirection < 0 ? -1 : 1)
        guard folderPhotos.indices.contains(targetIndex) else { return }
        let candidateURL = folderPhotos[targetIndex].standardizedFileURL
        guard candidateURL != currentStd else { return }

        let targetEdge = renderPreviewLongEdge
        let availableFilms = films
        let probeHDR = probeHDRSource
        let probeCameraRAW = probeCameraRAWSource
        let gpuMode = desiredEngineGPUMode
        let aiDir = RenderEngine.resolvedAIModelDirectory
        let csDefaultsStore = captureSharpeningDefaultsStore
        let configuredCSDefault = configuredCaptureSharpeningDefault
        let includeClipping = clippingOverlayEnabled
        let epoch = prefetchControlLock.withLock { () -> UInt64 in
            prefetchCancelEpoch &+= 1
            inFlightPrefetchSource = nil
            return prefetchCancelEpoch
        }
        let isCancelled: () -> Bool = { [weak self] in
            guard let self else { return true }
            return self.prefetchControlLock.withLock { self.prefetchCancelEpoch != epoch }
        }
        queue.async { [weak self] in
            self?.executeAdjacentPrefetch(
                candidateURL: candidateURL,
                targetEdge: targetEdge,
                availableFilms: availableFilms,
                store: store,
                probeHDR: probeHDR,
                probeCameraRAW: probeCameraRAW,
                gpuMode: gpuMode,
                aiDir: aiDir,
                captureSharpeningDefaultsStore: csDefaultsStore,
                configuredCaptureSharpeningDefault: configuredCSDefault,
                includeClipping: includeClipping,
                epoch: epoch,
                isCancelled: isCancelled
            )
        }
    }

    private func executeAdjacentPrefetch(
        candidateURL: URL,
        targetEdge: Int,
        availableFilms: [Film],
        store: MacEditPersistence,
        probeHDR: HDRSourceInfo.Probe,
        probeCameraRAW: (URL, sony2fuji_processing_version) throws -> HDRSourceInfo?,
        gpuMode: sony2fuji_gpu_mode,
        aiDir: URL?,
        captureSharpeningDefaultsStore: UserDefaults,
        configuredCaptureSharpeningDefault: CaptureSharpeningSettings,
        includeClipping: Bool,
        epoch: UInt64,
        isCancelled: @escaping () -> Bool
    ) {
        defer {
            prefetchControlLock.withLock {
                if prefetchCancelEpoch == epoch {
                    inFlightPrefetchSource = nil
                }
            }
        }
        guard !isCancelled() else { return }
        if let existing = engine, managedEngineID != ObjectIdentifier(existing) { return }
        guard desiredEngineGPUMode == gpuMode, RenderEngine.resolvedAIModelDirectory == aiDir else { return }
        let raster = RenderEngine.isRasterInput(candidateURL)
        let candidatePixels = raster ? MacWarmPhotoSessionCache.rasterPixelCount(at: candidateURL) : nil
        guard MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: true, candidatePixels: candidatePixels),
              (try? probeHDR(candidateURL, {})) == nil, !isCancelled() else { return }
        let candidateSource = MacReferenceSource(candidateURL, raster: raster, hdrFingerprint: nil)
        if activeManagedEngineSource == candidateSource ||
           warmSessionCache.contains(source: candidateSource, gpuMode: gpuMode, aiModelDirectory: aiDir) {
            return
        }
        let registered = prefetchControlLock.withLock { () -> Bool in
            guard prefetchCancelEpoch == epoch else { return false }
            inFlightPrefetchSource = candidateSource
            return true
        }
        guard registered else { return }

        let savedState = try? store.readState(for: candidateURL).state
        guard let candidateSettings = try? (savedState?.settings ?? RenderEngine.defaultSettings(
                for: candidateURL,
                sourceIsHDR: false,
                defaults: captureSharpeningDefaultsStore
              )),
              !candidateSettings.isHDREditing,
              !candidateSettings.activeAIDenoise,
              !isCancelled(),
              let resolvedLook = resolvePrefetchLUT(for: candidateSettings, filmID: savedState?.filmID ?? "", films: availableFilms) else {
            return
        }
        let isX3f = RenderEngine.isX3fInput(candidateURL)
        let openConfiguredDefault = (savedState == nil && !raster && !isX3f && candidateSettings.processing.supportsRawFrontEndV4)
            ? candidateSettings.captureSharpening
            : configuredCaptureSharpeningDefault
        let openBaselineCS = Self.resolveOpenBaselineCaptureSharpening(
            url: candidateURL,
            restored: savedState,
            candidate: candidateSettings,
            configuredDefault: openConfiguredDefault
        )

        let openBaselineWavelet = Self.resolveOpenBaselineWaveletDenoise(url: candidateURL, restored: savedState, candidate: candidateSettings)

        var prefetchEngine: RenderEngine?
        do {
            let engine = try RenderEngine(gpuMode: gpuMode)
            prefetchEngine = engine
            guard let result = try engine.render(
                candidateURL,
                settings: candidateSettings,
                lut: resolvedLook.url,
                edge: targetEdge,
                output: nil,
                interactive: false,
                viewportPreview: true,
                includeClipping: includeClipping,
                shouldCancel: isCancelled
            ), !isCancelled() else {
                engine.releaseSurfaceCaches()
                return
            }
            let neutralOutcome = try renderPrefetchNeutralReference(
                candidateURL: candidateURL,
                candidateSource: candidateSource,
                candidateSettings: candidateSettings,
                baselineCaptureSharpening: openBaselineCS, baselineWaveletDenoise: openBaselineWavelet,
                raster: raster,
                isX3f: isX3f,
                gpuMode: gpuMode,
                activeEngine: engine,
                isCancelled: isCancelled
            )
            guard let neutral = neutralOutcome.neutral, !isCancelled(),
                  desiredEngineGPUMode == gpuMode,
                  RenderEngine.resolvedAIModelDirectory == aiDir else {
                engine.releaseSurfaceCaches()
                return
            }
            let cameraHDR = raster ? nil : (try? probeCameraRAW(candidateURL, candidateSettings.processing.core))
            let origSize = neutralOutcome.originalCache.map {
                CGSize(width: CGFloat($0.frame.nativeWidth ?? $0.frame.pixelWidth),
                       height: CGFloat($0.frame.nativeHeight ?? $0.frame.pixelHeight))
            }
            let inputProfileIdentity = MacWarmPhotoSession.dcpInputProfileIdentity(
                for: candidateSettings,
                isRaster: raster,
                directory: engine.inputProfileDirectory
            )
            let frame = MacWarmPhotoSession.CachedFrame(
                normalizedSettings: MacWarmPhotoSession.normalizedSettings(candidateSettings, isRaster: raster),
                baselineCaptureSharpening: openBaselineCS, baselineWaveletDenoise: openBaselineWavelet,
                lut: resolvedLook.url,
                lutIdentity: resolvedLook.identity,
                inputProfileIdentity: inputProfileIdentity,
                edge: targetEdge,
                includeClipping: includeClipping && result.clipping != nil,
                result: result,
                neutral: neutral,
                originalSourceSize: origSize,
                probedCameraHDR: cameraHDR,
                probedCameraHDRProcessing: raster ? nil : candidateSettings.processing.core
            )
            warmSessionCache.park(MacWarmPhotoSession(
                source: candidateSource,
                engine: engine,
                originalCache: neutralOutcome.originalCache,
                geometryReferenceCache: neutralOutcome.geometryReferenceCache,
                lastFrame: frame
            ))
        } catch {
            prefetchEngine?.releaseSurfaceCaches()
        }
    }

    private func resolvePrefetchLUT(
        for settings: Adjustments,
        filmID: String,
        films: [Film]
    ) -> (url: URL?, identity: OriginalFileIdentity?)? {
        let lutURL: URL?
        if let recipe = settings.masterRecipe {
            guard recipe.isLookAvailable(forSettingsVersion: settings.recipeSettingsVersion) else { return nil }
            lutURL = recipe.lutURL(forSettingsVersion: settings.recipeSettingsVersion)
        } else if !filmID.isEmpty {
            guard let film = films.first(where: { $0.id == filmID || "builtin:\($0.url.lastPathComponent)" == filmID }),
                  FileManager.default.isReadableFile(atPath: film.url.path) else {
                return nil
            }
            lutURL = film.url
        } else {
            lutURL = nil
        }
        let identity = lutURL.flatMap { try? OriginalFileIdentity($0) }
        if lutURL != nil && identity == nil { return nil }
        return (lutURL, identity)
    }

    private func renderPrefetchNeutralReference(
        candidateURL: URL,
        candidateSource: MacReferenceSource,
        candidateSettings: Adjustments,
        baselineCaptureSharpening: CaptureSharpeningSettings, baselineWaveletDenoise: WaveletDenoiseSettings,
        raster: Bool,
        isX3f: Bool,
        gpuMode: sony2fuji_gpu_mode,
        activeEngine: RenderEngine,
        isCancelled: @escaping () -> Bool
    ) throws -> (
        neutral: RenderedImage?,
        originalCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?,
        geometryReferenceCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?
    ) {
        var baselineNeutralSettings = candidateSettings.neutralSettings
        var baselineNeutralGeometrySettings = candidateSettings.neutralGeometrySettings
        if !raster, !isX3f, baselineNeutralSettings.processing.supportsRawFrontEndV4 {
            baselineNeutralSettings.captureSharpening = baselineCaptureSharpening
            baselineNeutralGeometrySettings.captureSharpening = baselineCaptureSharpening
        }
        if !raster, !isX3f, !baselineNeutralSettings.isHDREditing {
            baselineNeutralSettings.waveletNoiseReduction = baselineWaveletDenoise; baselineNeutralGeometrySettings.waveletNoiseReduction = baselineWaveletDenoise
        }
        let originalKey = MacNeutralReferenceKey(source: candidateSource, settings: baselineNeutralSettings, edge: nil)
        let key = MacNeutralReferenceKey(source: candidateSource, settings: baselineNeutralGeometrySettings, edge: nil)
        let requiresOriginal = key.usesOriginal || !candidateSettings.lensSettings.isEnabled
        let captureSharpeningDiffers = !raster && !isX3f && candidateSettings.processing.supportsRawFrontEndV4
            && candidateSettings.captureSharpening != baselineNeutralSettings.captureSharpening
        let rawCacheDiffersFromNeutral = !candidateSettings.usesAsShotWhiteBalance
            || candidateSettings.exposureMode != baselineNeutralSettings.exposureMode
            || candidateSettings.rawNoiseReduction != 0
            || candidateSettings.activeAIDenoise
            || captureSharpeningDiffers
            || (requiresOriginal && candidateSettings.lensSettings.isEnabled)
        let refEngine: RenderEngine = (!raster && rawCacheDiffersFromNeutral)
            ? try RenderEngine(gpuMode: gpuMode)
            : activeEngine
        defer { if refEngine !== activeEngine { refEngine.releaseSurfaceCaches() } }
        var cachedOriginal: (key: MacNeutralReferenceKey, frame: RenderedImage)?
        var cachedGeometryRef: (key: MacNeutralReferenceKey, frame: RenderedImage)?
        if requiresOriginal {
            if let orig = try refEngine.render(
                candidateURL,
                settings: baselineNeutralSettings,
                lut: nil,
                edge: nil,
                referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
                includeClipping: false,
                shouldCancel: isCancelled
            ) {
                cachedOriginal = (originalKey, orig)
            }
            if key.usesOriginal {
                return (cachedOriginal?.frame, cachedOriginal, nil)
            }
            guard !isCancelled() else { return (nil, cachedOriginal, nil) }
        }
        let resolved = try refEngine.render(
            candidateURL,
            settings: baselineNeutralGeometrySettings,
            lut: nil,
            edge: nil,
            referenceLongEdge: MacReferenceFramePolicy.longEdgeCap,
            includeClipping: false,
            shouldCancel: isCancelled
        )
        if let resolved { cachedGeometryRef = (key, resolved) }
        return (resolved, cachedOriginal, cachedGeometryRef)
    }
}
