import RawLabKit
import RawLabNative
import Foundation
import UIKit

struct LUTOption: Identifiable, Hashable {
    let id: String
    let name: String
    var colorNotice: String? = nil
    var isCompatibility = false
}

struct LUTReference {
    let id: String
    let name: String
    let sourceURL: URL
    let isCustom: Bool

    init(id: String, name: String, sourceURL: URL, isCustom: Bool = false) {
        self.id = id
        self.name = name
        self.sourceURL = sourceURL
        self.isCustom = isCustom
    }
}

extension RawEditorViewModel {
    var readableLookBrowserIDs: Set<String> {
        Set(availableLUTs.compactMap { option in
            var settings = RawSettings.default; settings.lutID = option.id
            return isLookAvailable(for: settings) ? option.id : nil
        })
    }

    func recordSavedLookChange(from previous: PhotoEditState?, to saved: PhotoEditState) {
        guard saved.settings.masterRecipeID == nil, let id = saved.settings.lutID,
              id != previous?.settings.lutID else { return }
        recentLooks.record(id, available: readableLookBrowserIDs)
        if let recentLooksURL { try? recentLooks.save(to: recentLooksURL) }
    }

    func pruneRecentLooks() {
        recentLooks.prune(available: readableLookBrowserIDs)
        if let recentLooksURL { try? recentLooks.save(to: recentLooksURL) }
    }

