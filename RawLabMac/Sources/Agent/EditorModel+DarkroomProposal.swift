import Foundation
@preconcurrency import RawLabKit
import RawLabNative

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
    /// 建议是给哪张照片的（规范路径），以及分析开始时那张照片的蒙版。
    public var photoPath: String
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
        photoPath: String,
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
        self.photoPath = photoPath
        self.baseMasks = baseMasks
    }

    public var isEmpty: Bool { proposedChanges.isEmpty }

    /// 只数建议自己的蒙版改动：和生成时的照片比，用户之后改了什么都不影响。
    public var maskSummary: String {
        AgentV25AdvancedMapper.summarizeMaskChanges(from: baseMasks, to: targetSettings.localMasks ?? .init())
    }
}

public struct ResolvedDarkroomProposal: Equatable, Sendable {
    public var changes: [String: JSONValue]
    public var targetSettings: Adjustments
    public var targetFilmID: String
    /// 蒙版部分没被接受的原因；nil 表示没有蒙版部分或已并入。
    public var maskRefusal: AgentMaskEditReason?
    public var masksSkippedBecauseChanged: Bool { maskRefusal == .changedSinceRead }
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
        let heldMasks: LocalMaskStackSettings
        let isHDREditing: Bool
        let resolution: AgentMaskEditResolution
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

    public func isDarkroomProposalForOpenPhoto(_ proposal: DarkroomAssistantProposal) -> Bool {
        file.map(canonicalSnapshotPhotoKey) == proposal.photoPath
    }

    /// 提案点名的图层在生成后被用户改过时，跳过蒙版部分只保留其余修改；没点名的图层怎么改都不影响。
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
                targetFilmID: selectedFilmID
            )
            darkroomProposalCache.lastEntry = .init(
                proposal: proposal, settings: settings, filmID: selectedFilmID, applied: true, resolved: resolved
            )
            return resolved
        }

        let maskEntry = proposal.proposedChanges.first {
            AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) == "local.masks"
        }
        // 照片蒙版未变时只对提案蒙版解码一次并复用，后续拖动全局滑块仅增量应用非蒙版字段，不重复解压栅格数据。
        let masks = maskEntry.map { darkroomProposalMasks(proposal, edit: $0.value) }
        let nonMaskChanges = proposal.proposedChanges.filter {
            AgentV25AdvancedMapper.resolveCanonicalFieldID($0.key) != "local.masks"
        }

        var candidateSettings = settings
        var candidateFilmID = selectedFilmID
        if !nonMaskChanges.isEmpty {
            _ = try? AgentV25ParameterMapper.applyChanges(
                nonMaskChanges.mapValues(\.foundationObject),
                to: &candidateSettings,
                filmID: &candidateFilmID,
                films: films,
                mode: "diff",
                units: "ui",
                asShotWB: settings.asShotWhiteBalance,
                isRaster: file.map(RenderEngine.isRasterInput) ?? false,
                disambiguateDiffTargets: false, aiDenoisePreparing: aiState.isRunning || aiManuallyRequested
            )
        }

        if let masks, masks.hasChanges, let stack = masks.stack {
            candidateSettings.localMaskSettings = stack
        }

        let refusal = masks.flatMap { $0.isRefused ? $0.reason : nil }
        let resolved = ResolvedDarkroomProposal(
            changes: refusal == nil ? proposal.proposedChanges : nonMaskChanges,
            targetSettings: candidateSettings,
            targetFilmID: candidateFilmID,
            maskRefusal: refusal
        )
        darkroomProposalCache.lastEntry = .init(
            proposal: proposal, settings: settings, filmID: selectedFilmID, applied: false, resolved: resolved
        )
        return resolved
    }

    /// 把提案的蒙版部分并入照片现在的蒙版；图像蒙版解码慢，照片蒙版不变就只合并一次。
    private func darkroomProposalMasks(_ proposal: DarkroomAssistantProposal, edit: JSONValue) -> AgentMaskEditResolution {
        let held = settings.localMasks ?? .init()
        if let cached = darkroomProposalCache.lastMasks,
           cached.proposalID == proposal.id,
           cached.isHDREditing == settings.isHDREditing,
           cached.heldMasks == held,
           cached.baseMasks == proposal.baseMasks,
           cached.rawMaskValue == edit {
            return cached.resolution
        }
        darkroomProposalCache.maskDecodeCount += 1
        let resolution = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": edit.foundationObject],
            stored: held, known: proposal.baseMasks, isHDREditing: settings.isHDREditing
        )
        darkroomProposalCache.lastMasks = .init(
            proposalID: proposal.id, baseMasks: proposal.baseMasks, rawMaskValue: edit,
            heldMasks: held, isHDREditing: settings.isHDREditing, resolution: resolution
        )
        return resolution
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
            guard isDarkroomProposalForOpenPhoto(proposal) else {
                return showAgentNotice(L10n.text("AI 助手的修改是给另一张照片的，没有应用。"))
            }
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
        guard isDarkroomProposalForOpenPhoto(proposal) else {
            let notice = L10n.text("AI 助手的修改是给另一张照片的，没有应用。")
            agentController.statusMessage = notice
            showAgentNotice(notice)
            return nil
        }
        if isDarkroomProposalApplied(proposal) {
            return nil
        }
        try settleBeforeAgentEdit()
        let resolved = resolveDarkroomProposal(proposal)
        if resolved.changes.isEmpty {
            agentController.clearPreviewOverride()
            agentController.statusMessage = proposalOutcomeText(resolved.maskRefusal, changed: false)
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
            knownMasks: proposal.baseMasks,
            undoGroupLabel: "Assistant: \(note)",
            disambiguateDiffTargets: false
        )
        agentController.clearPreviewOverride()
        let changed = settings != before || selectedFilmID != beforeFilm
        if changed {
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
        // 界面在 statusMessage 为空时才写“已应用”；什么都没写入时要说实话，画面也要从试看退回来。
        agentController.statusMessage = proposalOutcomeText(resolved.maskRefusal, changed: changed)
        if !changed { schedule(forceExact: true) }
        agentController.finishBaselines(forSession: sessionID, sourceKind: .agentAssistant, summary: note)
        return res.baselineSnapshot
    }

    private func proposalOutcomeText(_ maskRefusal: AgentMaskEditReason?, changed: Bool) -> String? {
        switch maskRefusal {
        case .changedSinceRead?:
            return changed
                ? L10n.text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。")
                : L10n.text("蒙版在生成建议后已被修改，已保留当前蒙版。")
        case let reason?: return AgentV25AdvancedMapper.localizedRefusal(for: reason)
        case nil: return changed ? nil : L10n.text("未变化")
        }
    }

    @MainActor
    public func saveDarkroomProposalAsPreset(_ proposal: DarkroomAssistantProposal, name: String) throws -> AdjustmentPreset {
        guard let file else {
            throw AgentRpcError(code: .invalidParams, message: "No photo open")
        }
        guard isDarkroomProposalForOpenPhoto(proposal) else { throw Self.agentPhotoMismatch }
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
