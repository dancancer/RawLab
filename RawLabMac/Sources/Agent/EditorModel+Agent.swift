import AppKit
import CoreGraphics
import Foundation
import ImageIO
@preconcurrency import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

extension EditorModel: AgentWindowRpcHandler {
    public var isAgentTakeoverLocked: Bool {
        agentController.isTakeoverLocked
    }

    public var isExternalTakeoverActive: Bool {
        agentController.isTakeoverActive && agentController.activeSourceKind != .agentAssistant
    }

    public var activeAgentPreviewSettings: Adjustments? {
        guard geometryDraft == nil, agentController.isAssistantPreviewActive else { return nil }
        if let proposal = agentController.assistantPreviewProposal {
            return resolveDarkroomProposal(proposal).targetSettings
        }
        return agentController.assistantPreviewSettings
    }

    public var activeAgentPreviewFilmID: String? {
        guard geometryDraft == nil, agentController.isAssistantPreviewActive else { return nil }
        if let proposal = agentController.assistantPreviewProposal {
            return resolveDarkroomProposal(proposal).targetFilmID
        }
        return agentController.assistantPreviewFilmID
    }

    public func resolvedAgentFilm(for id: String) -> Film? {
        guard !id.isEmpty else { return nil }
        return Film.independentRecipe(id) ?? films.first { $0.id == id }
    }

    public func startAgentIpcServerIfNeeded(directoryURL: URL = AgentIpcServer.defaultDirectoryURL(), windowID: String? = nil) {
        let targetWindowID = (windowID?.isEmpty == false) ? windowID! : agentController.windowID
        if let existing = agentIpcServer {
            if existing.windowID == targetWindowID && existing.directoryURL.standardizedFileURL == directoryURL.standardizedFileURL {
                return
            }
            existing.stop()
            agentIpcServer = nil
        }
        agentController.setWindowID(targetWindowID)
        do {
            let server = try AgentIpcServer(windowID: targetWindowID, directoryURL: directoryURL, handler: self)
            try server.start(activePhotoPath: file?.path, markAsActiveWindow: true)
            agentIpcServer = server
        } catch {
            agentController.errorMessage = error.localizedDescription
        }
    }

    public func stopAgentIpcServer() {
        agentIpcServer?.stop()
        agentIpcServer = nil
    }

    public func syncAgentIpcActivePhoto() {
        agentIpcServer?.updateActivePhotoPath(file?.path, markActive: false)
    }

    public func markAgentWindowActive() {
        agentIpcServer?.markWindowActive()
    }


    @MainActor
    public func collectAgentAnchorSpecs() -> [AgentRegionAnchor] {
        var result: [AgentRegionAnchor] = []
        for (idx, anchor) in inspection.anchors.prefix(InspectionAnchor.maxCount).enumerated() {
            let outPt = inspectionDisplayPoint(for: anchor) ?? anchor.sourcePoint
            result.append(AgentRegionAnchor(
                id: "anchor_\(idx + 1)",
                x: Double(outPt.x),
                y: Double(outPt.y),
                r: 0,
                g: 0,
                b: 0,
                luma: 0,
                hueDeg: 0,
                satPct: 0,
                kind: "sample"
            ))
        }
        return result
    }

    @MainActor
    public func collectAgentRegionAnchors(in overrideImage: CGImage? = nil) -> [AgentRegionAnchor] {
        var result: [AgentRegionAnchor] = []
        let image = overrideImage ?? inspectionAfterImage
        for (idx, anchor) in inspection.anchors.prefix(InspectionAnchor.maxCount).enumerated() {
            let outPt = inspectionDisplayPoint(for: anchor) ?? anchor.sourcePoint
            let probe = image.flatMap { AgentProbeSamplerCache.shared.sample($0, atNormalized: outPt, isSkin: false) }
            result.append(AgentRegionAnchor(
                id: "anchor_\(idx + 1)",
                x: Double(outPt.x),
                y: Double(outPt.y),
                r: probe.map { UInt8(min(255, $0.rgb_8bit.0)) } ?? 0,
                g: probe.map { UInt8(min(255, $0.rgb_8bit.1)) } ?? 0,
                b: probe.map { UInt8(min(255, $0.rgb_8bit.2)) } ?? 0,
                luma: probe?.anchor.luma ?? 0,
                hueDeg: probe?.anchor.hue_deg ?? 0,
                satPct: probe?.anchor.saturation_pct ?? 0,
                kind: "sample"
            ))
        }
        return result
    }


