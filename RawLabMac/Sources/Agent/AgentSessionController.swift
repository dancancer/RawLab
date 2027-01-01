import AppKit
import Foundation
import Observation
import RawLabKit

public struct PendingTakeoverConfirmation: Identifiable, Equatable, Sendable {
    public let id: UUID
    public let sessionID: String
    public let sourceKind: AgentSessionSourceKind
    public let sourceNote: String
    public let windowID: String
    public let createdAt: Date

    public init(
        id: UUID = UUID(),
        sessionID: String,
        sourceKind: AgentSessionSourceKind,
        sourceNote: String,
        windowID: String,
        createdAt: Date = Date()
    ) {
        self.id = id
        self.sessionID = sessionID
        self.sourceKind = sourceKind
        self.sourceNote = sourceNote
        self.windowID = windowID
        self.createdAt = createdAt
    }
}

public struct PendingCloudUploadConsent: Identifiable, Equatable, Sendable {
    public let id: UUID
    public let providerKind: AgentVlmProviderKind
    public let endpointHost: String

    public init(id: UUID = UUID(), providerKind: AgentVlmProviderKind, endpointHost: String) {
        self.id = id
        self.providerKind = providerKind
        self.endpointHost = endpointHost
    }
}

public struct RecentAgentEditBannerState: Identifiable, Equatable, Sendable {
    public let id: UUID
    public let baselineSnapshot: EditSnapshotEntry
    public let photoPath: String
    public let sourceKind: AgentSessionSourceKind
    public let summary: String
    public let completedAt: Date

    public init(
        id: UUID = UUID(),
        baselineSnapshot: EditSnapshotEntry,
        photoPath: String,
        sourceKind: AgentSessionSourceKind,
        summary: String,
        completedAt: Date = Date()
    ) {
        self.id = id
        self.baselineSnapshot = baselineSnapshot
        self.photoPath = photoPath
        self.sourceKind = sourceKind
        self.summary = summary
        self.completedAt = completedAt
    }
}

@Observable
public final class AgentSessionController {
    public let settingsStore: DarkroomAgentSettingsStore
    public private(set) var windowID: String

    public var assistantSidebarOpen: Bool = false {
        didSet { if !assistantSidebarOpen { clearPreviewOverride() } }
    }
    /// 侧栏关掉再打开，建议还在；换照片时清掉。
    public var assistantProposal: DarkroomAssistantProposal? = nil
    public var isTakeoverActive: Bool = false
    public var isTakeoverLocked: Bool = false
    public var activeSessionID: String? = nil
    public var activeSourceKind: AgentSessionSourceKind? = nil
    public var activeSessionLabel: String = ""
    public var steps: [AgentStepRecord] = []

    public var pendingTakeoverConfirmation: PendingTakeoverConfirmation? = nil
    public var pendingCloudUploadConsent: PendingCloudUploadConsent? = nil
    public var recentAgentEditBanner: RecentAgentEditBannerState? = nil

    public var statusMessage: String? = nil
    public var errorMessage: String? = nil

    public var assistantPreviewSettings: Adjustments? = nil
    public var assistantPreviewFilmID: String? = nil
    public var assistantPreviewProposal: DarkroomAssistantProposal? = nil
    public var appliedProposalID: UUID? = nil
    /// 应用建议前后的照片状态及历史事务编号；撤销、重做、恢复快照或重置后据此判断建议是否仍在照片中。
    @ObservationIgnored var appliedProposalEdit: (
        id: UUID,
        transactionID: UUID?,
        before: Adjustments,
        beforeFilm: String,
        after: Adjustments,
        afterFilm: String
    )?
    public var isAssistantPreviewActive: Bool = false
    public private(set) var previewOverrideRevision = UUID()
    @ObservationIgnored public var onPreviewOverrideChanged: ((_ isActive: Bool, _ forPhotoSwitch: Bool) -> Void)?
    @ObservationIgnored public var onTakeoverChanged: ((_ isActive: Bool) -> Void)?

    private var approvedSessionIDs: Set<String> = []
    private var revokedSessionIDs: Set<String> = []
    private var sessionBaselineSnapshots: [String: [EditSnapshotEntry]] = [:]
    /// 外部 agent 最近读到或改过的照片，和它认得的蒙版；`masks` 为 nil 表示要重新读。
    @ObservationIgnored private(set) var agentRead: (photo: String, masks: LocalMaskStackSettings?)?
    private var takeoverConfirmationContinuation: CheckedContinuation<Bool?, Never>?
    private var takeoverTimeoutTask: Task<Void, Never>?
    private var takeoverTimedOut = false
    private var cloudConsentContinuation: CheckedContinuation<Bool, Never>?
    private var activeTasks: [String: Task<Void, Never>] = [:]
    private var activeCancellationFlags: [String: LockedCancellationFlag] = [:]

