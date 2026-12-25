import AppKit
import CoreGraphics
import Foundation
import ImageIO
@preconcurrency import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

public struct DarkroomAssistantProposal: Equatable, Sendable {
    public var prompt: String
    public var proposedChanges: [String: JSONValue]
    public var targetSettings: Adjustments
    public var targetFilmID: String
    public var steps: [DarkroomStepTrace]
    public var finalScopes: AgentScopesMetrics
    public var convergenceTriggered: Bool
    public var jumpCheck: AgentJumpCheckResult
    public var requiresJumpConfirmation: Bool
    public var jumpConfirmed: Bool
    public var previewJPEGBase64: String?

    public var isEmpty: Bool { proposedChanges.isEmpty }
}

extension EditorModel: AgentWindowRpcHandler {
    public var isAgentTakeoverLocked: Bool {
        agentController.isTakeoverLocked
    }

    public var isExternalTakeoverActive: Bool {
        agentController.isTakeoverActive && agentController.activeSourceKind != .agentAssistant
    }

    public var activeAgentPreviewSettings: Adjustments? {
        guard geometryDraft == nil, agentController.isAssistantPreviewActive else { return nil }
        return agentController.assistantPreviewSettings
    }

    public var activeAgentPreviewFilmID: String? {
        guard geometryDraft == nil, agentController.isAssistantPreviewActive else { return nil }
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
    public func collectAgentRegionAnchors() -> [AgentRegionAnchor] {
        var result: [AgentRegionAnchor] = []
        let image = inspectionAfterImage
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
        guard let image = inspectionAfterImage else {
            throw AgentRpcError(code: .invalidParams, message: "No active rendered photo available")
        }
        let anchorSpecs = (requestedAnchors?.isEmpty == false) ? requestedAnchors! : collectAgentAnchorSpecs()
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
        format: String = "jpeg", disambiguateDiffTargets: Bool = true
    ) async throws -> (settings: Adjustments, filmID: String, scopes: AgentScopesMetrics, width: Int, height: Int, mimeType: String, format: String, encodedBase64: String) {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo is currently open")
        }
        var candidateSettings = settings
        var candidateFilmID = selectedFilmID
        let currentFilms = films
        let asShot = settings.asShotWhiteBalance

        // 预览没有 clamped_fields，蒙版没被接受时只能报错，否则代理会把没改过的画面当成结果。
        let masks = try AgentV25AdvancedMapper.resolvingImageMasks(in: changes, from: settings.localMaskSettings, isHDREditing: settings.isHDREditing)
        if let refusal = masks.refusal { throw AgentRpcError(code: .invalidParams, message: refusal) }
        try AgentV25ParameterMapper.applyChanges(
            masks.changes,
            to: &candidateSettings,
            filmID: &candidateFilmID,
            films: currentFilms,
            mode: mode,
            units: units,
            asShotWB: asShot, disambiguateDiffTargets: disambiguateDiffTargets
        )

        let lutURL: URL? = candidateSettings.masterRecipe?.lutURL(forSettingsVersion: candidateSettings.recipeSettingsVersion)
            ?? resolvedAgentFilm(for: candidateFilmID)?.url
        let anchorSpecs = collectAgentAnchorSpecs()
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
        undoGroupLabel: String? = nil, disambiguateDiffTargets: Bool = true
    ) throws -> (baselineSnapshot: EditSnapshotEntry, appliedFields: [String], clampedFields: [String]) {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo is currently open")
        }
        guard !exporting, !importing, !aiState.isRunning, geometryDraft == nil else {
            throw AgentRpcError(code: .busy, message: "Editor is currently busy or in geometry draft")
        }

        let noteCodepoints = sourceNote.unicodeScalars.count
        guard noteCodepoints <= 512,
              !sourceNote.unicodeScalars.contains(where: { $0.value == 0 }) else {
            throw AgentRpcError(code: .invalidParams, message: "Invalid provenance source_note")
        }