    @MainActor
    public func computeCurrentAgentScopes(requestedAnchors: [AgentRegionAnchor]? = nil) async throws -> AgentScopesMetrics {
        let anchorSpecs = (requestedAnchors?.isEmpty == false) ? requestedAnchors! : collectAgentAnchorSpecs()
        if activeIsolatedMaskLayerID != nil || publishedResultIsolatedMaskLayerID != nil {
            return try await renderZeroWriteAgentPreview(changes: [:], maxEdge: renderPreviewLongEdge, requestedAnchors: anchorSpecs, viewportPreview: true).scopes
        }
        guard let image = inspectionAfterImage else {
            throw AgentRpcError(code: .invalidParams, message: "No active rendered photo available")
        }
        let rgbBins = Self.channelHistogramBins(result?.histogram)
        let expectedRevision = sourceRevision
        let expectedFile = file
        try Task.checkCancellation()

        let metrics = try await Task.detached(priority: .userInitiated) { () throws -> AgentScopesMetrics in
            try Task.checkCancellation()
            guard let metrics = AgentBshAnalyzer.analyze(cgImage: image, rgbBins: rgbBins, probeAnchors: anchorSpecs) else {
                throw AgentRpcError(code: .internalError, message: "Failed to analyze image scopes via native core")
            }
            try Task.checkCancellation()
            return metrics
        }.value

        try Task.checkCancellation()
        guard sourceRevision == expectedRevision,
              file == expectedFile,
              inspectionAfterImage === image else {
            throw AgentRpcError(code: .busy, message: "Active photo changed while computing scopes")
        }
        return metrics
    }

    @MainActor
    public func renderZeroWriteAgentPreview(
        changes: [String: Any],
        mode: String = "diff",
        units: String = "ui",
        maxEdge: Int = 1024,
        format: String = "jpeg", disambiguateDiffTargets: Bool = true, requestedAnchors: [AgentRegionAnchor]? = nil, viewportPreview: Bool = false
    ) async throws -> (settings: Adjustments, filmID: String, scopes: AgentScopesMetrics, width: Int, height: Int, mimeType: String, format: String, encodedBase64: String) {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo is currently open")
        }
        var candidateSettings = settings
        var candidateFilmID = selectedFilmID
        let currentFilms = films
        let asShot = settings.asShotWhiteBalance

        // 预览没有 clamped_fields，蒙版没被接受时只能报错，否则代理会把没改过的画面当成结果。
        let masks = AgentV25AdvancedMapper.resolveMaskEdit(in: changes, stored: settings.localMasks ?? .init(), isHDREditing: settings.isHDREditing)
        if masks.isRefused {
            let msg = masks.detail.isEmpty ? "Mask edit refused: \(masks.reason.rawValue)" : "\(masks.reason.rawValue): \(masks.detail)"
            throw AgentRpcError(code: .invalidParams, message: msg, uiMessage: masks.uiRefusal)
        }
        var leftOut: [String] = []
        try AgentV25ParameterMapper.applyChanges(
            masks.changes,
            to: &candidateSettings,
            filmID: &candidateFilmID,
            films: currentFilms,
            mode: mode,
            units: units,
            asShotWB: asShot, isRaster: RenderEngine.isRasterInput(file), disambiguateDiffTargets: disambiguateDiffTargets, leftOut: &leftOut, aiDenoisePreparing: aiState.isRunning || aiManuallyRequested
        )
        if leftOut.contains("looks.reference") {
            throw AgentRpcError(code: .invalidParams, message: "Unknown or unsupported value for looks.reference")
        }
        if masks.hasChanges, let nextMasks = masks.stack {
            candidateSettings.localMaskSettings = nextMasks
        }

        let lutURL: URL? = candidateSettings.masterRecipe?.lutURL(forSettingsVersion: candidateSettings.recipeSettingsVersion)
            ?? resolvedAgentFilm(for: candidateFilmID)?.url
        let anchorSpecs = requestedAnchors ?? collectAgentAnchorSpecs()
        let clampedEdge = max(128, min(2048, maxEdge))
        let gpuMode = desiredEngineGPUMode
        let normalizedFormat = (format.lowercased() == "png") ? "png" : "jpeg"

