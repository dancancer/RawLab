import RawLabKit
import RawLabNative
import CoreGraphics
import Foundation
import PhotosUI
import SwiftUI
import UIKit

extension RawEditorViewModel {
    var referencePreviewImage: UIImage? {
        get { canvasState.referencePreviewImage }
        set { canvasState.referencePreviewImage = newValue }
    }

    var referenceHDRPresentation: HDRPresentation? {
        get { canvasState.referenceHDRPresentation }
        set { canvasState.referenceHDRPresentation = newValue }
    }

    var referenceHistogram: Sony2FujiProcessor.RGBHistogram? {
        get { canvasState.referenceHistogram }
        set { canvasState.referenceHistogram = newValue }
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

    var referenceDisplayTitle: String {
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

    var isReferenceViewActive: Bool {
        referenceSource != nil
            || referencePreviewImage != nil
            || referenceHDRPresentation != nil
            || referenceHistogram != nil
            || referenceLoading
            || referenceError != nil
    }

    func activeReferenceCandidates(recentPhotos: [RecentPhoto]) -> [RecentPhoto] {
        let currentKey = sourceIdentity?.key
        return recentPhotos.filter { $0.id != currentKey }
    }

    func pinFolderReferencePhoto(
        _ url: URL,
        identity: PhotoIdentity? = nil,
        isRaw: Bool? = nil,
        displayName: String? = nil,
        edge: Int? = nil
    ) {
        let displayURL = displayName.map { URL(fileURLWithPath: $0) } ?? url
        pinReferenceURL(
            url,
            kind: .folderPhoto(displayURL),
            identity: identity,
            isRaw: isRaw,
            readSavedEdits: true,
            releaseTemporaryFile: false,
            edge: edge
        )
    }

    func pinRecentReferencePhoto(
        _ photo: RecentPhoto,
        library: IOSPhotoPreviewLibrary,
        edge: Int? = nil,
        onReady: (() -> Void)? = nil
    ) {
        guard hasImage, !hasAdjustmentDraft else { return }
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        let displayURL = URL(fileURLWithPath: photo.displayName)
        let kind = ReferenceSourceKind.folderPhoto(displayURL)
        referenceSource = kind
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        let sourceRev = sourceRevision

        Task { @MainActor [weak self] in
            guard let self else { return }
            do {
                let resolved = try await library.source(for: photo)
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                let fallbackURL = resolved.file.persistentLocalURL ?? displayURL
                self.renderReferenceURL(
                    fallbackURL,
                    sourceFile: resolved.file,
                    kind: kind,
                    generation: generation,
                    sourceRev: sourceRev,
                    identity: resolved.identity,
                    isRaw: resolved.isRaw,
                    readSavedEdits: true,
                    releaseTemporaryFile: false,
                    edge: edge
                )
                onReady?()
            } catch {
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                self.referenceLoading = false
                self.referenceError = L10n.text("无法加载参考图像")
            }
        }
    }

    func pinExternalReferenceImage(_ url: URL, displayName: String? = nil, releaseAfterRender: Bool = false, edge: Int? = nil) {
        let displayURL = displayName.map { URL(fileURLWithPath: $0) } ?? url
        pinReferenceURL(
            url,
            kind: .externalImage(displayURL),
            identity: nil,
            isRaw: nil,
            readSavedEdits: false,
            releaseTemporaryFile: releaseAfterRender,
            edge: edge
        )
    }

    func pinExternalReference(from item: PhotosPickerItem, edge: Int? = nil, onReady: (() -> Void)? = nil) {
        guard hasImage, !hasAdjustmentDraft else { return }
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        let placeholderKind = ReferenceSourceKind.externalImage(URL(fileURLWithPath: L10n.text("参考图")))
        referenceSource = placeholderKind
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        let sourceRev = sourceRevision

        Task { @MainActor [weak self] in
            guard let self else { return }
            do {
                let imported = try await PhotoImportFile.load(from: item)
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev else {
                    PhotoImportFile.release(imported.url)
                    return
                }
                let kind = ReferenceSourceKind.externalImage(URL(fileURLWithPath: imported.displayName))
                self.referenceSource = kind
                self.renderReferenceURL(
                    imported.url,
                    kind: kind,
                    generation: generation,
                    sourceRev: sourceRev,
                    identity: nil,
                    isRaw: imported.isRaw,
                    readSavedEdits: false,
                    releaseTemporaryFile: true,
                    edge: edge
                )
                onReady?()
            } catch {
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev else { return }
                self.referenceLoading = false
                self.referenceError = L10n.text("无法加载参考图像")
            }
        }
    }

    func pinExternalReference(fromFile url: URL, edge: Int? = nil, onReady: (() -> Void)? = nil) {
        guard hasImage, !hasAdjustmentDraft else { return }
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        let kind = ReferenceSourceKind.externalImage(url)
        referenceSource = kind
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        let sourceRev = sourceRevision

        Task { @MainActor [weak self] in
            guard let self else { return }
            do {
                let imported = try await PhotoImportFile.load(fromFile: url)
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev else {
                    PhotoImportFile.release(imported.url)
                    return
                }
                let resolvedKind = ReferenceSourceKind.externalImage(URL(fileURLWithPath: imported.displayName))
                self.referenceSource = resolvedKind
                self.renderReferenceURL(
                    imported.url,
                    kind: resolvedKind,
                    generation: generation,
                    sourceRev: sourceRev,
                    identity: nil,
                    isRaw: imported.isRaw,
                    readSavedEdits: false,
                    releaseTemporaryFile: true,
                    edge: edge
                )
                onReady?()
            } catch {
                guard self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev else { return }
                self.referenceLoading = false
                self.referenceError = L10n.text("无法加载参考图像")
            }
        }
    }

    func pinSnapshotReference(_ snapshot: EditSnapshotEntry, edge: Int? = nil) {
        guard hasImage, !hasAdjustmentDraft, let sourceFile, let sourceKind else { return }
        let kind = ReferenceSourceKind.snapshot(id: snapshot.snapshotID, name: snapshot.name)
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        referenceSource = kind
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil

        let snapState: PhotoEditState
        do {
            snapState = try snapshot.decodeState(flavor: .ios)
        } catch {
            referenceLoading = false
            referenceError = snapshotErrorMessage(error)
            return
        }

        let sourceRev = sourceRevision
        let targetEdge = edge ?? max(800, previewLongEdge)
        let isRaw = sourceKind == .raw
        let lutURL = snapState.settings.isHDREditing ? nil : self.lutURL(for: snapState.settings)
        let snapGeom = snapState.settings.geometrySettings
        let knownSourceSize = sourceNativeSize

        referenceQueue.async { [weak self] in
            guard let self else { return }
            let renderedResult: Result<(image: UIImage?, hdr: HDRPresentation?, histogram: Sony2FujiProcessor.RGBHistogram?, nativeSize: CGSize?), Error> = sourceFile.withReadAccess { url in
                Result {
                    let refProc = self.ensureReferenceProcessor()
                    var renderSettings = snapState.settings
                    renderSettings.aiDenoiseEnabled = false
                    renderSettings.hdrCameraAIEnabled = false
                    if renderSettings.isHDREditing, let hdr = renderSettings.hdr {
                        let edited = try refProc.processHDR(
                            url: url,
                            settings: hdr.previewSettings(),
                            previewLongEdge: targetEdge,
                            processing: renderSettings.processing,
                            rawDetail: renderSettings.rawDetail,
                            captureSharpening: renderSettings.captureSharpening,
                            proRAWDecodeVersion: renderSettings.proRAWDecodeVersion,
                            cancelled: { false }
                        )
                        let presentation = try HDRPresentation(edited)
                        return (
                            UIImage(cgImage: presentation.sdrImage, scale: 1, orientation: .up),
                            presentation,
                            nil,
                            CGSize(width: edited.outputNativeWidth, height: edited.outputNativeHeight)
                        )
                    } else if isRaw {
                        let out = try refProc.processRaw(
                            url: url,
                            settings: renderSettings,
                            previewLongEdge: CGFloat(targetEdge),
                            lutURL: lutURL,
                            interactive: false,
                            viewportPreview: true
                        )
                        let img = refProc.makeUIImage(from: out.buffer, orientation: out.orientation)
                        let hist = refProc.computeRGBHistogram(from: out.buffer)
                        return (img, nil, hist, out.buffer.nativeSize)
                    } else {
                        let base = try refProc.loadRasterBuffer(url: url, previewLongEdge: targetEdge)
                        let out = try refProc.processBuffer(
                            buffer: base.buffer,
                            settings: renderSettings,
                            previewLongEdge: CGFloat(targetEdge),
                            lutURL: lutURL,
                            interactive: false,
                            viewportPreview: true
                        )
                        let img = refProc.makeUIImage(from: out, orientation: base.orientation)
                        let hist = refProc.computeRGBHistogram(from: out)
                        return (img, nil, hist, out.nativeSize)
                    }
                }
            }
            if case .failure = renderedResult {
                self.referenceProcessor?.clearHDRSessionCache()
                self.referenceProcessor?.clearSurfaceCaches()
                self.referenceProcessor = nil
            }
            self.resultDelivery { [weak self] in
                guard let self,
                      self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                self.referenceLoading = false
                switch renderedResult {
                case .success(let output):
                    self.referencePreviewImage = output.image
                    self.referenceHDRPresentation = output.hdr
                    self.referenceHistogram = output.histogram
                    self.referenceGeometrySettings = snapGeom
                    if let knownSourceSize {
                        self.referenceSourceSize = knownSourceSize
                    } else if let nativeSize = output.nativeSize {
                        self.referenceSourceSize = GeometryCoordinateMapper.inferSourceSize(
                            outputSize: nativeSize,
                            geometry: snapGeom
                        )
                    } else if let cg = output.hdr?.sdrImage ?? output.image?.cgImage {
                        self.referenceSourceSize = GeometryCoordinateMapper.inferSourceSize(
                            outputSize: CGSize(width: cg.width, height: cg.height),
                            geometry: snapGeom
                        )
                    }
                case .failure(let error):
                    self.evictCurrentReferenceSamplerCache()
                    self.referencePreviewImage = nil
                    self.referenceHDRPresentation = nil
                    self.referenceHistogram = nil
                    self.referenceError = error.localizedDescription
                }
            }
        }
    }

    private func pinReferenceURL(
        _ url: URL,
        kind: ReferenceSourceKind,
        identity: PhotoIdentity?,
        isRaw: Bool?,
        readSavedEdits: Bool,
        releaseTemporaryFile: Bool,
        edge: Int?
    ) {
        guard hasImage, !hasAdjustmentDraft else {
            if releaseTemporaryFile { PhotoImportFile.release(url) }
            return
        }
        evictCurrentReferenceSamplerCache()
        let generation = UUID()
        referenceRenderGeneration = generation
        referenceSource = kind
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = true
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        renderReferenceURL(
            url,
            kind: kind,
            generation: generation,
            sourceRev: sourceRevision,
            identity: identity,
            isRaw: isRaw,
            readSavedEdits: readSavedEdits,
            releaseTemporaryFile: releaseTemporaryFile,
            edge: edge
        )
    }

    private func renderReferenceURL(
        _ url: URL,
        sourceFile: PhotoSourceFile? = nil,
        kind: ReferenceSourceKind,
        generation: UUID,
        sourceRev: UUID,
        identity: PhotoIdentity?,
        isRaw: Bool?,
        readSavedEdits: Bool,
        releaseTemporaryFile: Bool,
        edge: Int?
    ) {
        let targetEdge = edge ?? max(800, previewLongEdge)
        let store = readSavedEdits ? editPersistence : nil
        let availableLUTMap = lutMap

        referenceQueue.async { [weak self] in
            defer {
                if releaseTemporaryFile {
                    PhotoImportFile.release(url)
                }
            }
            guard let self else { return }

            let executeRender: (URL) -> Result<(image: UIImage?, hdr: HDRPresentation?, histogram: Sony2FujiProcessor.RGBHistogram?), Error> = { scopedURL in
                Result {
                    let refProc = self.ensureReferenceProcessor()
                    let resolvedIsRaw = isRaw ?? Self.isLikelyRawURL(scopedURL)
                    let resolvedIdentity = readSavedEdits ? (identity ?? (try? PhotoIdentity.fallback(for: scopedURL))) : nil
                    let isX3f = resolvedIsRaw && scopedURL.pathExtension.lowercased() == "x3f"
                    let savedState = resolvedIdentity.flatMap { try? store?.readState(for: $0, isX3f: isX3f).state }
                    var refSettings = try savedState?.settings ?? refProc.defaultSettings(for: scopedURL, isRaw: resolvedIsRaw)
                    refSettings.aiDenoiseEnabled = false
                    refSettings.hdrCameraAIEnabled = false

                    let hdrInfo: HDRSourceInfo? = resolvedIsRaw
                        ? (try? HDRSourceInfo.probeRAW(scopedURL, processing: refSettings.processing.core))
                        : (try? HDRSourceInfo.probe(scopedURL))
                    if savedState == nil && !resolvedIsRaw && hdrInfo != nil {
                        refSettings.hdr = HDRSettings()
                    }
                    if refSettings.isHDREditing, let hdr = refSettings.hdr {
                        let edited = try refProc.processHDR(
                            url: scopedURL,
                            settings: hdr.previewSettings(),
                            previewLongEdge: targetEdge,
                            processing: refSettings.processing,
                            rawDetail: refSettings.rawDetail,
                            captureSharpening: refSettings.captureSharpening,
                            proRAWDecodeVersion: refSettings.proRAWDecodeVersion,
                            cancelled: { false }
                        )
                        let presentation = try HDRPresentation(edited)
                        return (
                            UIImage(cgImage: presentation.sdrImage, scale: 1, orientation: .up),
                            presentation,
                            nil
                        )
                    }

                    let lutURL = Self.resolveReferenceLUTURL(for: refSettings, lutMap: availableLUTMap)
                    if resolvedIsRaw {
                        let out = try refProc.processRaw(
                            url: scopedURL,
                            settings: refSettings,
                            previewLongEdge: CGFloat(targetEdge),
                            lutURL: lutURL,
                            interactive: false,
                            viewportPreview: true
                        )
                        let img = refProc.makeUIImage(from: out.buffer, orientation: out.orientation)
                        let hist = refProc.computeRGBHistogram(from: out.buffer)
                        return (img, nil, hist)
                    } else {
                        let base = try refProc.loadRasterBuffer(url: scopedURL, previewLongEdge: targetEdge)
                        let out = try refProc.processBuffer(
                            buffer: base.buffer,
                            settings: refSettings,
                            previewLongEdge: CGFloat(targetEdge),
                            lutURL: lutURL,
                            interactive: false,
                            viewportPreview: true
                        )
                        let img = refProc.makeUIImage(from: out, orientation: base.orientation)
                        let hist = refProc.computeRGBHistogram(from: out)
                        return (img, nil, hist)
                    }
                }
            }

            let result: Result<(image: UIImage?, hdr: HDRPresentation?, histogram: Sony2FujiProcessor.RGBHistogram?), Error>
            if let sourceFile {
                result = sourceFile.withReadAccess { scopedURL in
                    executeRender(scopedURL)
                }
            } else {
                let access = url.startAccessingSecurityScopedResource()
                defer { if access { url.stopAccessingSecurityScopedResource() } }
                result = executeRender(url)
            }

            if case .failure = result {
                self.referenceProcessor?.clearHDRSessionCache()
                self.referenceProcessor?.clearSurfaceCaches()
                self.referenceProcessor = nil
            }

            self.resultDelivery { [weak self] in
                guard let self,
                      self.referenceRenderGeneration == generation,
                      self.sourceRevision == sourceRev,
                      self.referenceSource == kind else { return }
                self.referenceLoading = false
                switch result {
                case .success(let output):
                    self.referencePreviewImage = output.image
                    self.referenceHDRPresentation = output.hdr
                    self.referenceHistogram = output.histogram
                case .failure(let error):
                    self.evictCurrentReferenceSamplerCache()
                    self.referencePreviewImage = nil
                    self.referenceHDRPresentation = nil
                    self.referenceHistogram = nil
                    self.referenceError = error.localizedDescription
                }
            }
        }
    }

    /// 仅释放参考图渲染器占用的原生内存，保留当前参考图来源与预览画面；下次需要时由 `ensureReferenceProcessor` 重建。
    func releaseReferenceProcessorForMemory() {
        referenceQueue.async { [weak self] in
            self?.referenceProcessor?.clearHDRSessionCache()
            self?.referenceProcessor?.clearSurfaceCaches()
            self?.referenceProcessor = nil
        }
    }

    func clearReferenceView(evictCache: Bool = true) {
        referenceRenderGeneration = UUID()
        evictCurrentReferenceSamplerCache()
        referenceSource = nil
        referencePreviewImage = nil
        referenceHDRPresentation = nil
        referenceHistogram = nil
        referenceLoading = false
        referenceError = nil
        referenceGeometrySettings = nil
        referenceSourceSize = nil
        if evictCache {
            referenceQueue.async { [weak self] in
                self?.referenceProcessor?.clearHDRSessionCache()
                self?.referenceProcessor?.clearSurfaceCaches()
                self?.referenceProcessor = nil
            }
        }
    }

    private func evictCurrentReferenceSamplerCache() {
        if let cg = referenceHDRPresentation?.sdrImage ?? referencePreviewImage?.cgImage {
            InspectionSamplerCache.shared.evict(cg)
        }
    }

    private func ensureReferenceProcessor() -> Sony2FujiProcessor {
        if let existing = referenceProcessor {
            return existing
        }
        let created = Sony2FujiProcessor()
        referenceProcessor = created
        return created
    }

    private static func isLikelyRawURL(_ url: URL) -> Bool {
        let ext = url.pathExtension.lowercased()
        let rawExtensions: Set<String> = [
            "3fr", "arq", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff",
            "iiq", "kdc", "mos", "mrw", "nef", "nrw", "orf", "pef", "raf", "raw",
            "rw2", "rwl", "sr2", "srf", "srw", "x3f"
        ]
        var kind = SONY2FUJI_FILE_KIND_UNKNOWN
        if url.path.withCString({ sony2fuji_detect_file_kind($0, nil, nil, &kind, nil) }) == SONY2FUJI_STATUS_OK,
           kind != SONY2FUJI_FILE_KIND_UNKNOWN {
            return kind == SONY2FUJI_FILE_KIND_RAW
        }
        if rawExtensions.contains(ext) { return true }
        let probed = url.path.withCString { rawlab_probe_raw_file($0) }
        return probed == RAWLAB_FILE_SONY_RAW || probed == RAWLAB_FILE_RAW
    }

    private static func resolveReferenceLUTURL(for settings: RawSettings, lutMap: [String: LUTReference]) -> URL? {
        if settings.isHDREditing { return nil }
        if let id = settings.masterRecipeID {
            return MasterRecipe.recipe(for: id)?.lutURL(forSettingsVersion: settings.recipeSettingsVersion)
        }
        guard let lutID = settings.lutID else { return nil }
        if lutID.hasPrefix("recipe-lut:") {
            return MasterRecipe.recipe(for: String(lutID.dropFirst("recipe-lut:".count)))?.legacyLutURL()
        }
        guard let url = lutMap[lutID]?.sourceURL, FileManager.default.isReadableFile(atPath: url.path) else {
            return nil
        }
        return url
    }
}