    func loadLUTsIfNeeded() {
        guard !didStartLUTLoad, !isLoadingLUTs else { return }
        didStartLUTLoad = true
        isLoadingLUTs = true

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self else { return }
            let bundled = Bundle.main.resourceURL.map(self.loadBundledLUTs)
                ?? (options: [], map: [:])
            self.lookImportCoordinator.load { result in
                self.resultDelivery {
                    switch result {
                    case .success(let snapshot):
                        self.unreadableLooks = snapshot.unreadableLooks
                        let custom = self.customLUTs(from: snapshot.looks)
                        self.availableLUTs = bundled.options + custom.options
                        self.lutMap = bundled.map.merging(custom.map) { _, custom in custom }
                        for id in self.recentLooks.ids where id.hasPrefix("recipe-lut:") {
                            var settings = RawSettings.default; settings.lutID = id
                            self.includeIndependentRecipeLook(settings)
                        }
                        self.pruneRecentLooks()
                    case .failure(let reason):
                        self.availableLUTs = bundled.options
                        self.lutMap = bundled.map
                        self.reportError(reason, operation: .lookImport, stage: "prepareLook", message: reason.localizedDescription)
                    }
                    self.includeIndependentRecipeLook(self.currentPreviewSettings)
                    self.isLoadingLUTs = false
                }
            }
        }
    }

    func importLooks(from sources: [URL], compatibilityPrompt: LookImportCoordinator.CompatibilityPrompt? = nil,
                     dcpOptionsPrompt: LookImportCoordinator.DCPOptionsPrompt? = nil,
                     xmpLookPrompt: LookImportCoordinator.XmpLookPrompt? = nil,
                     xmpParametricRoutePrompt: LookImportCoordinator.XmpParametricRoutePrompt? = nil,
                     completion: @escaping (LookImportBatchResult) -> Void) {
        guard !sources.isEmpty, !isLookLibraryBusy else {
            completion(LookImportBatchResult(imported: [], failures: []))
            return
        }
        isImportingLooks = true
        lookImportCoordinator.importLooks(from: sources, compatibilityPrompt: compatibilityPrompt,
                                          dcpOptionsPrompt: dcpOptionsPrompt,
                                          xmpLookPrompt: xmpLookPrompt,
                                          xmpParametricRoutePrompt: xmpParametricRoutePrompt) { [weak self] result in
            guard let self else { return }
            self.resultDelivery {
                let custom = self.customLUTs(from: result.imported)
                self.availableLUTs.append(contentsOf: custom.options)
                self.lutMap.merge(custom.map) { _, custom in custom }
                self.isImportingLooks = false
                completion(result)
            }
        }
    }

    func lutURL(for settings: RawSettings) -> URL? {
        if settings.isHDREditing { return nil }
        if let id = settings.masterRecipeID { return MasterRecipe.recipe(for: id)?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) }
        guard let lutID = settings.lutID else {
            return nil
        }
        if lutID.hasPrefix("recipe-lut:") { return MasterRecipe.recipe(for: String(lutID.dropFirst("recipe-lut:".count)))?.legacyLutURL() }
        guard let url = lutMap[lutID]?.sourceURL, FileManager.default.isReadableFile(atPath: url.path) else { return nil }
        return url
    }

    func renameLook(id: String, name: String) {
        guard !isLookLibraryBusy, !isLoadingLUTs, lutMap[id]?.isCustom == true else { return }
        isUpdatingLooks = true
        lookImportCoordinator.rename(id: id, name: name) { [weak self] result in
            guard let self else { return }
            self.resultDelivery {
                self.isUpdatingLooks = false
                switch result {
                case .success(let look):
                    self.availableLUTs = self.availableLUTs.map { option in
                        option.id == id ? LUTOption(id: id, name: look.record.name, colorNotice: look.record.colorNotice,
                                                  isCompatibility: look.record.isCompatibility) : option
                    }
                    self.lutMap[id] = LUTReference(id: id, name: look.record.name, sourceURL: look.url, isCustom: true)
                case .failure(let error):
                    self.reportError(error, operation: .lookImport, stage: "saveLook", message: error.localizedDescription)
                }
            }
        }
    }

    func removeUnreadableLook(_ entry: LookLibrary.UnreadableLook) {
        guard !isLookLibraryBusy, !isLoadingLUTs else { return }
        isUpdatingLooks = true
        lookImportCoordinator.removeUnreadable(entry) { [weak self] result in
            guard let self else { return }
            self.resultDelivery {
                self.isUpdatingLooks = false
                switch result {
                case .success(let remaining): self.unreadableLooks = remaining
                case .failure(let error):
                    self.reportError(error, operation: .lookImport, stage: "removeUnreadableLook", message: error.localizedDescription)
                }
            }
        }
    }

    func removeLook(id: String) {
        guard !isLookLibraryBusy, !isLoadingLUTs, lutMap[id]?.isCustom == true else { return }
        isUpdatingLooks = true
        lookImportCoordinator.remove(id: id) { [weak self] result in
            guard let self else { return }
            self.resultDelivery {
                self.isUpdatingLooks = false
                switch result {
                case .success:
                    self.availableLUTs.removeAll { $0.id == id }
                    self.lutMap.removeValue(forKey: id)
                    self.pruneRecentLooks()
                    if self.hasImage,
                       !self.currentPreviewSettings.isHDREditing,
                       self.currentPreviewSettings.masterRecipeID == nil,
                       self.currentPreviewSettings.lutID == id {
                        self.lastPreviewRequest = nil
                        self.viewportEngine.clearPreviewCache()
                        self.updatePreview(settings: self.currentPreviewSettings)
                    }
                case .failure(let error):
                    self.reportError(error, operation: .lookImport, stage: "removeLook", message: error.localizedDescription)
                }
            }
        }
    }

    func includeIndependentRecipeLook(_ settings: RawSettings) {
        guard let id = settings.lutID, id.hasPrefix("recipe-lut:"),
              let recipe = MasterRecipe.recipe(for: String(id.dropFirst("recipe-lut:".count))),
              let url = recipe.legacyLutURL(), FileManager.default.isReadableFile(atPath: url.path),
              !availableLUTs.contains(where: { $0.id == id }) else { return }
        availableLUTs.append(.init(id: id, name: L10n.text(recipe.name)))
    }

    func isLookAvailable(for settings: RawSettings) -> Bool {
        if settings.isHDREditing { return settings.hdr?.missingResourceMessage == nil }
        if let id = settings.masterRecipeID {
            guard let recipe = MasterRecipe.recipe(for: id) else { return false }
            if let url = recipe.lutURL(forSettingsVersion: settings.recipeSettingsVersion) {
                return FileManager.default.isReadableFile(atPath: url.path)
            }
            return recipe.isLookAvailable(forSettingsVersion: settings.recipeSettingsVersion)
        }
        guard settings.hasLook else { return true }
        guard let url = lutURL(for: settings) else { return false }
        return FileManager.default.isReadableFile(atPath: url.path)
    }
}

