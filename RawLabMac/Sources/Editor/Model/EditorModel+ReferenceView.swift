import RawLabKit
import RawLabNative
import AppKit
import Foundation
import UniformTypeIdentifiers

extension EditorModel {
    var referenceFrame: RenderedImage? {
        get { canvasState.referenceFrame }
        set { canvasState.referenceFrame = newValue }
    }

    var referenceSource: ReferenceSourceKind? {
        get { canvasState.referenceSource }
        set { canvasState.referenceSource = newValue }
    }

    var referenceLoading: Bool {
        get { canvasState.referenceLoading }
        set { canvasState.referenceLoading = newValue }
    }

    var referenceError: String? {
        get { canvasState.referenceError }
        set { canvasState.referenceError = newValue }
    }

    var referenceGeometrySettings: GeometrySettings? {
        get { canvasState.referenceGeometrySettings }
        set { canvasState.referenceGeometrySettings = newValue }
    }

    var referenceSourceSize: CGSize? {
        get { canvasState.referenceSourceSize }
        set { canvasState.referenceSourceSize = newValue }
    }

    var pinejayReference: PinejayReferenceContext? {
        get { canvasState.pinejayReference }
        set { canvasState.pinejayReference = newValue }
    }

    var isPinejayReferenceActive: Bool {
        guard let ref = pinejayReference,
              case .externalImage(let url) = referenceSource else {
            return false
        }
        return url.standardizedFileURL == ref.cachedURL.standardizedFileURL
    }

    var referenceDisplayTitle: String {
        if let ref = pinejayReference,
           case .externalImage(let url) = referenceSource,
           url.standardizedFileURL == ref.cachedURL.standardizedFileURL {
            return ref.displayLabel
        }
        switch referenceSource {
        case .folderPhoto(let url):
            return L10n.format("参考 · %@", url.lastPathComponent)
        case .externalImage(let url):
            return L10n.format("外部参考 · %@", url.lastPathComponent)
        case .snapshot(_, let name):
            return L10n.format("快照 · %@", name)
        case nil:
            return L10n.text("参考图")
        }
    }

    func activeFolderReferenceCandidates(folderPhotos: [URL]? = nil) -> [URL] {
        guard let file, activeRemotePhoto == nil else { return [] }
        let currentPath = file.resolvingSymlinksInPath().standardizedFileURL.path
        let candidates: [URL]
        if let folderPhotos, !folderPhotos.isEmpty {
            candidates = folderPhotos
        } else {
            let folder = file.deletingLastPathComponent().standardizedFileURL
            let folderPath = folder.path
            let modified = (try? FileManager.default.attributesOfItem(atPath: folderPath))?[.modificationDate] as? Date
            if let cached = cachedFolderReferenceCandidates,
               cached.folderPath == folderPath,
               cached.modified == modified {
                candidates = cached.photos
            } else {
                let photos = (try? DirectoryContents.read(folder).photos) ?? []
                cachedFolderReferenceCandidates = (folderPath, modified, photos)
                candidates = photos
            }
        }
        return candidates.filter {
            $0.resolvingSymlinksInPath().standardizedFileURL.path != currentPath
        }
    }

    func openExternalReferencePanel() {
        guard file != nil, geometryDraft == nil, !exporting else { return }
        let panel = NSOpenPanel()
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.title = L10n.text("选择外部参考图像")
        panel.allowedContentTypes = DirectoryContents.supportedExtensions.compactMap {
            UTType(filenameExtension: $0)
        }
        if panel.runModal() == .OK, let url = panel.url {
            pinExternalReferenceImage(url)
        }
    }

    func pinFolderReferencePhoto(_ url: URL, edge: Int? = nil) {
        clearPinejayReferenceMetadata()
        pinReferencePhoto(url, kind: .folderPhoto(url), readSavedEdits: true, edge: edge)
    }

    func pinExternalReferenceImage(_ url: URL, edge: Int? = nil) {
        clearPinejayReferenceMetadata()
        pinReferencePhoto(url, kind: .externalImage(url), readSavedEdits: false, edge: edge)
    }

    func pinPinejayReference(_ context: PinejayReferenceContext, edge: Int? = nil) {
        guard file != nil, geometryDraft == nil else { return }
        pinejayReference = context
        pinReferencePhoto(context.cachedURL, kind: .externalImage(context.cachedURL), readSavedEdits: false, edge: edge)
    }

    private func clearPinejayReferenceMetadata() {
        if pinejayReference != nil {
            pinejayReference = nil
            onPinejayReferenceCleared?()
        }
    }

