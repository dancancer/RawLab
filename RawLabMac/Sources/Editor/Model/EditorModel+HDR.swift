import RawLabKit
import Foundation

extension EditorModel {
    func referenceSource(_ url: URL) -> MacReferenceSource {
        let standardized = url.standardizedFileURL
        let attributes = try? FileManager.default.attributesOfItem(atPath: standardized.path)
        let modified = attributes?[.modificationDate] as? Date
        let size = (attributes?[.size] as? NSNumber)?.uint64Value
        let fileNumber = (attributes?[.systemFileNumber] as? NSNumber)?.uint64Value ?? 0
        if let cached = cachedReferenceSource,
           cached.url == standardized,
           cached.modified == modified,
           cached.size == size,
           cached.fileNumber == fileNumber {
            return cached
        }
        let fresh = MacReferenceSource(
            url: standardized,
            modified: modified,
            size: size,
            fileNumber: fileNumber,
            raster: RenderEngine.isRasterInput(standardized),
            hdrFingerprint: (try? probeHDRSource(standardized, {}))?.fingerprint
        )
        cachedReferenceSource = fresh
        return fresh
    }
    func setHDREditing(_ enabled: Bool) {
        guard sourceIsHDR || sourceSupportsCameraHDR, enabled != settings.isHDREditing, canExport, let file else { return }
        do {
            var candidate=try settings.withHDRMode(enabled,sourceIsHDR:sourceIsHDR,
                cameraRAW:sourceSupportsCameraHDR)
            if enabled, sourceSupportsCameraHDR, try HDRSourceInfo.probeRAW(file)?.isProRAW == true {
                candidate.proRAWDecodeVersion = try HDRSourceInfo.validatedProRAWDecodeVersion(settings.proRAWDecodeVersion)
            }
            guard saveEdits() else { return }
            let snapshot=editState(settings:candidate)
            if enabled && sourceSupportsCameraHDR {
                preflightCameraHDR(file, snapshot: snapshot)
            } else {
                activateHDRMode(snapshot)
            }
        } catch { self.error=error.localizedDescription }
    }

    func applyHDRCameraDevelopment(_ development: HDRCameraDevelopmentSettings) {
        guard settings.isHDREditing, sourceIsBayerHDR, canApplyHDRCameraDevelopment, let file, let hdr = settings.hdr,
              development.isValid, development != hdr.cameraDevelopmentSettings,
              saveEdits() else { return }
        var candidate = settings
        candidate.hdr?.cameraDevelopmentSettings = development
        if development.fbddLevel != 0 || development.cameraProfile != nil { candidate.hdrCameraAIEnabled = false }
        preflightCameraHDR(file, snapshot: editState(settings: candidate))
    }

    private func preflightCameraHDR(_ url: URL, snapshot: MacPhotoEditState) {
        let opening = pendingOpenID
        let previous = editState(settings: settings)
        let edge = renderPreviewLongEdge
        let gpuMode = desiredEngineGPUMode
        importing = true
        queue.async { [weak self] in
            let validation = Result {
                let engine = try RenderEngine(gpuMode: gpuMode)
                var development = snapshot.settings
                development.hdrCameraAIEnabled = false
                _ = try engine.render(url, settings: development, lut: nil, edge: edge)
            }
            DispatchQueue.main.async {
                guard let self, self.file == url, self.pendingOpenID == opening else { return }
                self.importing = false
                guard self.editState(settings: self.settings) == previous else { return }
                switch validation {
                case .success: self.activateHDRMode(snapshot)
                case .failure(let error): self.error = error.localizedDescription
                }
            }
        }
    }

    private func activateHDRMode(_ snapshot: MacPhotoEditState) {
        guard commitAdjustment(snapshot) else { return }
        clearReferenceView(evictCache: true)
        resetAITask(); cancelHSLTarget(); cancelCurveTarget()
        restoreAdjustmentState(snapshot)
        dirty = false
        editRevision = UUID()
        reloadEditSnapshots()
        normalizeAdjustmentNavigation()
        if inspectorExpansionMode.allowsToolCoExpansion {
            var nav = adjustmentNavigation
            var expansion = inspectorExpansion
            expansion.ensureToolExpanded(.exposure, navigation: &nav, isHDREditing: settings.isHDREditing)
            expansion.normalize(navigation: &nav, isHDREditing: settings.isHDREditing)
            inspectorExpansion = expansion
            adjustmentNavigation = nav
        } else {
            adjustmentNavigation.selectTool(.exposure)
        }
        cancelInactiveCanvasProbes()
        schedule(forceExact: true)
    }
}