        let currentUI = AgentV25ParameterMapper.snapshotUIState(
            from: settings,
            filmID: selectedFilmID,
            activePhotoPath: file.path,
            windowID: agentController.windowID,
            isRaw: !RenderEngine.isRasterInput(file)
        )["state_ui"]?.objectValue ?? [:]

        let clampReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            try AgentV25AdvancedMapper.resolvingImageMasks(in: changes, from: settings.localMaskSettings, isHDREditing: settings.isHDREditing).changes,
            mode: mode,
            currentUIState: currentUI,
            isHDREditing: settings.isHDREditing,
            allowLocalMasks: true, disambiguateDiffTargets: disambiguateDiffTargets
        )

        if units != "protocol" {
            let jump = AgentV25ParameterMapper.checkLargeJump(
                changes: clampReport.sanitizedChanges,
                mode: mode,
                currentSettings: settings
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

        if scheduler.interacting { setInteracting(false) }
        _ = saveEdits()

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

        var nextSettings = settings
        var nextFilmID = selectedFilmID
        let appliedClamped = try AgentV25ParameterMapper.applyChanges(
            changes,
            to: &nextSettings,
            filmID: &nextFilmID,
            films: films,
            mode: mode,
            units: units,
            asShotWB: settings.asShotWhiteBalance, disambiguateDiffTargets: disambiguateDiffTargets
        )
        if sourceUsesSDRFallback {
            nextSettings.hdr = expected.state?.settings.hdr
        }

        let baselineSnapshot: EditSnapshotEntry
        let baselineOptions: PreAgentAutoSnapshotOptions?
        if let existingBaseline = agentController.baselineSnapshot(forSession: sessionID) {
            baselineSnapshot = existingBaseline
            baselineOptions = nil
        } else {
            let baseName = L10n.text("接管前基准")
            let existingNames = Set((try? store.listSnapshots(for: identity.path, rendition: snapshotRendition).snapshots.map(\.name)) ?? [])
            var candidateName = baseName
            if existingNames.contains(candidateName) {
                var counter = 2
                while existingNames.contains("\(baseName) (\(counter))") {
                    counter += 1
                }
                candidateName = "\(baseName) (\(counter))"
            }
            let opts = PreAgentAutoSnapshotOptions(
                sessionID: sessionID,
                snapshotName: candidateName
            )
            baselineSnapshot = try store.ensurePreAgentBaselineSnapshot(
                for: identity,
                options: opts
            )
            agentController.recordBaselineSnapshot(baselineSnapshot, forSession: sessionID)
            baselineOptions = opts
        }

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
            throw AgentRpcError(
                code: .internalError,
                message: outcome.error.map { adjustmentErrorMessage($0) } ?? "Failed to apply agent mutation"
            )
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

        return (baselineSnapshot, Array(clampReport.sanitizedChanges.keys).sorted(), appliedClamped)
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
        guard file != nil else {
            throw AgentRpcError(code: .invalidParams, message: "Open a photo before running Darkroom Assistant")
        }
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
                if !consentOK {
                    throw AgentRpcError(code: .userRevoked, message: "Cloud VLM upload consent declined")
                }
            }
            let updatedConfig = agentController.settingsStore.vlmConfig
            let finalClient = HttpAgentVlmClient(config: updatedConfig, apiKey: key)
            try finalClient.validatePreconditions(willUploadImage: true)
            resolvedClient = finalClient
        }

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
        let anchors = collectAgentRegionAnchors()

        let controller = agentController
        let modelRef = self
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
                    controller.appendOrUpdateStep(step)
                }
            },
            isCancelled: {
                flag.isCancelled
            }
        )

        let orchestrator = DarkroomAgentOrchestrator(vlmClient: resolvedClient)
        let skillProfile = agentController.settingsStore.skillProfile
        let customSkillMD = agentController.settingsStore.loadActiveCustomSkillMarkdown()
        let runResult = try await orchestrator.run(
            userPrompt: prompt,
            anchors: anchors,
            adapter: adapter,
            initialPreviewJPEGBase64: initialPreview.encodedBase64,
            confirmLargeJump: confirmLargeJump,
            skillProfile: skillProfile,
            customSkillMarkdown: customSkillMD
        )

        var targetSettings = settings
        var targetFilmID = selectedFilmID
        try AgentV25ParameterMapper.applyChanges(
            runResult.proposedChanges.mapValues(\.foundationObject),
            to: &targetSettings,
            filmID: &targetFilmID,
            films: films,
            mode: "diff",
            units: "ui",
            asShotWB: settings.asShotWhiteBalance, disambiguateDiffTargets: false
        )

        agentController.setPreviewOverride(settings: targetSettings, filmID: targetFilmID)
        schedule(forceExact: true)

        return DarkroomAssistantProposal(
            prompt: prompt,
            proposedChanges: runResult.proposedChanges,
            targetSettings: targetSettings,
            targetFilmID: targetFilmID,
            steps: runResult.steps,
            finalScopes: runResult.finalScopes,
            convergenceTriggered: runResult.convergenceTriggered,
            jumpCheck: runResult.jumpCheck,
            requiresJumpConfirmation: runResult.requiresJumpConfirmation,
            jumpConfirmed: confirmLargeJump || !runResult.requiresJumpConfirmation,
            previewJPEGBase64: runResult.previewJPEGBase64
        )
    }

    @MainActor
    public func toggleAssistantZeroWritePreview(_ proposal: DarkroomAssistantProposal?, enabled: Bool) {
        if enabled, let proposal {
            agentController.setPreviewOverride(settings: proposal.targetSettings, filmID: proposal.targetFilmID)
        } else {
            agentController.clearPreviewOverride()
        }
        schedule(forceExact: true)
    }

    @MainActor
    @discardableResult
    public func applyDarkroomProposal(_ proposal: DarkroomAssistantProposal, confirmLargeJump: Bool = false) throws -> EditSnapshotEntry {
        let sessionID = "assistant-apply-\(UUID().uuidString.lowercased())"
        let note = proposal.prompt.isEmpty ? "Darkroom Assistant adjustment" : String(proposal.prompt.prefix(240))
        let res = try applyAgentMutation(
            sessionID: sessionID,
            changes: proposal.proposedChanges.mapValues(\.foundationObject),
            mode: "diff",
            units: "ui",
            confirmLargeJump: confirmLargeJump || proposal.jumpConfirmed,
            sourceKind: .agentAssistant,
            sourceNote: note,
            undoGroupLabel: "Assistant: \(note)", disambiguateDiffTargets: false
        )
        agentController.showRecentEditBanner(
            baselineSnapshot: res.baselineSnapshot,
            photoPath: res.baselineSnapshot.photoKey,
            sourceKind: .agentAssistant,
            summary: note
        )
        return res.baselineSnapshot
    }

    @MainActor
    public func saveDarkroomProposalAsPreset(_ proposal: DarkroomAssistantProposal, name: String) throws -> AdjustmentPreset {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo open")
        }
        let targetState = MacPhotoEditState(
            settings: proposal.targetSettings,
            filmID: proposal.targetSettings.masterRecipeID != nil ? "" : proposal.targetFilmID,
            updatedAt: Date()
        )
        let context = adjustmentTransferContext(for: file)
        let scope = AdjustmentTransferScope.custom(adjustmentTransferFields)
        _ = try requireAdjustmentSession()
        guard let store = editStore else {
            throw AgentRpcError(code: .internalError, message: "Edit store unavailable")
        }
        let scratchSession = AdjustmentTransferSession(store: store)
        let payload = try scratchSession.copy(scope: scope, snapshot: targetState, context: context)
        let preset = try presetStore.create(name: name, payload: payload)
        presetLibraryRevision &+= 1
        return preset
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
                payload["takeover_locked"] = agentController.isTakeoverLocked
                payload["active_session_id"] = agentController.activeSessionID ?? NSNull()
                return payload
            }

        case "apply_edits":
            guard var changes = params["changes"] as? [String: Any] else {
                throw AgentRpcError(code: .invalidParams, message: "apply_edits requires changes object")
            }
            if let topLevelMaskStack = params["mask_stack"] {
                AgentV25AdvancedMapper.addMaskStack(topLevelMaskStack, to: &changes, stored: await MainActor.run { settings.localMaskSettings })
            }
            let explicitSessionID = (params["session_id"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines)
            let sessionID: String = await MainActor.run {
                if let explicitSessionID, !explicitSessionID.isEmpty {
                    return explicitSessionID
                }
                if agentController.isTakeoverActive, let active = agentController.activeSessionID {
                    return active
                }
                return "ipc-\(UUID().uuidString.lowercased())"
            }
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
                sessionID: sessionID,
                changes: changes,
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
            }
            let overrideObj = params["adjustments_override"] as? [String: Any]
            var rawChanges: [String: Any]
            let units: String
            if let nested = overrideObj?["changes"] as? [String: Any] {
                rawChanges = nested
                units = (overrideObj?["units"] as? String) ?? "ui"
            } else if let overrideObj {
                rawChanges = overrideObj
                units = (params["units"] as? String) ?? "ui"
            } else {
                rawChanges = [:]
                units = "ui"
            }
            if let maskStack = overrideObj?["mask_stack"] {
                AgentV25AdvancedMapper.addMaskStack(maskStack, to: &rawChanges, stored: await MainActor.run { settings.localMaskSettings })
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
        sessionID: String,
        changes: [String: Any],
        mode: String,
        units: String,
        confirmJump: Bool,
        sourceKind: AgentSessionSourceKind,
        sourceNote: String,
        sourceTimestampMs: Int64?,
        undoLabel: String?
    ) async throws -> [String: Any] {
        if let readOnly = await MainActor.run(body: { remoteReadOnlyReason }) {
            throw AgentRpcError(code: .invalidParams, message: readOnly)
        }
        try await agentController.requestTakeoverApprovalIfNeeded(
            sessionID: sessionID,
            sourceKind: sourceKind,
            sourceNote: sourceNote
        )

        let stepIdx = agentController.steps.count + 1
        agentController.appendOrUpdateStep(AgentStepRecord(
            stepIndex: stepIdx,
            title: sourceNote.isEmpty ? "Apply edits (\(sourceKind.rawValue))" : sourceNote,
            detail: "\(changes.count) parameter(s)",
            status: .running
        ))

        do {
            let applied = try applyAgentMutation(
                sessionID: sessionID,
                changes: changes,
                mode: mode,
                units: units,
                confirmLargeJump: confirmJump,
                sourceKind: sourceKind,
                sourceNote: sourceNote,
                sourceTimestampMs: sourceTimestampMs,
                undoGroupLabel: undoLabel
            )
            agentController.appendOrUpdateStep(AgentStepRecord(
                stepIndex: stepIdx,
                title: sourceNote.isEmpty ? "Applied \(applied.appliedFields.count) edits" : sourceNote,
                detail: applied.appliedFields.joined(separator: ", "),
                status: .completed
            ))
            let isRaw = file.map { !RenderEngine.isRasterInput($0) } ?? false
            let state = AgentV25ParameterMapper.snapshotUIState(
                from: settings,
                filmID: selectedFilmID,
                activePhotoPath: file?.path,
                windowID: agentController.windowID,
                isRaw: isRaw
            ).mapValues(\.foundationObject)

            return [
                "applied": true,
                "window_id": agentController.windowID,
                "session_id": sessionID,
                "baseline_snapshot_id": applied.baselineSnapshot.snapshotID,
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
        } catch {
            agentController.appendOrUpdateStep(AgentStepRecord(
                stepIndex: stepIdx,
                title: sourceNote.isEmpty ? "Failed" : sourceNote,
                detail: error.localizedDescription,
                status: .failed
            ))
            throw error
        }
    }
}
