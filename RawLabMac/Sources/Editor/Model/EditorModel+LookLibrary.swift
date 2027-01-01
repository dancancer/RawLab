import RawLabKit
import RawLabNative
import AppKit
import UniformTypeIdentifiers

typealias MacDCPOptionsPrompt = (URL, DCPCompilerError, @escaping (DCPImportOptions?) -> Void) -> Void
typealias MacXmpLookPrompt = (URL, XmpEnhancedProfileConversion, @escaping (Bool) -> Void) -> Void
typealias MacXmpParametricRoutePrompt = (URL, XmpInspectionResult, @escaping (Bool) -> Void) -> Void

extension EditorModel {
    var canApplyRecipeFromOriginal: Bool {
        guard file != nil, geometryDraft == nil, !exporting, !isAgentTakeoverLocked else { return false }
        return settings.canApplyRecipeFromOriginal(isRaw: adjustmentContext.isRaw)
    }

    func applyCurrentRecipeFromOriginal() {
        guard canApplyRecipeFromOriginal else { return }
        let previous = settings
        updatingMetadata = true
        let applied = settings.applyCurrentRecipeFromOriginal(isRaw: adjustmentContext.isRaw)
        if applied { selectedFilmID = "" }
        updatingMetadata = false
        guard applied else { return }
        edited(from: previous)
    }

    func selectMasterRecipe(_ recipe: MasterRecipe?) {
        guard geometryDraft == nil, !settings.isHDREditing else { return }
        guard recipe != nil || settings.masterRecipeID != nil else { return }
        if let recipe, recipe.isRetired { return }
        let previous = settings
        updatingMetadata = true
        if let recipe {
            guard settings.applyMasterRecipe(recipe, fromOriginal: false, isRaw: adjustmentContext.isRaw) else {
                updatingMetadata = false
                return
            }
            selectedFilmID = ""
        } else {
            guard settings.clearMasterRecipe(isRaw: adjustmentContext.isRaw) else {
                updatingMetadata = false
                resetBlockedMessage = L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
                return
            }
        }
        updatingMetadata = false
        edited(from: previous)
    }

    var readableLookBrowserIDs: Set<String> {
        Set(filmChoices.filter { FileManager.default.isReadableFile(atPath: $0.url.path) }.map(\.browserID))
    }

    func recordSavedLookChange(from previous: MacPhotoEditState?, to saved: MacPhotoEditState) {
        guard saved.settings.masterRecipeID == nil, saved.filmID != previous?.filmID else { return }
        recentLooks.record(saved.filmID ?? "", available: readableLookBrowserIDs)
        try? recentLooks.save(to: recentLooksURL)
    }

    func pruneRecentLooks() {
        recentLooks.prune(available: readableLookBrowserIDs)
        try? recentLooks.save(to: recentLooksURL)
    }

    func selectFilm(_ id: String) {
        guard !settings.isHDREditing,(id != selectedFilmID || settings.masterRecipeID != nil),
              id.isEmpty || filmChoices.contains(where: { $0.id == id }) else { return }
        selectedFilmID = id
        guard selectedFilmID == id, settings.masterRecipeID == nil else { return }
        onUsage(.filmSelected(id.isEmpty ? .none : selectedFilm?.managedID == nil ? .builtIn : .custom))
    }

    func chooseLookImport() {
        importLUT()
    }

    func switchToNeutralLook() {
        guard !settings.isHDREditing, (missingFilm || missingMasterRecipe), !exporting, !importing, !lookLibraryBusy else { return }
        ParameterValueField.cancelPendingInputs()
        if geometryDraft == nil, case .prepared(let prepared) = prepareReset(scope: .tool(.film)), commitReset(prepared) {
            schedule(forceExact: true)
            return
        }
        var next = settings
        if next.masterRecipeID != nil {
            if !next.clearMasterRecipe(isRaw: adjustmentContext.isRaw) {
                next.masterRecipeID = nil
                next.masterRecipeSettingsVersion = 3
                next.recipeOverlay = nil
            }
        }
        next.lutID = nil
        updatingMetadata = true
        settings = next
        selectedFilmID = ""
        updatingMetadata = false
        edited()
        schedule(forceExact: true)
    }

    func importLUT() {
        guard !lookLibraryBusy, !exporting, geometryDraft == nil else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("导入外观")
        panel.allowedContentTypes = ["cube", "vlt", "rlook", "dcp", "xmp"].map { UTType(filenameExtension: $0) ?? .data }
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = true
        if panel.runModal() == .OK {
            importLooks(panel.urls, dcpOptionsPrompt: dcpOptionsPrompt())
        }
    }

    func importLook(_ url: URL) {
        importLooks([url], dcpOptionsPrompt: dcpOptionsPrompt())
    }