    public var autoTakeoverDecisionForTesting: Bool? = nil
    public var confirmationTimeoutSeconds: TimeInterval = 60.0

    public init(
        settingsStore: DarkroomAgentSettingsStore = DarkroomAgentSettingsStore(),
        windowID: String = "win-01"
    ) {
        self.settingsStore = settingsStore
        self.windowID = windowID
    }

    public func setWindowID(_ newID: String) {
        if !newID.isEmpty {
            windowID = newID
        }
    }

    public func isSessionRevoked(_ sessionID: String) -> Bool {
        revokedSessionIDs.contains(sessionID)
    }

    public func cancellationFlag(for sessionID: String) -> LockedCancellationFlag {
        if let existing = activeCancellationFlags[sessionID] {
            return existing
        }
        let flag = LockedCancellationFlag()
        activeCancellationFlags[sessionID] = flag
        return flag
    }

    public func registerTask(_ task: Task<Void, Never>, for sessionID: String) {
        activeTasks[sessionID] = task
    }

    public func clearTask(for sessionID: String) {
        activeTasks.removeValue(forKey: sessionID)
    }

    public func ensureExternalTakeoverEnabled() throws {
        guard settingsStore.ipcTakeoverEnabled else {
            throw AgentRpcError(
                code: .permissionDenied,
                message: "External agent takeover is disabled in Settings",
                data: ["window_id": .string(windowID), "setting": .string("ipc_takeover_disabled")]
            )
        }
    }

    func ensureSessionNotRevoked(_ sessionID: String) throws {
        if revokedSessionIDs.contains(sessionID) {
            throw AgentRpcError(
                code: .userRevoked,
                message: "Agent takeover was denied or stopped by the user",
                data: ["window_id": .string(windowID), "session_id": .string(sessionID)]
            )
        }
    }

    public func ensureSessionNotBusyForExternal(_ sessionID: String) throws {
        if let active = activeSessionID, isTakeoverActive, active != sessionID {
            throw AgentRpcError(
                code: .busy,
                message: "Another agent session is currently active on this window",
                data: ["window_id": .string(windowID), "active_session_id": .string(active)]
            )
        }
    }

    /// 返回 false：等待确认时照片换了，既没有接管，也不算用户拒绝。
    @MainActor
    public func requestTakeoverApprovalIfNeeded(
        sessionID: String,
        sourceKind: AgentSessionSourceKind,
        sourceNote: String
    ) async throws -> Bool {
        try ensureExternalTakeoverEnabled()
        try ensureSessionNotRevoked(sessionID)
        try ensureSessionNotBusyForExternal(sessionID)
        if approvedSessionIDs.contains(sessionID) {
            beginOrContinueTakeover(sessionID: sessionID, sourceKind: sourceKind, label: sourceNote)
            return true
        }

        if let testDecision = autoTakeoverDecisionForTesting {
            if testDecision {
                approvedSessionIDs.insert(sessionID)
                beginOrContinueTakeover(sessionID: sessionID, sourceKind: sourceKind, label: sourceNote)
                return true
            } else {
                revokedSessionIDs.insert(sessionID)
                throw AgentRpcError(
                    code: .userRevoked,
                    message: "Agent takeover was denied or stopped by the user",
                    data: ["window_id": .string(windowID), "session_id": .string(sessionID)]
                )
            }
        }

        if pendingTakeoverConfirmation != nil {
            throw AgentRpcError(
                code: .busy,
                message: "A takeover confirmation dialog is already awaiting user response",
                data: ["window_id": .string(windowID)]
            )
        }

        let prompt = PendingTakeoverConfirmation(
            sessionID: sessionID,
            sourceKind: sourceKind,
            sourceNote: sourceNote,
            windowID: windowID
        )
        pendingTakeoverConfirmation = prompt
        takeoverTimedOut = false

        let decision = await withCheckedContinuation { (continuation: CheckedContinuation<Bool?, Never>) in
            self.takeoverConfirmationContinuation = continuation
            let timeoutNs = UInt64(max(0.2, self.confirmationTimeoutSeconds) * 1_000_000_000)
            self.takeoverTimeoutTask?.cancel()
            self.takeoverTimeoutTask = Task { [weak self] in
                try? await Task.sleep(nanoseconds: timeoutNs)
                guard !Task.isCancelled else { return }
                await MainActor.run { [weak self] in
                    self?.takeoverTimedOut = true
                    self?.resolveTakeoverConfirmation(allowed: false)
                }
            }
        }

        guard let allowed = decision else { return false }
        if allowed && !revokedSessionIDs.contains(sessionID) {
            approvedSessionIDs.insert(sessionID)
            beginOrContinueTakeover(sessionID: sessionID, sourceKind: sourceKind, label: sourceNote)
            return true
        } else {
            revokedSessionIDs.insert(sessionID)
            // 用户自己拒绝的不用再说；没人回答时他可能不知道有过这次请求。
            throw AgentRpcError(
                code: .userRevoked,
                message: "Agent takeover was denied or stopped by the user",
                data: ["window_id": .string(windowID), "session_id": .string(sessionID)],
                uiMessage: takeoverTimedOut ? L10n.text("AI 助手的修改没有应用。") : nil
            )
        }
    }

