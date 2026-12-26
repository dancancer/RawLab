import Foundation
@preconcurrency import RawLabKit

public struct DarkroomAssistantProposal: Equatable, Sendable {
    public var id: UUID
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
        id: UUID = UUID(),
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
        self.id = id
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

struct DarkroomProposalResolutionCache {
    struct Entry {
        let proposal: DarkroomAssistantProposal
        let settings: Adjustments
        let filmID: String
        let applied: Bool
        let resolved: ResolvedDarkroomProposal
    }

    struct MaskEntry {
        let proposalID: UUID
        let baseMasks: LocalMaskStackSettings
        let rawMaskValue: JSONValue
        let resolvedMasks: LocalMaskStackSettings
    }

    var lastEntry: Entry?
    var lastMasks: MaskEntry?
    var resolutionCount: Int = 0
    var maskDecodeCount: Int = 0

    mutating func clear() {
        lastEntry = nil
        lastMasks = nil
    }
}

extension EditorModel {
    public var darkroomProposalResolutionCountForTesting: Int { darkroomProposalCache.resolutionCount }
    public var darkroomProposalMaskDecodeCountForTesting: Int { darkroomProposalCache.maskDecodeCount }

    public func resetDarkroomProposalMetricsForTesting() {
        darkroomProposalCache.resolutionCount = 0
        darkroomProposalCache.maskDecodeCount = 0
    }

    public func isDarkroomProposalApplied(_ proposal: DarkroomAssistantProposal) -> Bool {
        agentController.appliedProposalID == proposal.id
    }

    /// 照片蒙版在提案生成后被用户改动过时，跳过蒙版部分只保留其余修改，确保预览与应用一致。
    /// 同一 (proposal, settings, filmID, applied) 组合复用缓存，且未变动的提案蒙版只解码一次，避免拖动滑块卡顿主线程。
    public func resolveDarkroomProposal(_ proposal: DarkroomAssistantProposal) -> ResolvedDarkroomProposal {
        let applied = isDarkroomProposalApplied(proposal)
        if let entry = darkroomProposalCache.lastEntry,
           entry.applied == applied,
           entry.filmID == selectedFilmID,
           entry.proposal.id == proposal.id,
           entry.proposal.proposedChanges == proposal.proposedChanges,
           entry.proposal.baseMasks == proposal.baseMasks,
           entry.settings == settings {
            return entry.resolved
        }

        darkroomProposalCache.resolutionCount += 1
        if applied {
            let resolved = ResolvedDarkroomProposal(
                changes: [:],
                targetSettings: settings,
                targetFilmID: selectedFilmID,
                masksSkippedBecauseChanged: false
            )
            darkroomProposalCache.lastEntry = .init(
                proposal: proposal, settings: settings, filmID: selectedFilmID, applied: true, resolved: resolved
            )
            return resolved
        }

        let maskEntry = proposal.proposedChanges.first {
            AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) == "local.masks"
        }
        let touchesMasks = maskEntry != nil
        let masksChanged = settings.localMaskSettings != proposal.baseMasks
        let skipMasks = touchesMasks && masksChanged
        let resolvedChanges = skipMasks
            ? proposal.proposedChanges.filter { AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) != "local.masks" }
            : proposal.proposedChanges

        var candidateSettings = settings
        var candidateFilmID = selectedFilmID

