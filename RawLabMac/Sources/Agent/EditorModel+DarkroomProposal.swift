import Foundation
@preconcurrency import RawLabKit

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
    public var baseMasks: LocalMaskStackSettings

    public init(
        prompt: String,
        proposedChanges: [String: JSONValue],
        targetSettings: Adjustments,
        targetFilmID: String,
        steps: [DarkroomStepTrace],
        finalScopes: AgentScopesMetrics,
        convergenceTriggered: Bool,
        jumpCheck: AgentJumpCheckResult,
        requiresJumpConfirmation: Bool,
        jumpConfirmed: Bool,
        previewJPEGBase64: String?,
        baseMasks: LocalMaskStackSettings = .init()
    ) {
        self.prompt = prompt
        self.proposedChanges = proposedChanges
        self.targetSettings = targetSettings
        self.targetFilmID = targetFilmID
        self.steps = steps
        self.finalScopes = finalScopes
        self.convergenceTriggered = convergenceTriggered
        self.jumpCheck = jumpCheck
        self.requiresJumpConfirmation = requiresJumpConfirmation
        self.jumpConfirmed = jumpConfirmed
        self.previewJPEGBase64 = previewJPEGBase64
        self.baseMasks = baseMasks
    }

    public var isEmpty: Bool { proposedChanges.isEmpty }
}

public struct ResolvedDarkroomProposal: Equatable, Sendable {
    public var changes: [String: JSONValue]
    public var targetSettings: Adjustments
    public var targetFilmID: String
    public var masksSkippedBecauseChanged: Bool
}

extension EditorModel {
    /// 照片蒙版在提案生成后被用户改动过时，跳过蒙版部分只保留其余修改，确保预览与应用一致。
    public func resolveDarkroomProposal(_ proposal: DarkroomAssistantProposal) -> ResolvedDarkroomProposal {
        let touchesMasks = proposal.proposedChanges.keys.contains {
            AgentV25AdvancedMapper.resolveCanonicalFieldID($0) == "local.masks"
        }
        let masksChanged = settings.localMaskSettings != proposal.baseMasks
        let skipMasks = touchesMasks && masksChanged
        let resolvedChanges = skipMasks
            ? proposal.proposedChanges.filter { AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) != "local.masks" }
            : proposal.proposedChanges

        if !masksChanged {
            return ResolvedDarkroomProposal(
                changes: resolvedChanges,
                targetSettings: proposal.targetSettings,
                targetFilmID: proposal.targetFilmID,
                masksSkippedBecauseChanged: false
            )
        }

        var candidateSettings = settings
        var candidateFilmID = selectedFilmID
        if !resolvedChanges.isEmpty {
            _ = try? AgentV25ParameterMapper.applyChanges(
                resolvedChanges.mapValues(\.foundationObject),
                to: &candidateSettings,
                filmID: &candidateFilmID,
                films: films,
                mode: "diff",
                units: "ui",
                asShotWB: settings.asShotWhiteBalance,
                disambiguateDiffTargets: false
            )
        }
        return ResolvedDarkroomProposal(
            changes: resolvedChanges,
            targetSettings: candidateSettings,
            targetFilmID: candidateFilmID,
            masksSkippedBecauseChanged: skipMasks
        )
    }

    @MainActor
    public func toggleAssistantZeroWritePreview(_ proposal: DarkroomAssistantProposal?, enabled: Bool) {
        if enabled, let proposal {
            let resolved = resolveDarkroomProposal(proposal)
            agentController.setPreviewOverride(
                settings: resolved.targetSettings,
                filmID: resolved.targetFilmID,
                proposal: proposal
            )
        } else {
            agentController.clearPreviewOverride()
        }
        schedule(forceExact: true)
    }

    @MainActor
    @discardableResult
    public func applyDarkroomProposal(_ proposal: DarkroomAssistantProposal, confirmLargeJump: Bool = false) throws -> EditSnapshotEntry? {
        let resolved = resolveDarkroomProposal(proposal)
        if resolved.changes.isEmpty {
            agentController.clearPreviewOverride()
            if resolved.masksSkippedBecauseChanged {
                agentController.statusMessage = L10n.text("蒙版在生成建议后已被修改，已保留当前蒙版。")
            }
            schedule(forceExact: true)
            return nil
        }

        let sessionID = "assistant-apply-\(UUID().uuidString.lowercased())"
        let note = proposal.prompt.isEmpty ? "Darkroom Assistant adjustment" : String(proposal.prompt.prefix(240))
        let res = try applyAgentMutation(
            sessionID: sessionID,
            changes: resolved.changes.mapValues(\.foundationObject),
            mode: "diff",
            units: "ui",
            confirmLargeJump: confirmLargeJump || proposal.jumpConfirmed,
            sourceKind: .agentAssistant,
            sourceNote: note,
            undoGroupLabel: "Assistant: \(note)",
            disambiguateDiffTargets: false
        )
        agentController.statusMessage = resolved.masksSkippedBecauseChanged
            ? L10n.text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。")
            : nil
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
        let resolved = resolveDarkroomProposal(proposal)
        let targetState = MacPhotoEditState(
            settings: resolved.targetSettings,
            filmID: resolved.targetSettings.masterRecipeID != nil ? "" : resolved.targetFilmID,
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
}