extension RawEditorViewModel {
    func loadBundledLUTs(from resourceURL: URL) -> (options: [LUTOption], map: [String: LUTReference]) {
        let fileManager = FileManager.default
        let enumerator = fileManager.enumerator(at: resourceURL, includingPropertiesForKeys: nil)
        var urls: [URL] = []

        while let fileURL = enumerator?.nextObject() as? URL {
            if fileURL.pathExtension.lowercased() == "cube" {
                urls.append(fileURL)
            }
        }

        let sorted = urls.sorted {
            $0.lastPathComponent.localizedCaseInsensitiveCompare($1.lastPathComponent) == .orderedAscending
        }
        var options: [LUTOption] = []
        var map: [String: LUTReference] = [:]

        for url in sorted {
            let fileName = url.deletingPathExtension().lastPathComponent
            guard isFLog2LUTName(fileName) || BundledLook.find(fileName) != nil else {
                continue
            }
            let displayName = prettifyLUTName(fileName)
            options.append(LUTOption(id: fileName, name: displayName))
            map[fileName] = LUTReference(id: fileName, name: displayName, sourceURL: url)
        }

        return (options, map)
    }

    private func customLUTs(from looks: [ManagedLook]) -> (options: [LUTOption], map: [String: LUTReference]) {
        var options: [LUTOption] = []
        var map: [String: LUTReference] = [:]
        for managed in looks {
            let id = managed.record.id
            let name = managed.record.name
            options.append(LUTOption(id: id, name: name, colorNotice: managed.record.colorNotice, isCompatibility: managed.record.isCompatibility))
            map[id] = LUTReference(id: id, name: name, sourceURL: managed.url, isCustom: true)
        }
        return (options, map)
    }

    func isFLog2LUTName(_ name: String) -> Bool {
        let lower = name.lowercased()
        let isInput = lower.contains("f-log2") || lower.contains("flog2")
        let isLogOutput = lower.contains("to_flog2") || lower.contains("to_f-log2")
        return isInput && !isLogOutput && !lower.contains("flog2c")
    }

    func prettifyLUTName(_ name: String) -> String {
        FilmPresentation(fileName: name).name
    }

    func masterRecipePreviewKey(for settings: RawSettings) -> MasterRecipePreviewKey? {
        guard hasImage else { return nil }
        return MasterRecipePreviewPlan.makeKey(
            sourceID: sourceRevision.uuidString,
            settings: settings,
            isRaw: sourceKind == .raw
        )
    }

    func liveMasterRecipePreview(for recipeID: String, settings: RawSettings) -> UIImage? {
        // Read `masterRecipePreviews` first so SwiftUI `@Observable` always subscribes to
        // `\SettingsState.masterRecipePreviews` even on initial mount when `cache.key` is `nil`.
        guard let live = masterRecipePreviews[recipeID],
              masterRecipePreviewCache.key == masterRecipePreviewKey(for: settings) else {
            return nil
        }
        return live
    }

    func setMasterRecipePreviewPanelVisible(_ visible: Bool, settings: RawSettings) {
        masterRecipePreviewPanelVisible = visible
        if visible {
            scheduleMasterRecipePreviews(for: settings, immediate: true)
        } else {
            masterRecipePreviewDebounce?.cancel()
            masterRecipePreviewDebounce = nil
            masterRecipePreviewQueue.removeAll()
            masterRecipePreviewCache.cancelInFlight()
        }
    }

    func clearMasterRecipePreviews() {
        masterRecipePreviewDebounce?.cancel()
        masterRecipePreviewDebounce = nil
        masterRecipePreviewQueue.removeAll()
        masterRecipePreviewBatchKey = nil
        masterRecipePreviewBatchGeneration = 0
        masterRecipePreviewCache.clear()
        if !settingsState.masterRecipePreviews.isEmpty {
            settingsState.masterRecipePreviews = [:]
        }
    }