    func importLooks(
        _ urls: [URL],
        dcpOptionsPrompt: MacDCPOptionsPrompt? = nil,
        xmpLookPrompt: MacXmpLookPrompt? = nil,
        xmpParametricRoutePrompt: MacXmpParametricRoutePrompt? = nil
    ) {
        guard !urls.isEmpty else { return }
        let previewPhoto = file.map { LUTPreviewSource(localURL: $0) }
        let resolveXmpLookPrompt = xmpLookPrompt ?? defaultXmpLookPrompt()
        let resolveXmpParametricPrompt = xmpParametricRoutePrompt ?? defaultXmpParametricRoutePrompt()
        var routedPresetDraft: XmpPresetImportDraft?
        changeLookLibrary { library in
            var selectedID: String?
            var imported = 0
            var failures: [String] = []
            lookURL: for url in urls {
                do {
                    let access = url.startAccessingSecurityScopedResource()
                    defer { if access { url.stopAccessingSecurityScopedResource() } }
                    if url.pathExtension.lowercased() == "xmp" {
                        let backend = RawLabCoreBackends.xmpImport
                        let inspection = try (backend?.inspectFile(at: url) ?? XmpImportNative.inspect(fileAt: url))
                        switch inspection.report.kind {
                        case .enhancedProfile:
                            let conversion = try (backend?.convertEnhancedProfileFile(at: url) ?? XmpImportNative.convertEnhancedProfile(fileAt: url))
                            let completion = DispatchSemaphore(value: 0)
                            var confirmed = false
                            resolveXmpLookPrompt(url, conversion) { accepted in
                                confirmed = accepted
                                completion.signal()
                            }
                            completion.wait()
                            guard confirmed else { continue }
                            selectedID = try library.importEnhancedProfileXmp(from: url, conversion: conversion).id
                            imported += 1
                        case .parametricPreset:
                            guard inspection.report.presetPayload != nil else {
                                throw XmpImportError.nothingMappable
                            }
                            let completion = DispatchSemaphore(value: 0)
                            var routeToPresets = false
                            resolveXmpParametricPrompt(url, inspection) { accepted in
                                routeToPresets = accepted
                                completion.signal()
                            }
                            completion.wait()
                            if routeToPresets {
                                routedPresetDraft = XmpPresetImportDraft(sourceURL: url, inspection: inspection)
                            }
                            continue
                        case .unknown:
                            throw XmpImportError.nothingMappable
                        }
                        continue
                    }
                    do {
                        selectedID = try library.importLook(from: url).id
                    } catch {
                        if let dcpError = error as? DCPCompilerError,
                           [.missingToneCurve, .automaticBlack].contains(dcpError),
                           let dcpOptionsPrompt {
                            var currentError = dcpError
                            var previousOptions: DCPImportOptions?
                            while true {
                                let completion = DispatchSemaphore(value: 0)
                                var chosen: DCPImportOptions?
                                dcpOptionsPrompt(url, currentError) { value in
                                    chosen = value
                                    completion.signal()
                                }
                                completion.wait()
                                guard let chosen else { continue lookURL }
                                let options = DCPImportOptions(
                                    toneCurveJSON: chosen.toneCurveJSON ?? previousOptions?.toneCurveJSON,
                                    omitAutomaticBlack: chosen.omitAutomaticBlack || previousOptions?.omitAutomaticBlack == true)
                                do {
                                    selectedID = try library.importLook(from: url, dcpOptions: options).id
                                    break
                                } catch let nextError as DCPCompilerError
                                            where [.missingToneCurve, .automaticBlack].contains(nextError) && nextError != currentError {
                                    currentError = nextError
                                    previousOptions = options
                                }
                            }
                        } else {
                            guard (error as? LookLibraryError)?.needsCompatibility == true else { throw error }
                            guard let draft = try LUTCompatibility.inspect(url) else { throw error }
                            let completion = DispatchSemaphore(value: 0)
                            var confirmed: LUTCompatibility?
                            DispatchQueue.main.async {
                                LUTCompatibilityDialog.present(source: url, draft: draft, photo: previewPhoto) { value in
                                    confirmed = value
                                    completion.signal()
                                }
                            }
                            completion.wait()
                            guard let confirmed else { continue }
                            selectedID = try library.importLook(from: url, compatibility: confirmed).id
                        }
                    }
                    imported += 1
                } catch {
                    failures.append(L10n.format("%@：%@", url.lastPathComponent, error.localizedDescription))
                }
            }
            let report = failures.isEmpty ? nil :
                L10n.format("已导入 %@ 个外观，%@ 个文件导入失败：\n", String(describing: imported), String(describing: failures.count)) + failures.joined(separator: "\n")
            return (selectedID, report)
        } onFinished: { [weak self] in
            if let draft = routedPresetDraft {
                self?.openXmpPresetImport(draft)
            }
        }
    }

    func openXmpPresetImport(_ draft: XmpPresetImportDraft) {
        pendingXmpPresetImport = draft
        if adjustmentSheet == nil {
            requestAdjustmentSheet(.presets)
        }
    }

    private func defaultXmpLookPrompt() -> MacXmpLookPrompt {
        { source, conversion, finish in
            DispatchQueue.main.async {
                XmpLookImportDialog.presentEnhancedProfile(source: source, conversion: conversion, finish: finish)
            }
        }
    }

