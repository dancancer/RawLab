import AppKit
import Foundation
@preconcurrency import RawLabKit

/// 外部 agent 和暗房助手改照片前后的共同步骤：认准照片、先存好用户的改动、把结果说给用户听。
extension EditorModel {
    static var agentPhotoMismatch: AgentRpcError {
        AgentRpcError(
            code: .invalidParams,
            message: "Another photo is open than the one this edit was made for; call get_state and check photo_path before you edit",
            data: ["reason": .string("photo_mismatch")],
            uiMessage: L10n.text("AI 助手的修改是给另一张照片的，没有应用。")
        )
    }

    static var agentPhotoChanged: AgentRpcError {
        AgentRpcError(
            code: .invalidParams,
            message: "The photo was switched before the edit could be applied; call get_state before you edit",
            data: ["reason": .string("photo_changed")],
            uiMessage: L10n.text("AI 助手的修改是给另一张照片的，没有应用。")
        )
    }

    private static func agentBusy(_ message: String) -> AgentRpcError {
        AgentRpcError(code: .busy, message: message, uiMessage: L10n.text("AI 助手的修改没有应用。"))
    }

    /// 请求点名的照片（没点名时用 `fallback`）必须是打开的这张；返回打开照片的规范路径。
    @MainActor
    @discardableResult
    func requireAgentPhoto(_ params: [String: Any], fallback: String? = nil) throws -> String? {
        let named = (params["target_photo_path"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        let open = file.map(canonicalSnapshotPhotoKey)
        let target = named.isEmpty ? fallback : canonicalSnapshotPhotoKey(URL(fileURLWithPath: named))
        guard target == nil || open == nil || target == open else { throw Self.agentPhotoMismatch }
        return open
    }

    /// `apply_edits` 刚到时的检查，都在询问用户之前。没写会话编号时沿用正在接管的那个。
    @MainActor
    func beginAgentEditRequest(_ params: [String: Any]) throws -> (photo: String, sessionID: String) {
        try agentController.ensureExternalTakeoverEnabled()
        var sessionID = (params["session_id"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if sessionID.isEmpty {
            sessionID = (agentController.isTakeoverActive ? agentController.activeSessionID : nil)
                ?? "ipc-\(UUID().uuidString.lowercased())"
        }
        try agentController.ensureSessionNotRevoked(sessionID)
        do {
            guard let photo = try requireAgentPhoto(params, fallback: agentController.agentRead?.photo) else {
                throw AgentRpcError(code: .invalidParams, message: "No photo is currently open")
            }
            return (photo, sessionID)
        } catch let error as AgentRpcError {
            if let notice = error.uiMessage { showAgentNotice(notice) }
            throw error
        }
    }

    @MainActor
    func ensureAgentCanEdit(sourceNote: String) throws {
        guard !exporting, !importing, !aiState.isRunning, geometryDraft == nil else {
            throw Self.agentBusy("Editor is currently busy or in geometry draft")
        }
        guard sourceNote.unicodeScalars.count <= 512,
              !sourceNote.unicodeScalars.contains(where: { $0.value == 0 }) else {
            throw AgentRpcError(code: .invalidParams, message: "Invalid provenance source_note")
        }
    }

    /// 先收下别的进程刚存的状态，再把正在画的一笔或拖着的手柄存成用户自己的撤销步；
    /// 否则接下来的写入会盖掉它们。收不下或存不了就让对方稍后再来。
    @MainActor
    func settleBeforeAgentEdit() throws {
        guard geometryDraft == nil else { return }
        editStore?.flushPendingCommits()
        handleExternalEditsFileChange(resolvedPath: ExternalStoreFileWatcher.canonicalTargetPath(
            for: editDirectory.appendingPathComponent(".edits.notify")
        ))
        guard pendingExternalReload == nil else {
            throw Self.agentBusy("Another process saved this photo and the user has not decided yet which version to keep")
        }
        endMaskBrushStroke()
        endSpotHealGesture()
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else {
            throw Self.agentBusy("The user's own adjustments could not be saved yet")
        }
    }

    /// 等用户确认的这段时间里照片可能换了、会话可能停了。没改成时把刚开始的接管放掉，但不算用户拒绝。
    @MainActor
    func confirmAgentPhoto(_ photo: String, sessionID: String, approved: Bool, startedHere: Bool, sourceNote: String) throws {
        do {
            guard approved, file.map(canonicalSnapshotPhotoKey) == photo else { throw Self.agentPhotoChanged }
            try agentController.ensureSessionNotRevoked(sessionID)
            try ensureAgentCanEdit(sourceNote: sourceNote)
            try settleBeforeAgentEdit()
        } catch {
            if startedHere { agentController.releaseTakeover(sessionID: sessionID) }
            throw error
        }
    }

    /// 刚退出“只看这一层”时，画布成片可能还是旧的孤立帧，锚点改为从全图层预览采样。
    @MainActor
    func collectInitialAgentAnchors(previewBase64: String) -> [AgentRegionAnchor] {
        guard activeIsolatedMaskLayerID != nil || publishedResultIsolatedMaskLayerID != nil else {
            return collectAgentRegionAnchors()
        }
        let image = Data(base64Encoded: previewBase64)
            .flatMap { NSImage(data: $0)?.cgImage(forProposedRect: nil, context: nil, hints: nil) }
        return collectAgentRegionAnchors(in: image)
    }

    func agentWriteError(_ outcome: AdjustmentTransferOutcome) -> AgentRpcError {
        let text = outcome.error.map { adjustmentErrorMessage($0) }
        if outcome.status == .conflict || (outcome.error as? AdjustmentCommitError) == .expired {
            return AgentRpcError(code: .busy, message: "The photo was saved elsewhere in the meantime; call get_state and try again", uiMessage: text)
        }
        return AgentRpcError(code: .internalError, message: text ?? "Failed to apply agent mutation", uiMessage: text)
    }

    /// 一次修改在步骤列表、接管条和底部状态栏里的说法。`notice` 是有东西没应用时的原因。
    @MainActor
    func reportAgentEdit(sourceNote: String, fields: [String], notice: String?, failed: Bool = false) {
        let unchanged = L10n.text("未变化")
        let outcome = failed ? L10n.text("AI 助手的修改没有应用。") : fields.isEmpty ? unchanged : L10n.text("已应用")
        let detail = (fields.isEmpty ? [] : [fields.joined(separator: ", ")]) + (notice.map { [$0] } ?? [])
        agentController.appendOrUpdateStep(AgentStepRecord(
            stepIndex: agentController.steps.count + 1,
            title: sourceNote.isEmpty ? outcome : sourceNote,
            detail: detail.isEmpty ? unchanged : detail.joined(separator: " · "),
            status: notice != nil && fields.isEmpty ? .failed : .completed,
            notice: notice
        ))
        if let text = notice ?? (fields.isEmpty ? unchanged : nil) {
            showAgentNotice(text)
        } else if saveStatusIsNotice {
            saveStatusKey = ""
        }
    }

    /// 底部状态栏里不带对勾的一句话。
    func showAgentNotice(_ text: String) {
        saveStatusKey = text
        statusStateSlice.saveStatusNotice = text
        clearSaveStatusLater(after: 8)
    }
}
