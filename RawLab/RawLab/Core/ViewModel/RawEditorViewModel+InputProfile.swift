import Foundation
import RawLabKit
import RawLabNative

extension RawEditorViewModel {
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

    var inputProfileMissing: Bool {
        get { documentState.inputProfileMissing }
        set { documentState.inputProfileMissing = newValue }
    }

    var isImportingInputProfile: Bool {
        get { documentState.isImportingInputProfile }
        set { documentState.isImportingInputProfile = newValue }
    }

    var inputProfileCatalogRevision: UUID? {
        get { documentState.inputProfileCatalogRevision }
        set { documentState.inputProfileCatalogRevision = newValue }
    }

    func refreshInputProfileStatus(settings: RawSettings) {
        inputProfileStatusEpoch &+= 1
        let epoch = inputProfileStatusEpoch
        guard !settings.isHDREditing,
              settings.processing.supportsRawFrontEndV4,
              let profile = settings.inputProfile,
              profile.source == .dcpFile else {
            inputProfileMissing = false
            return
        }
        let rev = sourceRevision
        let directory = processor.inputProfileDirectory
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let isMissing = CameraInputProfileLibrary.resolveURLIfValid(for: profile, in: directory) == nil
            self?.resultDelivery { [weak self] in
                guard let self,
                      self.sourceRevision == rev,
                      self.inputProfileStatusEpoch == epoch else { return }
                self.inputProfileMissing = isMissing
            }
        }
    }

    func refreshInputProfileOptions(settings: RawSettings, force: Bool = false) {
        refreshInputProfileStatus(settings: settings)
        guard sourceKind == .raw, !sourceIsX3f, let sourceFile else {
            dngEmbeddedProfiles = []
            importedInputProfiles = []
            inputProfileCatalogRevision = nil
            return
        }
        let rev = sourceRevision
        if !force && inputProfileCatalogRevision == rev { return }
        inputProfileCatalogRevision = rev
        let displayName = sourceDisplayName
        let directory = processor.inputProfileDirectory
        let currentCamera = settings.inputProfile?.uniqueCameraModel
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let (dngList, imported) = sourceFile.withReadAccess { url -> ([DngEmbeddedProfileEntry], [StoredCameraInputProfileRecord]) in
                let isDng = url.pathExtension.lowercased() == "dng" ||
                    displayName.map { URL(fileURLWithPath: $0).pathExtension.lowercased() == "dng" } == true
                let embedded = isDng ? ((try? CameraInputProfileBridge.listDngEmbeddedProfiles(dngURL: url)) ?? []) : []
                let cameraModel = (embedded.first?.uniqueCameraModel.isEmpty == false)
                    ? embedded.first?.uniqueCameraModel
                    : currentCamera
                let list = CameraInputProfileStore.listImportedProfiles(
                    matchingCameraModel: cameraModel,
                    in: directory
                )
                return (embedded, list)
            }
            self?.resultDelivery { [weak self] in
                guard let self, self.sourceRevision == rev else { return }
                self.dngEmbeddedProfiles = dngList
                self.importedInputProfiles = imported
            }
        }
    }

    func selectImportedInputProfile(
        _ record: StoredCameraInputProfileRecord,
        currentSettings: RawSettings,
        apply: @escaping (CameraInputProfileSettings) -> Void
    ) {
        guard let sourceFile else { return }
        let rev = sourceRevision
        let directory = processor.inputProfileDirectory
        let assetURL = CameraInputProfileStore.assetURL(forSHA256: record.sha256, in: directory)
        inputProfileError = nil
        isImportingInputProfile = true
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result: Result<CameraInputProfileProbeInfo, Error> = sourceFile.withReadAccess { rawURL in
                Result { try CameraInputProfileBridge.probe(dcpURL: assetURL, rawURL: rawURL) }
            }
            self?.resultDelivery { [weak self] in
                guard let self, self.sourceRevision == rev else { return }
                self.isImportingInputProfile = false
                switch result {
                case .success(let info):
                    guard info.matchesRaw else {
                        let code = info.rawErrorCode == .ok ? CameraInputProfileErrorCode.cameraModelMismatch : info.rawErrorCode
                        self.inputProfileError = CameraInputProfileStoreError.incompatible(code).localizedMessage
                        return
                    }
                    let profile = CameraInputProfileSettings(
                        source: .dcpFile,
                        sha256: record.sha256,
                        dngProfileIndex: nil,
                        profileName: info.profileName.isEmpty ? record.profileName : info.profileName,
                        uniqueCameraModel: info.uniqueCameraModel.isEmpty ? record.uniqueCameraModel : info.uniqueCameraModel,
                        hueSatMap: currentSettings.inputProfile?.hueSatMap ?? true,
                        lookTable: currentSettings.inputProfile?.lookTable ?? true,
                        toneCurve: currentSettings.inputProfile?.toneCurve ?? false
                    )
                    self.inputProfileError = nil
                    self.inputProfileMissing = false
                    apply(profile)
                    if profile == currentSettings.inputProfile {
                        var nextSettings = currentSettings
                        nextSettings.inputProfile = profile
                        self.reloadAfterInputProfileRestored(settings: nextSettings)
                    }
                case .failure(let error as CameraInputProfileStoreError):
                    self.inputProfileError = error.localizedMessage
                case .failure:
                    self.inputProfileError = CameraInputProfileStoreError.ioFailed.localizedMessage
                }
            }
        }
    }

    func importCameraInputProfile(
        from sourceURL: URL,
        currentSettings: RawSettings,
        apply: @escaping (CameraInputProfileSettings) -> Void
    ) {
        guard let sourceFile else { return }
        let rev = sourceRevision
        let directory = processor.inputProfileDirectory
        isImportingInputProfile = true
        inputProfileError = nil
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let result: Result<(settings: CameraInputProfileSettings, info: CameraInputProfileProbeInfo), Error> = sourceFile.withReadAccess { rawURL in
                Result {
                    try CameraInputProfileStore.install(
                        from: sourceURL,
                        matchingRawURL: rawURL,
                        in: directory
                    )
                }
            }
            self?.resultDelivery { [weak self] in
                guard let self, self.sourceRevision == rev else { return }
                self.isImportingInputProfile = false
                switch result {
                case .success(let installed):
                    var profile = installed.settings
                    if let existing = currentSettings.inputProfile {
                        profile.hueSatMap = existing.hueSatMap
                        profile.lookTable = existing.lookTable
                        profile.toneCurve = existing.toneCurve
                    }
                    self.inputProfileError = nil
                    self.inputProfileMissing = false
                    apply(profile)
                    var nextSettings = currentSettings
                    nextSettings.inputProfile = profile
                    self.refreshInputProfileOptions(settings: nextSettings, force: true)
                    if profile == currentSettings.inputProfile {
                        self.reloadAfterInputProfileRestored(settings: nextSettings)
                    }
                case .failure(let error as CameraInputProfileStoreError):
                    self.inputProfileError = error.localizedMessage
                case .failure:
                    self.inputProfileError = CameraInputProfileStoreError.ioFailed.localizedMessage
                }
            }
        }
    }

    private func reloadAfterInputProfileRestored(settings: RawSettings) {
        viewportEngine.clearPreviewCache()
        comparisonReferenceKey = nil
        lastPreviewRequest = nil
        retryPreview(settings: settings)
    }
}