    private func defaultXmpParametricRoutePrompt() -> MacXmpParametricRoutePrompt {
        { source, inspection, finish in
            DispatchQueue.main.async {
                XmpLookImportDialog.presentParametricRouting(source: source, inspection: inspection, finish: finish)
            }
        }
    }

    private func dcpOptionsPrompt() -> MacDCPOptionsPrompt {
        { source, reason, finish in
            DispatchQueue.main.async {
                DCPImportOptionsDialog.present(source: source, reason: reason, finish: finish)
            }
        }
    }

    func renameLook(id: String, name: String) {
        changeLookLibrary { try $0.rename(id: id, to: name); return (nil, nil) }
    }

    func removeLook(id: String) {
        changeLookLibrary { try $0.remove(id: id); return (nil, nil) }
    }

    func removeUnreadableLook(_ look: LookLibrary.UnreadableLook) {
        changeLookLibrary { try $0.remove(look); return (nil, nil) }
    }

    func renameLookPanel(_ film: Film) {
        guard let id = film.managedID, !lookLibraryBusy, !exporting else { return }
        let alert = NSAlert()
        alert.messageText = L10n.text("重命名外观")
        alert.addButton(withTitle: L10n.text("保存"))
        alert.addButton(withTitle: L10n.text("取消"))
        let field = NSTextField(string: film.name)
        field.frame = NSRect(x: 0, y: 0, width: 320, height: 24)
        alert.accessoryView = field
        alert.window.initialFirstResponder = field
        if alert.runModal() == .alertFirstButtonReturn { renameLook(id: id, name: field.stringValue) }
    }

    func removeLookPanel(_ film: Film) {
        guard let id = film.managedID, !lookLibraryBusy, !exporting else { return }
        let alert = NSAlert()
        alert.messageText = L10n.format("移除“%@”？", String(describing: film.name))
        alert.informativeText = L10n.text("将移除 RawLab 保存的外观副本，原始文件不会被删除。")
        alert.addButton(withTitle: L10n.text("移除"))
        alert.addButton(withTitle: L10n.text("取消"))
        if alert.runModal() == .alertFirstButtonReturn { removeLook(id: id) }
    }

    private func changeLookLibrary(
        _ operation: @escaping (LookLibrary) throws -> (selectedID: String?, report: String?),
        onFinished: (() -> Void)? = nil
    ) {
        guard !lookLibraryBusy, !exporting else { return }
        guard let library = lookLibrary else { error = LookLibraryError.invalidRegistry.localizedDescription; return }
        lookLibraryBusy = true
        lookImportReport = nil
        let source = sourceRevision, revision = editRevision
        queue.async { [weak self] in
            do {
                let previousLooks = Dictionary(uniqueKeysWithValues: library.looks.map { ($0.id, library.url(for: $0)) })
                let change = try operation(library)
                let currentLooks = Dictionary(uniqueKeysWithValues: library.looks.map { ($0.id, library.url(for: $0)) })
                let invalidatedLookIDs = Set(previousLooks.compactMap { id, url in
                    currentLooks[id] == url ? nil : id
                })
                let updated = library.looks.map { Film(name: $0.name, url: library.url(for: $0), managedID: $0.id, colorNotice: $0.colorNotice, isCompatibility: $0.isCompatibility) }
                let unreadable = library.unreadableLooks
                let filmScan = invalidatedLookIDs.isEmpty ? nil : self?.editStore?.scanPathsReferencingFilms(invalidatedLookIDs)
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.unreadableLooks = unreadable
                    if let filmScan {
                        self.applyFilmInvalidationScan(filmScan, forLookIDs: invalidatedLookIDs)
                    } else if !invalidatedLookIDs.isEmpty {
                        self.invalidateEditedThumbnails(forLookIDs: invalidatedLookIDs)
                    }
                    self.films = self.films.filter { $0.managedID == nil } + updated
                    self.pruneRecentLooks()
                    if !invalidatedLookIDs.isEmpty {
                        self.invalidateFilmPreviews(forLookIDs: invalidatedLookIDs)
                    }
                    self.lookLibraryBusy = false
                    self.error = nil
                    if let selectedID = change.selectedID, self.sourceRevision == source, self.editRevision == revision {
                        self.selectedFilmID = selectedID
                    }
                    else if !self.selectedFilmID.isEmpty && !self.films.contains(where: { $0.id == self.selectedFilmID }) {
                        if let file = self.file { self.invalidateEditedThumbnail(for: file) }
                        self.clearDetailTiles(evictCache: true)
                        self.schedule()
                    }
                    self.lookImportReport = change.report
                    onFinished?()
                }
            } catch {
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.lookLibraryBusy = false
                    self.error = error.localizedDescription
                    if !self.selectedFilmID.isEmpty && !self.films.contains(where: { $0.id == self.selectedFilmID }),
                       let file = self.file {
                        self.invalidateEditedThumbnail(for: file)
                    }
                }
            }
        }
    }
}