    /// `nil`：照片换了，这次询问作废。
    public func resolveTakeoverConfirmation(allowed: Bool?) {
        takeoverTimeoutTask?.cancel()
        takeoverTimeoutTask = nil
        pendingTakeoverConfirmation = nil
        if let continuation = takeoverConfirmationContinuation {
            takeoverConfirmationContinuation = nil
            continuation.resume(returning: allowed)
        }
    }

    @MainActor
    public func requestCloudUploadConsentIfNeeded() async -> Bool {
        let config = settingsStore.vlmConfig
        guard config.providerKind.isCloud, !config.cloudUploadConsentGranted else {
            return true
        }
        if pendingCloudUploadConsent != nil {
            return false
        }
        let host = URL(string: config.endpointURL)?.host ?? config.endpointURL
        pendingCloudUploadConsent = PendingCloudUploadConsent(
            providerKind: config.providerKind,
            endpointHost: host
        )
        return await withCheckedContinuation { continuation in
            self.cloudConsentContinuation = continuation
        }
    }

    public func resolveCloudUploadConsent(allowed: Bool) {
        pendingCloudUploadConsent = nil
        if allowed {
            settingsStore.cloudUploadConsentGranted = true
        }
        if let continuation = cloudConsentContinuation {
            cloudConsentContinuation = nil
            continuation.resume(returning: allowed)
        }
    }

    public func beginOrContinueTakeover(
        sessionID: String,
        sourceKind: AgentSessionSourceKind,
        label: String
    ) {
        let isNew = activeSessionID != sessionID
        activeSessionID = sessionID
        activeSourceKind = sourceKind
        if !label.isEmpty {
            activeSessionLabel = label
        } else if activeSessionLabel.isEmpty {
            activeSessionLabel = sourceKind.rawValue
        }
        isTakeoverActive = true
        isTakeoverLocked = true
        errorMessage = nil
        if isNew {
            steps = []
        }
        onTakeoverChanged?(true)
    }

    public func appendOrUpdateStep(_ step: AgentStepRecord) {
        if let idx = steps.firstIndex(where: { $0.stepIndex == step.stepIndex }) {
            steps[idx] = step
        } else {
            steps.append(step)
        }
    }

    public func recordBaselineSnapshot(_ snapshot: EditSnapshotEntry, forSession sessionID: String) {
        guard baselineSnapshot(forSession: sessionID, photo: snapshot.photoKey) == nil else { return }
        sessionBaselineSnapshots[sessionID, default: []].append(snapshot)
    }

    public func baselineSnapshot(forSession sessionID: String, photo: String) -> EditSnapshotEntry? {
        sessionBaselineSnapshots[sessionID]?.first { $0.photoKey == photo }
    }

    /// 一次修改结束：横幅拿走快照后就忘掉它，同一会话下次修改要从那时的照片重新存基准。
    func finishBaselines(forSession sessionID: String, sourceKind: AgentSessionSourceKind, summary: String) {
        guard let snapshot = sessionBaselineSnapshots.removeValue(forKey: sessionID)?.last else { return }
        showRecentEditBanner(
            baselineSnapshot: snapshot, photoPath: snapshot.photoKey, sourceKind: sourceKind, summary: summary
        )
    }

    func recordAgentRead(photo: String?, masks: LocalMaskStackSettings?) {
        agentRead = photo.map { ($0, masks) }
    }

    /// 一次修改处理完，没点名照片的下一次修改就算给这张。`before` 和 `after` 是这次修改前后的蒙版：
    /// 修改前就和 agent 认得的不同的图层是用户后来改的，它还没读到，留着旧的去比较；其余的它都认得。
    func recordAgentEdit(photo: String, before: LocalMaskStackSettings, after: LocalMaskStackSettings) {
        let read = agentRead.flatMap { $0.photo == photo ? $0.masks : nil } ?? .init()
        let known = AgentV25AdvancedMapper.withMaskIDs(read).layers
        let unread = Set(Set(known).symmetricDifference(AgentV25AdvancedMapper.withMaskIDs(before).layers).map(\.id))
        let now = AgentV25AdvancedMapper.withMaskIDs(after).layers
        agentRead = (photo, .init(layers: now.filter { !unread.contains($0.id) } + known.filter { unread.contains($0.id) }))
    }

