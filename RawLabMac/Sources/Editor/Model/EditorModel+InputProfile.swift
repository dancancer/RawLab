import RawLabKit
import RawLabNative
import AppKit
import Foundation
import UniformTypeIdentifiers

extension EditorModel {
    var dngEmbeddedProfiles: [DngEmbeddedProfileEntry] {
        get { documentState.dngEmbeddedProfiles }
        set { documentState.dngEmbeddedProfiles = newValue }
    }
    var importedInputProfiles: [StoredCameraInputProfileRecord] {
        get { documentState.importedInputProfiles }
        set { documentState.importedInputProfiles = newValue }
    }
    var inputProfileError: String? {
        get { documentState.inputProfileError }
        set { documentState.inputProfileError = newValue }
    }
    var showsCameraInputProfileControls: Bool {
        EditorAdjustmentRules.showsCameraInputProfileControls(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            sourceSupportsInputProfile: effectiveRawSourceSupportsDetail
        )
    }
    var canEditCameraInputProfile: Bool {
        EditorAdjustmentRules.canEditCameraInputProfile(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            locked: geometryDraft != nil || exporting || aiState.isRunning,
            sourceSupportsInputProfile: effectiveRawSourceSupportsDetail
        )
    }
    var inputProfileMissing: Bool {
        documentState.inputProfileMissing
    }

    func refreshInputProfileStatus() {
        guard !settings.isHDREditing, settings.processing.supportsRawFrontEndV4,
              let ip = settings.inputProfile, ip.source == .dcpFile else {
            documentState.inputProfileMissing = false
            return
        }
        let rev = sourceRevision
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let isMissing = CameraInputProfileLibrary.resolveURLIfValid(for: ip) == nil
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == rev, self.settings.inputProfile == ip else { return }
                self.documentState.inputProfileMissing = isMissing
            }
        }
    }

    func refreshInputProfileOptions(force: Bool = false) {
        refreshInputProfileStatus()
        guard let url = file, !RenderEngine.isRasterInput(url), !RenderEngine.isX3fInput(url) else {
            dngEmbeddedProfiles = []
            importedInputProfiles = []
            documentState.inputProfileCatalogRevision = nil
            return
        }
        let rev = sourceRevision
        if !force, documentState.inputProfileCatalogRevision == rev { return }
        documentState.inputProfileCatalogRevision = rev
        let detected = PhotoInputClassification.detect(url)
        let isDng = detected?.container == .dng ||
            (detected == nil && url.pathExtension.lowercased() == "dng")
        let currentCamera = settings.inputProfile?.uniqueCameraModel
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let dngList: [DngEmbeddedProfileEntry] = isDng
                ? ((try? CameraInputProfileBridge.listDngEmbeddedProfiles(dngURL: url)) ?? [])
                : []
            let cameraModel = dngList.first?.uniqueCameraModel.isEmpty == false
                ? dngList.first?.uniqueCameraModel
                : currentCamera
            let imported = CameraInputProfileStore.listImportedProfiles(matchingCameraModel: cameraModel)
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == rev else { return }
                self.dngEmbeddedProfiles = dngList
                self.importedInputProfiles = imported
            }
        }
    }

    func selectEmbeddedMatrixInputProfile() {
        guard canEditCameraInputProfile else { return }
        inputProfileError = nil
        guard settings.inputProfile != nil else { return }
        var next = settings
        next.inputProfile = nil
        settings = next
        refreshInputProfileStatus()
    }

    func selectDngEmbeddedInputProfile(index: Int) {
        guard canEditCameraInputProfile,
              let entry = dngEmbeddedProfiles.first(where: { $0.dngProfileIndex == index }) else { return }
        inputProfileError = nil
        let existing = settings.inputProfile
        var next = settings
        next.inputProfile = CameraInputProfileSettings(
            source: .dngEmbedded,
            sha256: entry.sha256.isEmpty ? nil : entry.sha256,
            dngProfileIndex: entry.dngProfileIndex,
            profileName: entry.profileName.isEmpty ? nil : entry.profileName,
            uniqueCameraModel: entry.uniqueCameraModel.isEmpty ? nil : entry.uniqueCameraModel,
            hueSatMap: existing?.hueSatMap ?? true,
            lookTable: existing?.lookTable ?? true,
            toneCurve: existing?.toneCurve ?? false
        )
        settings = next
        refreshInputProfileStatus()
    }

    func selectImportedInputProfile(_ record: StoredCameraInputProfileRecord) {
        guard canEditCameraInputProfile, let file else { return }
        inputProfileError = nil
        let url = CameraInputProfileStore.assetURL(forSHA256: record.sha256)
        do {
            let info = try CameraInputProfileBridge.probe(dcpURL: url, rawURL: file)
            guard info.matchesRaw else {
                let code = info.rawErrorCode == .ok ? CameraInputProfileErrorCode.cameraModelMismatch : info.rawErrorCode
                inputProfileError = CameraInputProfileStoreError.incompatible(code).localizedMessage
                return
            }
            let existing = settings.inputProfile
            var next = settings
            next.inputProfile = CameraInputProfileSettings(
                source: .dcpFile,
                sha256: record.sha256,
                dngProfileIndex: nil,
                profileName: record.displayName,
                uniqueCameraModel: record.uniqueCameraModel.isEmpty ? nil : record.uniqueCameraModel,
                hueSatMap: existing?.hueSatMap ?? true,
                lookTable: existing?.lookTable ?? true,
                toneCurve: existing?.toneCurve ?? false
            )
            settings = next
        } catch let error as CameraInputProfileStoreError {
            inputProfileError = error.localizedMessage
        } catch {
            inputProfileError = CameraInputProfileStoreError.probeFailed(.malformed).localizedMessage
        }
    }

    func importCameraInputProfilePanel() {
        guard canEditCameraInputProfile, let file else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("选择相机 DCP 配置文件")
        if let dcpType = UTType(filenameExtension: "dcp", conformingTo: .data) {
            panel.allowedContentTypes = [dcpType]
        }
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let selectedURL = panel.url else { return }
        importCameraInputProfile(from: selectedURL, for: file)
    }

    func importCameraInputProfile(from sourceURL: URL, for rawURL: URL) {
        inputProfileError = nil
        do {
            let installed = try CameraInputProfileStore.install(from: sourceURL, matchingRawURL: rawURL)
            var next = settings
            next.inputProfile = installed.settings
            settings = next
            refreshInputProfileOptions(force: true)
        } catch let error as CameraInputProfileStoreError {
            inputProfileError = error.localizedMessage
        } catch {
            inputProfileError = CameraInputProfileStoreError.ioFailed.localizedMessage
        }
    }

    func setInputProfileHueSatMap(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.hueSatMap != on else { return }
        ip.hueSatMap = on
        var next = settings
        next.inputProfile = ip
        settings = next
    }

    func setInputProfileLookTable(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.lookTable != on else { return }
        ip.lookTable = on
        var next = settings
        next.inputProfile = ip
        settings = next
    }

    func setInputProfileToneCurve(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.toneCurve != on else { return }
        ip.toneCurve = on
        var next = settings
        next.inputProfile = ip
        settings = next
    }
}