        return try await withCheckedThrowingContinuation { continuation in
            DispatchQueue.global(qos: .userInitiated).async {
                do {
                    let offscreen = try RenderEngine(gpuMode: gpuMode)
                    guard let rendered = try offscreen.render(
                        file,
                        settings: candidateSettings,
                        lut: lutURL,
                        edge: clampedEdge,
                        output: nil,
                        viewportPreview: viewportPreview,
                        includeStatistics: true,
                        includeClipping: false
                    ) else {
                        throw AgentRpcError(code: .internalError, message: "Zero-write preview render returned empty image")
                    }
                    let cgImage = rendered.hdr?.sdrImage ?? rendered.image
                    guard let scopes = AgentBshAnalyzer.analyze(
                        cgImage: cgImage,
                        rgbBins: Self.channelHistogramBins(rendered.histogram),
                        probeAnchors: anchorSpecs
                    ) else {
                        throw AgentRpcError(code: .internalError, message: "Native BSH analysis failed on preview")
                    }
                    let encodedData: Data
                    let mime: String
                    if normalizedFormat == "png" {
                        encodedData = try Self.encodePNG(cgImage: cgImage)
                        mime = "image/png"
                    } else {
                        encodedData = try Self.encodeJPEG(cgImage: cgImage, quality: 0.85)
                        mime = "image/jpeg"
                    }
                    continuation.resume(returning: (
                        settings: candidateSettings,
                        filmID: candidateFilmID,
                        scopes: scopes,
                        width: cgImage.width,
                        height: cgImage.height,
                        mimeType: mime,
                        format: normalizedFormat,
                        encodedBase64: encodedData.base64EncodedString()
                    ))
                } catch {
                    continuation.resume(throwing: error)
                }
            }
        }
    }

    private static func encodePNG(cgImage: CGImage) throws -> Data {
        let data = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(data as CFMutableData, UTType.png.identifier as CFString, 1, nil) else {
            throw AgentRpcError(code: .internalError, message: "Failed to initialize PNG encoder")
        }
        CGImageDestinationAddImage(dest, cgImage, nil)
        guard CGImageDestinationFinalize(dest) else {
            throw AgentRpcError(code: .internalError, message: "Failed to finalize preview PNG")
        }
        return data as Data
    }

    private static func channelHistogramBins(_ channels: [[Double]]?) -> [UInt32]? {
        guard let channels, channels.count == 3, channels.allSatisfy({ $0.count == 256 }) else { return nil }
        return channels.flatMap { $0.map { UInt32(clamping: Int($0)) } }
    }

    static func agentScopeAnchorSamples(_ anchors: [AgentRegionAnchor], in image: CGImage) -> [AgentScopeAnchorSample] {
        guard !anchors.isEmpty, let buffer = ScopesPixelBuffer(cgImage: image) else { return [] }
        return AgentBshAnalyzer.sampleAgentProbes(anchors, in: buffer)
    }

    private static func encodeJPEG(cgImage: CGImage, quality: CGFloat) throws -> Data {
        let data = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(data as CFMutableData, UTType.jpeg.identifier as CFString, 1, nil) else {
            throw AgentRpcError(code: .internalError, message: "Failed to initialize JPEG encoder")
        }
        let options: [CFString: Any] = [kCGImageDestinationLossyCompressionQuality: quality]
        CGImageDestinationAddImage(dest, cgImage, options as CFDictionary)
        guard CGImageDestinationFinalize(dest) else {
            throw AgentRpcError(code: .internalError, message: "Failed to finalize preview JPEG")
        }
        return data as Data
    }


    @MainActor
    @discardableResult
    public func applyAgentMutation(
        sessionID: String,
        changes: [String: Any],
        mode: String = "diff",
        units: String = "ui",
        confirmLargeJump: Bool = false,
        sourceKind: AgentSessionSourceKind,
        sourceNote: String,
        sourceTimestampMs: Int64? = nil,
        knownMasks: LocalMaskStackSettings?,
        undoGroupLabel: String? = nil, disambiguateDiffTargets: Bool = true
    ) throws -> (baselineSnapshot: EditSnapshotEntry?, appliedFields: [String], clampedFields: [String], maskEdit: [String: Any]?, uiRefusal: String?, heldMasks: LocalMaskStackSettings, notes: [String]) {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo is currently open")
        }
        try ensureAgentCanEdit(sourceNote: sourceNote)
        try settleBeforeAgentEdit()

        let currentUI = AgentV25ParameterMapper.snapshotUIState(
            from: settings,
            filmID: selectedFilmID,
            activePhotoPath: file.path,
            windowID: agentController.windowID,
            isRaw: !RenderEngine.isRasterInput(file)
        )["state_ui"]?.objectValue ?? [:]

        let storedMasks = settings.localMasks ?? .init()
        let maskResolution = AgentV25AdvancedMapper.resolveMaskEdit(
            in: changes, stored: storedMasks, known: knownMasks, isHDREditing: settings.isHDREditing
        )
        let clampReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            maskResolution.changes,
            mode: mode,
            currentUIState: currentUI,
            isHDREditing: settings.isHDREditing,
            disambiguateDiffTargets: disambiguateDiffTargets
        )

        if units != "protocol" {
            let jump = AgentV25ParameterMapper.checkLargeJump(
                changes: clampReport.sanitizedChanges, mode: mode, currentSettings: settings
            )
            if jump.requiresConfirmation && !confirmLargeJump {
                throw AgentRpcError(
                    code: .jumpConfirmationRequired,
                    message: "Adjustment exceeds large-jump guardrail",
                    data: [
                        "reasons": .array(jump.reasons.map(JSONValue.string)),
                        "exposure_delta_ev": .number(jump.exposureDeltaEV),
                        "shadows_delta_ui": .number(jump.shadowsDeltaUI),
                    ]
                )
            }
        }

        var nextSettings = settings, nextFilmID = selectedFilmID, leftOut: [String] = [], notes: [String] = []
        let appliedClamped = try withUnsafeMutablePointer(to: &notes) { notesPtr in
            try AgentV25ParameterMapper.applyChanges(
                maskResolution.changes, to: &nextSettings, filmID: &nextFilmID, films: films, mode: mode, units: units,
                asShotWB: settings.asShotWhiteBalance, isRaster: RenderEngine.isRasterInput(file),
                disambiguateDiffTargets: disambiguateDiffTargets, leftOut: &leftOut,
                aiDenoisePreparing: aiState.isRunning || aiManuallyRequested, notesOut: notesPtr
            )
        }
        if !maskResolution.isRefused, maskResolution.hasChanges, let nextMasks = maskResolution.stack {
            nextSettings.localMaskSettings = nextMasks
        }
        let finalClamped = Array(Set(appliedClamped + leftOut + (maskResolution.isRefused ? ["local.masks"] : []))).sorted()
        var appliedFieldList = clampReport.sanitizedChanges.keys.filter { !leftOut.contains($0) }
        if !maskResolution.isRefused && maskResolution.hasChanges { appliedFieldList.append("local.masks") }
        appliedFieldList.sort()

        // 零实际改动时不产生撤销步，也不创建接管前基线快照。
        if nextSettings == settings && nextFilmID == selectedFilmID {
            return (
                agentController.baselineSnapshot(forSession: sessionID, photo: canonicalSnapshotPhotoKey(file)),
                [],
                finalClamped,
                maskResolution.replyObject,
                maskResolution.uiRefusal,
                storedMasks,
                notes
            )
        }

        let session = try requireAdjustmentSession()
        guard let store = editStore else {
            throw AgentRpcError(code: .internalError, message: "Edit store unavailable")
        }
        let identity = try OriginalFileIdentity(file)
        if committedEdit?.identity.path != identity.path {
            committedEdit = try store.readState(for: file)
        }
        guard let expected = committedEdit else {
            throw AgentRpcError(code: .internalError, message: "Failed to read committed edit state")
        }
        if sourceUsesSDRFallback {
            nextSettings.hdr = expected.state?.settings.hdr
        }

        let (baselineSnapshot, baselineOptions) = try ensureAgentBaselineSnapshot(
            sessionID: sessionID, identity: identity
        )

        let targetState = MacPhotoEditState(
            settings: nextSettings,
            filmID: nextSettings.masterRecipeID != nil ? "" : nextFilmID,
            updatedAt: Date()
        )
        let label = undoGroupLabel?.isEmpty == false ? undoGroupLabel! : sourceNote
        let outcome = session.applySnapshotOperation(
            expected: expected,
            state: targetState,
            displayName: label
        )
        guard outcome.status == .applied || outcome.status == .unchanged else {
            throw agentWriteError(outcome)
        }

        let provenance = EditProvenance(
            sourceKind: sourceKind.editSourceKind,
            sourceNote: sourceNote,
            sourceTimestampMs: sourceTimestampMs ?? Int64(Date().timeIntervalSince1970 * 1000)
        )
        let finalSaved = try store.saveState(
            identity: identity,
            state: (outcome.saved?.state) ?? targetState,
            clearsProcessingMigration: false,
            provenance: provenance,
            autoSnapshot: baselineOptions
        )

        committedEdit = finalSaved
        restoreAdjustmentState(finalSaved.state ?? targetState)
        dirty = false; editRevision = UUID()
        agentController.clearPreviewOverride()
        adjustmentHistoryRevision &+= 1
        reloadEditSnapshots()
        invalidateEditedThumbnail(for: file)
        schedule(forceExact: true)

        return (
            baselineSnapshot,
            appliedFieldList,
            finalClamped,
            maskResolution.replyObject,
            maskResolution.uiRefusal,
            storedMasks,
            notes
        )
    }

    @MainActor
    private func ensureAgentBaselineSnapshot(
        sessionID: String,
        identity: OriginalFileIdentity
    ) throws -> (EditSnapshotEntry, PreAgentAutoSnapshotOptions?) {
        if let existingBaseline = agentController.baselineSnapshot(forSession: sessionID, photo: identity.path) {
            return (existingBaseline, nil)
        }
        guard let store = editStore else {
            throw AgentRpcError(code: .internalError, message: "Edit store unavailable")
        }
        let baseName = L10n.text("接管前基准")
        let existingNames = Set((try? store.listSnapshots(for: identity.path, rendition: snapshotRendition).snapshots.map(\.name)) ?? [])
        var candidateName = baseName
        if existingNames.contains(candidateName) {
            var counter = 2
            while existingNames.contains("\(baseName) (\(counter))") { counter += 1 }
            candidateName = "\(baseName) (\(counter))"
        }
        // 存档层按这个编号复用旧快照；同一会话再次接管要重新存，所以每次换一个。
        let opts = PreAgentAutoSnapshotOptions(sessionID: UUID().uuidString, snapshotName: candidateName)
        // 照片还没有编辑记录时，窗口里现在的调整就是接管前的样子。
        let snapshot = try store.ensurePreAgentBaselineSnapshot(
            for: identity, options: opts, unsavedState: PhotoEditState(settings: settings, filmID: selectedFilmID))
        agentController.recordBaselineSnapshot(snapshot, forSession: sessionID)
        return (snapshot, PreAgentAutoSnapshotOptions(sessionID: opts.sessionID, snapshotName: opts.snapshotName, rendition: snapshot.rendition))
    }

    @MainActor
    @discardableResult
    public func restoreBeforeAgentEdit() -> Bool {
        guard let banner = agentController.recentAgentEditBanner else { return false }
        guard let file else { return false }
        let currentKey = canonicalSnapshotPhotoKey(file)
        guard currentKey == banner.photoPath else { return false }
        agentController.clearPreviewOverride()
        let restored = applyEditSnapshot(banner.baselineSnapshot)
        if restored {
            agentController.dismissRecentEditBanner()
        }
        return restored
    }


    @MainActor
    public func runDarkroomAssistant(
        prompt: String,
        vlmClient: AgentVlmClientProtocol? = nil,
        confirmLargeJump: Bool = false
    ) async throws -> DarkroomAssistantProposal {
        guard let photo = file.map(canonicalSnapshotPhotoKey) else {
            throw AgentRpcError(code: .invalidParams, message: "Open a photo before running Darkroom Assistant")
        }
        let openedPhoto = sourceRevision
        let sidebarWasOpen = agentController.assistantSidebarOpen
        let sessionID = "assistant-\(UUID().uuidString.lowercased())"
        try agentController.ensureSessionNotBusyForExternal(sessionID)
        let flag = agentController.cancellationFlag(for: sessionID)

        let resolvedClient: AgentVlmClientProtocol
        if let vlmClient {
            resolvedClient = vlmClient
        } else {
            let config = agentController.settingsStore.vlmConfig
            let key = try? agentController.settingsStore.loadAPIKey(for: config.providerKind)
            let preflightClient = HttpAgentVlmClient(config: config, apiKey: key)
            try preflightClient.validatePreconditions(willUploadImage: false)
            if config.providerKind.isCloud && !config.cloudUploadConsentGranted {
                let consentOK = await agentController.requestCloudUploadConsentIfNeeded()
                guard sourceRevision == openedPhoto else { throw CancellationError() }
                if !consentOK {
                    throw AgentRpcError(code: .userRevoked, message: "Cloud VLM upload consent declined")
                }
            }
            let updatedConfig = agentController.settingsStore.vlmConfig
            let finalClient = HttpAgentVlmClient(config: updatedConfig, apiKey: key)
            try finalClient.validatePreconditions(willUploadImage: true)
            resolvedClient = finalClient
        }

        try settleBeforeAgentEdit()
        let baseMasks = settings.localMasks ?? .init()
        agentController.beginOrContinueTakeover(
            sessionID: sessionID,
            sourceKind: .agentAssistant,
            label: prompt.isEmpty ? L10n.text("暗房助手") : prompt
        )
        defer {
            if agentController.activeSessionID == sessionID {
                agentController.releaseTakeover(sessionID: sessionID, revoke: flag.isCancelled)
            }
        }

        let initialPreview = try await renderZeroWriteAgentPreview(changes: [:], mode: "diff", units: "ui", maxEdge: 768)
        let anchors = collectInitialAgentAnchors(previewBase64: initialPreview.encodedBase64)

        let controller = agentController
        let modelRef = self
        let knownFilms = films
        let heldFilmID = selectedFilmID
        let adapter = DarkroomEnvironmentAdapter(
            isHDREditing: {
                await MainActor.run { modelRef.settings.isHDREditing }
            },
            currentSettings: {
                await MainActor.run { modelRef.settings }
            },
            currentStateUI: {
                await MainActor.run {
                    AgentV25ParameterMapper.snapshotUIState(
                        from: modelRef.settings,
                        filmID: modelRef.selectedFilmID,
                        activePhotoPath: modelRef.file?.path,
                        windowID: controller.windowID,
                        isRaw: modelRef.file.map { !RenderEngine.isRasterInput($0) } ?? false
                    )
                }
            },
            currentScopes: {
                try await modelRef.computeCurrentAgentScopes()
            },
            renderZeroWritePreview: { changes in
                let rawDict = changes.mapValues(\.foundationObject)
                let preview = try await modelRef.renderZeroWriteAgentPreview(
                    changes: rawDict,
                    mode: "diff",
                    units: "ui",
                    maxEdge: 768, disambiguateDiffTargets: false
                )
                return (scopes: preview.scopes, jpegBase64: preview.encodedBase64)
            },
            onStepProgress: { step in
                Task { @MainActor in
                    if !flag.isCancelled { controller.appendOrUpdateStep(step) }
                }
            },
            isCancelled: {
                flag.isCancelled
            },
            isKnownLook: { lookVal in
                AgentV25ParameterMapper.isLookReferenceKnown(lookVal.foundationObject, films: knownFilms, heldFilmID: heldFilmID)
            }
        )

        let orchestrator = DarkroomAgentOrchestrator(vlmClient: resolvedClient)
        let skillProfile = agentController.settingsStore.skillProfile
        let customSkillMD = agentController.settingsStore.loadActiveCustomSkillMarkdown()
        let runResult: DarkroomAgentRunResult
        do {
            runResult = try await orchestrator.run(
                userPrompt: prompt,
                anchors: anchors,
                adapter: adapter,
                initialPreviewJPEGBase64: initialPreview.encodedBase64,
                confirmLargeJump: confirmLargeJump,
                skillProfile: skillProfile,
                customSkillMarkdown: customSkillMD
            )
        } catch {
            throw flag.isCancelled ? CancellationError() : error
        }
        // 最后一次渲染期间也可能被停止或换照片，算完的建议不能再摆出来。
        guard !flag.isCancelled, sourceRevision == openedPhoto else { throw CancellationError() }

        agentController.appliedProposalID = nil
        agentController.appliedProposalEdit = nil
        let rawProposal = DarkroomAssistantProposal(
            prompt: prompt,
            proposedChanges: runResult.proposedChanges,
            targetSettings: settings,
            targetFilmID: selectedFilmID,
            steps: runResult.steps,
            finalScopes: runResult.finalScopes,
            convergenceTriggered: runResult.convergenceTriggered,
            jumpCheck: runResult.jumpCheck,
            requiresJumpConfirmation: runResult.requiresJumpConfirmation,
            jumpConfirmed: confirmLargeJump || !runResult.requiresJumpConfirmation,
            previewJPEGBase64: runResult.previewJPEGBase64,
            photoPath: photo,
            baseMasks: baseMasks
        )
        let resolved = resolveDarkroomProposal(rawProposal)
        var proposal = rawProposal
        proposal.targetSettings = resolved.targetSettings
        proposal.targetFilmID = resolved.targetFilmID

        agentController.assistantProposal = proposal
        // 分析时用户关掉了侧栏：建议留着，试看不自己打开。
        if agentController.assistantSidebarOpen || !sidebarWasOpen {
            agentController.setPreviewOverride(settings: resolved.targetSettings, filmID: resolved.targetFilmID, proposal: proposal)
        }
        schedule(forceExact: true)
        return proposal
    }


    public func handleAgentRpc(method: String, params: [String: Any]) async throws -> [String: Any] {
        switch method {
        case "capabilities":
            return try await MainActor.run {
                try agentController.ensureExternalTakeoverEnabled()
                let cap = AdjustmentFieldSpec.v25Capabilities
                return [
                    "recipe_schema_version": cap.recipeSchemaVersion,
                    "ipc_protocol_version": cap.ipcProtocolVersion,
                    "total_parameters": cap.totalParameters,
                    "transferable_parameters": cap.transferableParameters,
                    "local_only_parameters": cap.localOnlyParameters,
                    "groups": cap.groups,
                    "supported_modes": cap.supportedModes,
                    "provenance_sources": cap.provenanceSources,
                    "supports_local_masks": true,
                    "guardrails": [
                        "clamp_non_finite": true,
                        "jump_confirm_exposure_ev": AgentV25ParameterMapper.maxLargeJumpExposureEV,
                        "jump_confirm_shadows": AgentV25ParameterMapper.maxLargeJumpShadowsUI,
                    ],
                    "window_id": agentController.windowID,
                ]
            }

        case "get_state":
            return try await MainActor.run {
                try agentController.ensureExternalTakeoverEnabled()
                if let active = agentController.activeSessionID, agentController.isSessionRevoked(active) {
                    throw AgentRpcError(code: .userRevoked, message: "Agent session revoked", data: ["window_id": .string(agentController.windowID)])
                }
                let isRaw = file.map { !RenderEngine.isRasterInput($0) } ?? false
                var payload = AgentV25ParameterMapper.snapshotUIState(
                    from: settings,
                    filmID: selectedFilmID,
                    activePhotoPath: file?.path,
                    windowID: agentController.windowID,
                    isRaw: isRaw
                ).mapValues(\.foundationObject)
                // HDR 里的回复不列蒙版，不能算读过。
                agentController.recordAgentRead(
                    photo: file.map(canonicalSnapshotPhotoKey), masks: settings.isHDREditing ? nil : settings.localMasks ?? .init()
                )
                payload["takeover_locked"] = agentController.isTakeoverLocked
                payload["active_session_id"] = agentController.activeSessionID ?? NSNull()
                return payload
            }

        case "apply_edits":
            let (photo, sessionID) = try await beginAgentEditRequest(params)
            guard let changes = params["changes"] as? [String: Any] else {
                throw AgentRpcError(code: .invalidParams, message: "apply_edits requires changes object")
            }
            let topLevelMaskStack = params["mask_stack"]
            guard let provDict = params["provenance"] as? [String: Any],
                  let sourceKindRaw = provDict["source_kind"] as? String,
                  let sourceKind = AgentSessionSourceKind(rawValue: sourceKindRaw),
                  let sourceNote = provDict["source_note"] as? String else {
                throw AgentRpcError(
                    code: .invalidParams,
                    message: "apply_edits requires provenance {source_kind: agent_mcp|agent_cli|agent_assistant, source_note}"
                )
            }
            let mode = (params["mode"] as? String) ?? "diff"
            let units = (params["units"] as? String) ?? "ui"
            let confirmJump = (params["confirm_large_jump"] as? Bool) ?? false
            let sourceTimestampMs = (provDict["source_timestamp_ms"] as? NSNumber)?.int64Value
            let undoLabel = params["undo_group_label"] as? String

            return try await executeApplyEditsRpc(
                photo: photo,
                sessionID: sessionID,
                changes: changes,
                topLevelMaskStack: topLevelMaskStack,
                mode: mode,
                units: units,
                confirmJump: confirmJump,
                sourceKind: sourceKind,
                sourceNote: sourceNote,
                sourceTimestampMs: sourceTimestampMs,
                undoLabel: undoLabel
            )

        case "render_preview":
            try await MainActor.run {
                try agentController.ensureExternalTakeoverEnabled()
                try requireAgentPhoto(params)
            }
            let overrideObj = params["adjustments_override"] as? [String: Any]
            var rawChanges: [String: Any]
            let units: String
            if let nested = overrideObj?["changes"] as? [String: Any] {
                rawChanges = nested
                units = (overrideObj?["units"] as? String) ?? "ui"
                if let maskStack = overrideObj?["mask_stack"] {
                    AgentV25AdvancedMapper.addMaskStack(maskStack, to: &rawChanges)
                }
            } else if let overrideObj {
                rawChanges = overrideObj
                units = (params["units"] as? String) ?? "ui"
            } else {
                rawChanges = [:]
                units = "ui"
            }
            let maxEdge = (params["max_edge_px"] as? NSNumber)?.intValue
                ?? (params["max_edge"] as? NSNumber)?.intValue
                ?? 1024
            let format = (params["format"] as? String) ?? "jpeg"
            let preview = try await renderZeroWriteAgentPreview(
                changes: rawChanges,
                mode: "diff",
                units: units,
                maxEdge: maxEdge,
                format: format
            )
            let (winID, renditionStr) = await MainActor.run {
                (agentController.windowID, settings.isHDREditing ? "hdr" : "sdr")
            }
            return [
                "zero_write": true,
                "window_id": winID,
                "rendition": renditionStr,
                "color_space": "sRGB",
                "format": preview.format,
                "width": preview.width,
                "height": preview.height,
                "mime_type": preview.mimeType,
                "image_base64": preview.encodedBase64,
                "scopes": preview.scopes.toJSONObject().mapValues(\.foundationObject),
            ]

        case "get_scopes":
            try await MainActor.run {
                try agentController.ensureExternalTakeoverEnabled()
                try requireAgentPhoto(params)
            }
            let reqAnchors = AgentBshAnalyzer.parseScopeAnchorRequests(from: params)
            let scopes = try await computeCurrentAgentScopes(requestedAnchors: reqAnchors)
            let winID = await MainActor.run { agentController.windowID }
            var out = scopes.toJSONObject().mapValues(\.foundationObject)
            out["window_id"] = winID
            return out

        case "release", "stop":
            let sessionID = (params["session_id"] as? String) ?? ""
            let isStop = (method == "stop")
            return await MainActor.run {
                if sessionID.isEmpty {
                    agentController.stopActiveTakeover()
                } else {
                    agentController.releaseTakeover(sessionID: sessionID, revoke: isStop)
                }
                return [
                    "released": true,
                    "revoked": isStop,
                    "window_id": agentController.windowID,
                    "session_id": sessionID,
                ]
            }

        default:
            throw AgentRpcError(code: .methodNotFound, message: "Method not found: \(method)")
        }
    }

    @MainActor
    private func executeApplyEditsRpc(
        photo: String,
        sessionID: String,
        changes: [String: Any],
        topLevelMaskStack: Any? = nil,
        mode: String,
        units: String,
        confirmJump: Bool,
        sourceKind: AgentSessionSourceKind,
        sourceNote: String,
        sourceTimestampMs: Int64?,
        undoLabel: String?
    ) async throws -> [String: Any] {
        let startedHere = agentController.activeSessionID != sessionID
        let approved: Bool
        do {
            try ensureAgentCanEdit(sourceNote: sourceNote)
            try settleBeforeAgentEdit()
            approved = try await agentController.requestTakeoverApprovalIfNeeded(
                sessionID: sessionID,
                sourceKind: sourceKind,
                sourceNote: sourceNote
            )
        } catch let error as AgentRpcError {
            // 问过用户的（没人回答）留一步，还没问就拒绝的只在状态栏说。
            if let notice = error.uiMessage {
                if error.code == .userRevoked {
                    reportAgentEdit(sourceNote: sourceNote, fields: [], notice: notice, failed: true)
                } else {
                    showAgentNotice(notice)
                }
            }
            throw error
        }

        var effectiveChanges = changes
        if let topLevelMaskStack {
            AgentV25AdvancedMapper.addMaskStack(topLevelMaskStack, to: &effectiveChanges)
        }

        do {
            try confirmAgentPhoto(
                photo, sessionID: sessionID, approved: approved, startedHere: startedHere, sourceNote: sourceNote
            )
            let applied = try applyAgentMutation(
                sessionID: sessionID,
                changes: effectiveChanges,
                mode: mode,
                units: units,
                confirmLargeJump: confirmJump,
                sourceKind: sourceKind,
                sourceNote: sourceNote,
                sourceTimestampMs: sourceTimestampMs,
                knownMasks: agentController.agentRead.flatMap { $0.photo == photo ? $0.masks : nil },
                undoGroupLabel: undoLabel
            )
            agentController.recordAgentEdit(photo: photo, before: applied.heldMasks, after: settings.localMasks ?? .init())
            let stepNotice = applied.uiRefusal ?? (applied.notes.isEmpty ? nil : applied.notes.joined(separator: " · "))
            reportAgentEdit(sourceNote: sourceNote, fields: applied.appliedFields, notice: stepNotice)
            let isRaw = file.map { !RenderEngine.isRasterInput($0) } ?? false
            let state = AgentV25ParameterMapper.snapshotUIState(
                from: settings,
                filmID: selectedFilmID,
                activePhotoPath: file?.path,
                windowID: agentController.windowID,
                isRaw: isRaw
            ).mapValues(\.foundationObject)

            var response: [String: Any] = [
                "applied": true,
                "window_id": agentController.windowID,
                "session_id": sessionID,
                "baseline_snapshot_id": applied.baselineSnapshot?.snapshotID ?? NSNull(),
                "applied_fields": applied.appliedFields,
                "clamped_fields": applied.clampedFields,
                "state_ui": (state["state_ui"] as? [String: Any]) ?? [:],
                "provenance": [
                    "source_kind": sourceKind.rawValue,
                    "source_note": sourceNote,
                    "source_timestamp_ms": sourceTimestampMs ?? Int64(Date().timeIntervalSince1970 * 1000),
                ],
                "state": state,
            ]
            if let maskEdit = applied.maskEdit { response["mask_edit"] = maskEdit }
            if !applied.notes.isEmpty { response["notes"] = applied.notes }
            return response
        } catch {
            let reason = (error as? AgentRpcError)?.uiMessage ?? L10n.text("AI 助手的修改没有应用。")
            reportAgentEdit(sourceNote: sourceNote, fields: [], notice: reason, failed: true)
            throw error
        }
    }
}