    public func stopActiveTakeover() {
        if pendingTakeoverConfirmation != nil {
            resolveTakeoverConfirmation(allowed: false)
        }
        if pendingCloudUploadConsent != nil {
            resolveCloudUploadConsent(allowed: false)
        }
        if let sid = activeSessionID {
            revokedSessionIDs.insert(sid)
            approvedSessionIDs.remove(sid)
            activeCancellationFlags[sid]?.cancel()
            activeTasks[sid]?.cancel()
            activeTasks.removeValue(forKey: sid)
        }
        for (_, flag) in activeCancellationFlags { flag.cancel() }
        for (_, task) in activeTasks { task.cancel() }
        activeTasks.removeAll()

        for i in steps.indices where steps[i].status == .running {
            steps[i].status = .cancelled
        }

        let endedSessionID = activeSessionID
        let endedSource = activeSourceKind ?? .agentAssistant
        let endedLabel = activeSessionLabel
        clearPreviewOverride()

        if isTakeoverActive { agentRead?.masks = nil }
        isTakeoverActive = false
        isTakeoverLocked = false
        activeSessionID = nil
        activeSourceKind = nil

        if let endedSessionID {
            finishBaselines(forSession: endedSessionID, sourceKind: endedSource, summary: endedLabel)
        }
    }

    public func releaseTakeover(sessionID: String, revoke: Bool = false) {
        if revoke {
            revokedSessionIDs.insert(sessionID)
            approvedSessionIDs.remove(sessionID)
            activeCancellationFlags[sessionID]?.cancel()
            activeTasks[sessionID]?.cancel()
        }
        guard activeSessionID == sessionID || activeSessionID == nil else { return }

        for i in steps.indices where steps[i].status == .running {
            steps[i].status = revoke ? .cancelled : .completed
        }

        let endedSource = activeSourceKind ?? .agentAssistant
        let endedLabel = activeSessionLabel
        if isTakeoverActive { agentRead?.masks = nil }
        isTakeoverActive = false
        isTakeoverLocked = false
        activeSessionID = nil
        activeSourceKind = nil
        finishBaselines(forSession: sessionID, sourceKind: endedSource, summary: endedLabel)
    }

    public func showRecentEditBanner(
        baselineSnapshot: EditSnapshotEntry,
        photoPath: String,
        sourceKind: AgentSessionSourceKind,
        summary: String
    ) {
        recentAgentEditBanner = RecentAgentEditBannerState(
            baselineSnapshot: baselineSnapshot,
            photoPath: photoPath,
            sourceKind: sourceKind,
            summary: summary
        )
    }

    public func dismissRecentEditBanner() {
        recentAgentEditBanner = nil
    }

    public func setPreviewOverride(
        settings: Adjustments,
        filmID: String,
        proposal: DarkroomAssistantProposal? = nil
    ) {
        let changed = !isAssistantPreviewActive ||
            assistantPreviewSettings != settings ||
            assistantPreviewFilmID != filmID ||
            assistantPreviewProposal != proposal
        assistantPreviewSettings = settings
        assistantPreviewFilmID = filmID
        assistantPreviewProposal = proposal
        isAssistantPreviewActive = true
        if changed {
            previewOverrideRevision = UUID()
            onPreviewOverrideChanged?(true, false)
        }
    }

    public func clearPreviewOverride(forPhotoSwitch: Bool = false) {
        let changed = isAssistantPreviewActive ||
            assistantPreviewSettings != nil ||
            assistantPreviewFilmID != nil ||
            assistantPreviewProposal != nil
        assistantPreviewSettings = nil
        assistantPreviewFilmID = nil
        assistantPreviewProposal = nil
        isAssistantPreviewActive = false
        if changed {
            previewOverrideRevision = UUID()
            onPreviewOverrideChanged?(false, forPhotoSwitch)
        }
    }

    public func resetForPhotoSwitch() {
        clearPreviewOverride(forPhotoSwitch: true)
        assistantProposal = nil
        resolveTakeoverConfirmation(allowed: nil)
        if pendingCloudUploadConsent != nil { resolveCloudUploadConsent(allowed: false) }
        if activeSourceKind == .agentAssistant { stopActiveTakeover() }
        appliedProposalID = nil
        appliedProposalEdit = nil
        if !isTakeoverActive {
            steps = []
            errorMessage = nil
            statusMessage = nil
        }
    }
}

public final class LockedCancellationFlag: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false

    public init() {}

    public func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }

    public var isCancelled: Bool {
        lock.lock()
        let v = cancelled
        lock.unlock()
        return v
    }
}