    func scheduleMasterRecipePreviews(for settings: RawSettings, immediate: Bool = false) {
        masterRecipePreviewDebounce?.cancel()
        masterRecipePreviewDebounce = nil
        guard let key = masterRecipePreviewKey(for: settings) else {
            clearMasterRecipePreviews()
            return
        }
        guard masterRecipePreviewPanelVisible else {
            if masterRecipePreviewCache.key != key {
                clearMasterRecipePreviews()
            }
            return
        }
        masterRecipePreviewBaseSettings = settings
        guard let batch = masterRecipePreviewCache.prepare(for: key) else {
            if settingsState.masterRecipePreviews.count != masterRecipePreviewCache.images.count {
                settingsState.masterRecipePreviews = masterRecipePreviewCache.images
            }
            return
        }
        if settingsState.masterRecipePreviews.count != masterRecipePreviewCache.images.count {
            settingsState.masterRecipePreviews = masterRecipePreviewCache.images
        }
        masterRecipePreviewBatchKey = key
        masterRecipePreviewBatchGeneration = batch.generation
        masterRecipePreviewQueue = batch.pending
        if immediate {
            pumpNextMasterRecipePreview()
            return
        }
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.masterRecipePreviewDebounce = nil
            self.pumpNextMasterRecipePreview()
        }
        masterRecipePreviewDebounce = work
        DispatchQueue.main.asyncAfter(
            deadline: .now() + .milliseconds(MasterRecipePreviewPlan.refreshDebounceMilliseconds),
            execute: work
        )
    }

    func pumpNextMasterRecipePreview() {
        guard masterRecipePreviewPanelVisible,
              !masterRecipePreviewRunning,
              !previewRendering,
              !isBusy,
              hasImage,
              let key = masterRecipePreviewBatchKey,
              key == masterRecipePreviewKey(for: masterRecipePreviewBaseSettings),
              masterRecipePreviewCache.generation == masterRecipePreviewBatchGeneration,
              !masterRecipePreviewQueue.isEmpty else { return }
        let recipe = masterRecipePreviewQueue.removeFirst()
        let generation = masterRecipePreviewBatchGeneration
        let sourceRevision = self.sourceRevision
        let usesRaw = sourceKind == .raw
        let sourceFile = self.sourceFile
        let rasterBuffer = draftPreviewBuffer ?? draftBuffer
        let existingOrientation = sourceOrientation
        let previewSettings = MasterRecipePreviewPlan.previewSettings(from: masterRecipePreviewBaseSettings, recipe: recipe, isRaw: usesRaw)
        let lutURL = self.lutURL(for: previewSettings)
        let edge = CGFloat(MasterRecipePreviewPlan.thumbnailLongEdge)
        masterRecipePreviewRunning = true
        renderQueue.async { [weak self] in
            guard let self else { return }
            var rendered: UIImage?
            if usesRaw, let sourceFile {
                sourceFile.withReadAccess { url in
                    if let output = try? self.processor.processRaw(
                        url: url,
                        settings: previewSettings,
                        previewLongEdge: edge,
                        lutURL: lutURL,
                        interactive: true,
                        viewportPreview: true
                    ) {
                        rendered = self.processor.makeUIImage(from: output.buffer, orientation: output.orientation ?? existingOrientation)
                    }
                }
            } else {
                var input = rasterBuffer
                if input == nil, let sourceFile {
                    input = sourceFile.withReadAccess { url in
                        try? self.processor.loadRasterBuffer(url: url, previewLongEdge: Int(edge)).buffer
                    }
                }
                if let input,
                   let output = try? self.processor.processBuffer(
                       buffer: input,
                       settings: previewSettings,
                       previewLongEdge: edge,
                       lutURL: lutURL,
                       interactive: true,
                       viewportPreview: true
                   ) {
                    rendered = self.processor.makeUIImage(from: output, orientation: nil)
                }
            }
            self.resultDelivery {
                self.masterRecipePreviewRunning = false
                guard self.sourceRevision == sourceRevision else { return }
                if let rendered,
                   self.masterRecipePreviewCache.accept(rendered, for: recipe.id, generation: generation, key: key) {
                    self.settingsState.masterRecipePreviews = self.masterRecipePreviewCache.images
                }
                self.pumpNextMasterRecipePreview()
            }
        }
    }
}