    func pinSnapshotReference(_ snapshot: EditSnapshotEntry, edge: Int? = nil) {
        guard let file, geometryDraft == nil else { return }
        clearPinejayReferenceMetadata()
        let kind = ReferenceSourceKind.snapshot(id: snapshot.snapshotID, name: snapshot.name)
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        referenceSource = kind
        referenceFrame = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil

        let snapState: PhotoEditState
        do {
            snapState = try snapshot.decodeState(flavor: .mac)
        } catch {
            referenceLoading = false
            referenceError = snapshotErrorMessage(error)
            return
        }

        let sourceRev = sourceRevision
        let targetEdge = edge ?? max(800, renderPreviewLongEdge)
        let gpuMode = desiredEngineGPUMode
        let availableFilms = films
        let snapGeom = snapState.settings.geometrySettings
        let knownSourceSize = effectiveInspectionSourceSize

        referenceQueue.async { [weak self] in
            guard let self else { return }
            let result = Result<RenderedImage?, Error> {
                let activeEngine = try self.ensureReferenceEngine(gpuMode: gpuMode)
                var renderSettings = snapState.settings
                if renderSettings.isHDREditing {
                    renderSettings.hdr = renderSettings.hdr?.previewSettings()
                }
                let lutURL = renderSettings.isHDREditing ? nil :
                    (renderSettings.masterRecipe?.lutURL(forSettingsVersion: renderSettings.recipeSettingsVersion) ??
                     availableFilms.first(where: { $0.id == snapState.filmID || "builtin:\($0.url.lastPathComponent)" == snapState.filmID })?.url)
                do {
                    return try activeEngine.render(
                        file,
                        settings: renderSettings,
                        lut: lutURL,
                        edge: targetEdge,
                        output: nil,
                        interactive: false,
                        viewportPreview: true,
                        includeClipping: false
                    )
                } catch let error as RenderError {
                    if case .aiNotReady = error {
                        renderSettings.aiDenoiseEnabled = false
                        renderSettings.hdrCameraAIEnabled = false
                        return try activeEngine.render(
                            file,
                            settings: renderSettings,
                            lut: lutURL,
                            edge: targetEdge,
                            output: nil,
                            interactive: false,
                            viewportPreview: true,
                            includeClipping: false
                        )
                    }
                    throw error
                }
            }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                self.referenceLoading = false
                switch result {
                case .success(let rendered):
                    self.referenceFrame = rendered
                    self.referenceGeometrySettings = snapGeom
                    if let knownSourceSize {
                        self.referenceSourceSize = knownSourceSize
                    } else if let rendered {
                        let outSize = CGSize(
                            width: CGFloat(rendered.nativeWidth ?? rendered.pixelWidth),
                            height: CGFloat(rendered.nativeHeight ?? rendered.pixelHeight)
                        )
                        self.referenceSourceSize = GeometryCoordinateMapper.inferSourceSize(
                            outputSize: outSize,
                            geometry: snapGeom
                        )
                    }
                case .failure(let error):
                    self.referenceError = error.localizedDescription
                }
            }
        }
    }

    private func pinReferencePhoto(
        _ url: URL,
        kind: ReferenceSourceKind,
        readSavedEdits: Bool,
        edge: Int?
    ) {
        guard file != nil, geometryDraft == nil else { return }
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        referenceSource = kind
        referenceFrame = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil

        let sourceRev = sourceRevision
        let targetEdge = edge ?? max(800, renderPreviewLongEdge)
        let gpuMode = desiredEngineGPUMode
        let store = readSavedEdits ? editStore : nil
        let availableFilms = films
        let probeHDR = probeHDRSource

        referenceQueue.async { [weak self] in
            guard let self else { return }
            let access = url.startAccessingSecurityScopedResource()
            defer { if access { url.stopAccessingSecurityScopedResource() } }

            let result = Result<RenderedImage?, Error> {
                let info = try? probeHDR(url, {})
                let savedState = readSavedEdits ? (try? store?.readState(for: url).state) : nil
                var refSettings = try savedState?.settings ?? RenderEngine.defaultSettings(
                    for: url,
                    sourceIsHDR: info != nil
                )
                refSettings.aiDenoiseEnabled = false
                refSettings.hdrCameraAIEnabled = false
                if refSettings.isHDREditing {
                    refSettings.hdr = refSettings.hdr?.previewSettings()
                }
                let lutURL = refSettings.isHDREditing ? nil :
                    (refSettings.masterRecipe?.lutURL(forSettingsVersion: refSettings.recipeSettingsVersion) ??
                     availableFilms.first(where: { $0.id == savedState?.filmID || "builtin:\($0.url.lastPathComponent)" == savedState?.filmID })?.url)
                let activeEngine = try self.ensureReferenceEngine(gpuMode: gpuMode)
                return try activeEngine.render(
                    url,
                    settings: refSettings,
                    lut: lutURL,
                    edge: targetEdge,
                    output: nil,
                    interactive: false,
                    viewportPreview: true,
                    includeClipping: false
                )
            }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                self.referenceLoading = false
                switch result {
                case .success(let rendered):
                    self.referenceFrame = rendered
                case .failure(let error):
                    self.referenceError = error.localizedDescription
                }
            }
        }
    }

    func clearReferenceView(evictCache: Bool = true) {
        referenceRenderGeneration = UUID()
        evictCurrentReferenceSamplerCache()
        clearPinejayReferenceMetadata()
        referenceSource = nil
        referenceFrame = nil
        referenceLoading = false
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        if evictCache {
            referenceQueue.async { [weak self] in
                self?.referenceEngine?.releaseSurfaceCaches()
                self?.referenceEngine = nil
            }
        }
    }

    private func evictCurrentReferenceSamplerCache() {
        if let image = referenceFrame?.hdr?.sdrImage ?? referenceFrame?.image {
            InspectionSamplerCache.shared.evict(image)
        }
    }

    private func ensureReferenceEngine(gpuMode: sony2fuji_gpu_mode) throws -> RenderEngine {
        if let existing = referenceEngine, existing.currentGPUMode == gpuMode {
            return existing
        }
        let created = try RenderEngine(gpuMode: gpuMode)
        referenceEngine = created
        return created
    }
}