        if let maskEntry, !skipMasks, !settings.isHDREditing {
            // 照片蒙版未变时只对提案蒙版解码一次并复用，后续拖动全局滑块仅增量应用非蒙版字段，不重复解压栅格数据。
            let nonMaskChanges = resolvedChanges.filter {
                AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) != "local.masks"
            }
            if !nonMaskChanges.isEmpty {
                _ = try? AgentV25ParameterMapper.applyChanges(
                    nonMaskChanges.mapValues(\.foundationObject),
                    to: &candidateSettings,
                    filmID: &candidateFilmID,
                    films: films,
                    mode: "diff",
                    units: "ui",
                    asShotWB: settings.asShotWhiteBalance,
                    disambiguateDiffTargets: false
                )
            }
            let resolvedMasks: LocalMaskStackSettings
            if let cached = darkroomProposalCache.lastMasks,
               cached.proposalID == proposal.id,
               cached.baseMasks == proposal.baseMasks,
               cached.rawMaskValue == maskEntry.value {
                resolvedMasks = cached.resolvedMasks
            } else {
                darkroomProposalCache.maskDecodeCount += 1
                var maskScratch = settings
                var scratchFilm = selectedFilmID
                _ = try? AgentV25ParameterMapper.applyChanges(
                    [maskEntry.key: maskEntry.value.foundationObject],
                    to: &maskScratch,
                    filmID: &scratchFilm,
                    films: films,
                    mode: "diff",
                    units: "ui",
                    asShotWB: settings.asShotWhiteBalance,
                    disambiguateDiffTargets: false
                )
                resolvedMasks = maskScratch.localMaskSettings
                darkroomProposalCache.lastMasks = .init(
                    proposalID: proposal.id,
                    baseMasks: proposal.baseMasks,
                    rawMaskValue: maskEntry.value,
                    resolvedMasks: resolvedMasks
                )
            }
            candidateSettings.localMaskSettings = resolvedMasks
        } else if !resolvedChanges.isEmpty {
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

        let resolved = ResolvedDarkroomProposal(
            changes: resolvedChanges,
            targetSettings: candidateSettings,
            targetFilmID: candidateFilmID,
            masksSkippedBecauseChanged: skipMasks
        )
        darkroomProposalCache.lastEntry = .init(
            proposal: proposal, settings: settings, filmID: selectedFilmID, applied: false, resolved: resolved
        )
        return resolved
    }

    /// 预览开启期间若解析结果随照片编辑而变化（例如新增零调整蒙版导致跳过提案蒙版），立即更新预览版本并清空旧高清分块。
    @discardableResult
    func syncResolvedAssistantPreviewIfNeeded() -> Bool {
        guard agentController.isAssistantPreviewActive,
              let proposal = agentController.assistantPreviewProposal else {
            return false
        }
        let resolved = resolveDarkroomProposal(proposal)
        guard agentController.assistantPreviewSettings != resolved.targetSettings ||
              agentController.assistantPreviewFilmID != resolved.targetFilmID else {
            return false
        }
        agentController.setPreviewOverride(
            settings: resolved.targetSettings,
            filmID: resolved.targetFilmID,
            proposal: proposal
        )
        return true
    }

    /// 存档状态被整体换掉后调用，须在 `renewEditRevision` / 安排渲染之前。
    func updateAppliedProposal(replacedWholeState: Bool = false) {
        guard let edit = agentController.appliedProposalEdit else { return }
        let matchesAfter = settings == edit.after && selectedFilmID == edit.afterFilm
        let matchesBefore = settings == edit.before && selectedFilmID == edit.beforeFilm
        if matchesAfter {
            agentController.appliedProposalID = edit.id
        } else if matchesBefore || replacedWholeState {
            agentController.appliedProposalID = nil
        } else if let txID = edit.transactionID,
                  let path = file?.resolvingSymlinksInPath().standardizedFileURL.path,
                  let tx = adjustmentSession?.transactions.first(where: { $0.id == txID }),
                  let part = tx.parts.last(where: { $0.identity.path == path }),
                  part.state != .applied {
            agentController.appliedProposalID = nil
        }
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
        if isDarkroomProposalApplied(proposal) {
            return nil
        }
        let resolved = resolveDarkroomProposal(proposal)
        if resolved.changes.isEmpty {
            agentController.clearPreviewOverride()
            if resolved.masksSkippedBecauseChanged {
                agentController.statusMessage = L10n.text("蒙版在生成建议后已被修改，已保留当前蒙版。")
            }
            schedule(forceExact: true)
            return nil
        }

        let before = settings, beforeFilm = selectedFilmID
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
        agentController.clearPreviewOverride()
        if settings != before || selectedFilmID != beforeFilm {
            let txID = file.flatMap { adjustmentSession?.photoHistoryID($0, undo: true) }
            agentController.appliedProposalID = proposal.id
            agentController.appliedProposalEdit = (
                id: proposal.id,
                transactionID: txID,
                before: before,
                beforeFilm: beforeFilm,
                after: settings,
                afterFilm: selectedFilmID
            )
        }
        agentController.statusMessage = resolved.masksSkippedBecauseChanged
            ? L10n.text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。")
            : res.uiRefusal
        if let baseline = res.baselineSnapshot {
            agentController.showRecentEditBanner(
                baselineSnapshot: baseline,
                photoPath: baseline.photoKey,
                sourceKind: .agentAssistant,
                summary: note
            )
        }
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
