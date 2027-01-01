import AppKit
import Foundation
import RawLabKit
import RawLabNative

/// 代理的修改落在它要改的照片上，用户后来的改动优先，没应用的部分用界面语言说清楚（#785）。
/// 全部走真实入口：`handleAgentRpc`、`runDarkroomAssistant`、`applyDarkroomProposal`。
extension MacAgentTests {
    /// 同一个窗口、两张照片，外加一份能扮演别的进程的存档。
    @MainActor
    final class RightPhotoBench {
        static let wrongPhotoText = "AI 助手的修改是给另一张照片的，没有应用。"
        static let notAppliedText = "AI 助手的修改没有应用。"
        static let changedText = "AI 助手没有看到最新的蒙版，已保留当前蒙版。"

        let root: URL, photoA: URL, photoB: URL
        let model: EditorModel
        var agent: AgentSessionController { model.agentController }

        init() throws {
            root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-right-photo-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
            photoA = root.appendingPathComponent("a.png")
            photoB = root.appendingPathComponent("b.png")
            try makeRichFixturePNG(at: photoA)
            try makeRichFixturePNG(at: photoB)
            model = EditorModel(
                lookDirectory: root.appendingPathComponent("Looks"),
                editDirectory: root.appendingPathComponent("Edits"),
                batchDirectory: root.appendingPathComponent("Batch"),
                presetDirectory: root.appendingPathComponent("Presets")
            )
            agent.settingsStore.ipcTakeoverEnabled = true
            agent.autoTakeoverDecisionForTesting = true
        }

        deinit { try? FileManager.default.removeItem(at: root) }

        func open(_ photo: URL) async {
            model.open(photo)
            let ready = await waitUntil { !self.model.busy && self.model.result != nil && self.model.file == photo }
            check(ready, "right photo: \(photo.lastPathComponent) opens")
        }

        /// 用户自己改并存好，算一个撤销步。
        func userEdit(_ change: (inout Adjustments) -> Void) {
            change(&model.settings)
            check(model.saveEdits(), "right photo: the user's own change is saved")
        }

        func stored(_ photo: URL) throws -> Adjustments? {
            try MacEditPersistence(directory: root.appendingPathComponent("Edits")).readState(for: photo).state?.settings
        }

        @discardableResult
        func getState() async throws -> [String: Any] { try await model.handleAgentRpc(method: "get_state", params: [:]) }

        func release(_ session: String = "s") async throws {
            _ = try await model.handleAgentRpc(method: "release", params: ["session_id": session])
        }

        func edit(
            _ changes: [String: Any], session: String = "s", note: String = "note", target: String? = nil, extra: [String: Any] = [:]
        ) async throws -> [String: Any] {
            var params: [String: Any] = [
                "session_id": session, "changes": changes,
                "provenance": ["source_kind": "agent_mcp", "source_note": note],
            ]
            params["target_photo_path"] = target
            return try await model.handleAgentRpc(method: "apply_edits", params: params.merging(extra) { $1 })
        }

        /// 等画面渲染完再开始：示波器读到一半换了画面，方案会报忙。
        func plan(_ client: AgentVlmClientProtocol) async throws -> DarkroomAssistantProposal {
            let idle = await waitUntil { !self.model.busy && !self.model.workerActive }
            check(idle, "right photo: the window is idle before a plan")
            return try await model.runDarkroomAssistant(prompt: "x", vlmClient: client)
        }

        /// 返回错误里的 `data.reason`；没出错时为 nil。
        func refusal(_ body: () async throws -> Void) async -> String? {
            do { try await body(); return nil } catch {
                return (error as? AgentRpcError)?.data["reason"]?.stringValue ?? "\(error)"
            }
        }

        /// 结束接管后撤销一步。
        func undoOnce(_ session: String = "s") async throws {
            try await release(session)
            model.undoAdjustment()
        }
    }

    private static func layer(_ id: String, exposure: Double = 0.5, shape: LocalMaskComponentPayload = .radial(.init())) -> LocalMaskLayer {
        LocalMaskLayer(
            id: id, name: id.uppercased(), components: [LocalMaskComponent(id: "\(id)-c", payload: shape)],
            adjustments: LocalMaskAdjustments(exposureEv: exposure)
        )
    }

    private static func mask(_ id: String, exposure: Double) -> [String: Any] { ["id": id, "adjustments": ["light.exposure": exposure]] }

    private static func reason(_ reply: [String: Any]) -> String? { (reply["mask_edit"] as? [String: Any])?["reason"] as? String }

    @MainActor
    static func testAgentEditsLandOnTheirPhoto() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        bench.userEdit { $0.localMaskSettings.layers = [layer("a")] }
        let savedA = model.settings
        await bench.open(bench.photoB)

        // 点名另一张照片：不询问用户，两张都不变。
        agent.autoTakeoverDecisionForTesting = nil
        var why = await bench.refusal { _ = try await bench.edit(["light.exposure": 0.5], target: bench.photoA.path) }
        check(why == "photo_mismatch" && agent.pendingTakeoverConfirmation == nil && !agent.isTakeoverActive && agent.steps.isEmpty,
              "an edit that names another photo is refused before the user is asked (\(why ?? "applied"))")
        try check(model.settings.exposure == 0 && bench.stored(bench.photoA) == savedA, "both photos stay as they were")
        check(model.saveStatus == L10n.text(RightPhotoBench.wrongPhotoText) && model.saveStatusIsNotice, "the status line says why (\(model.saveStatus))")
        model.saveStatusKey = ""
        for method in ["render_preview", "get_scopes"] {
            why = await bench.refusal { _ = try await model.handleAgentRpc(method: method, params: ["target_photo_path": bench.photoA.path]) }
            check(why == "photo_mismatch" && model.saveStatus.isEmpty, "\(method) for another photo is refused (\(why ?? "ok"))")
        }

        // 没点名时，算是给上次读到的那张；接管结束也不忘。
        agent.autoTakeoverDecisionForTesting = true
        let link = bench.root.appendingPathComponent("link.png")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: bench.photoB)
        _ = try await bench.edit(["light.exposure": 0.5], target: link.path)
        check(abs(model.settings.exposure - 0.5) < 1e-6, "a link to the open photo names the open photo")
        try await bench.getState()
        try await bench.release()
        await bench.open(bench.photoA)
        why = await bench.refusal { _ = try await bench.edit(["light.exposure": 0.5]) }
        try check(why == "photo_mismatch" && model.settings == savedA && bench.stored(bench.photoA) == savedA,
              "an edit without a target belongs to the photo last read, also after a release (\(why ?? "applied"))")
        try await bench.getState()
        _ = try await bench.edit(["light.exposure": 0.5])
        check(abs(model.settings.exposure - 0.5) < 1e-6, "after reading the open photo the edit is applied")
        try await bench.undoOnce()
        check(model.settings == savedA, "one undo restores the photo exactly")

        // 点名了打开的照片，但上次读的是另一张：等于没读过这张的蒙版。
        await bench.open(bench.photoB)
        try await bench.getState()
        await bench.open(bench.photoA)
        let reply = try await bench.edit(["local.masks": [mask("a", exposure: -1)]], target: bench.photoA.path)
        check(reason(reply) == "changed_since_read" && model.settings == savedA, "masks read on another photo do not count for this one")

        // 从没读过的 agent 点名改过 A，之后不点名的修改也算给 A。
        let fresh = try RightPhotoBench()
        await fresh.open(fresh.photoA)
        _ = try await fresh.edit(["light.exposure": 0.5], target: fresh.photoA.path)
        try await fresh.release()
        await fresh.open(fresh.photoB)
        why = await fresh.refusal { _ = try await fresh.edit(["light.exposure": 0.5]) }
        try check(why == "photo_mismatch" && fresh.model.settings.exposure == 0 && fresh.stored(fresh.photoB) == nil,
                  "an edit without a target belongs to the photo last edited (\(why ?? "applied"))")
    }

    @MainActor
    static func testPhotoSwitchedWhileThePromptWaits() async throws {
        for approvedFirst in [false, true] {
            let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
            await bench.open(bench.photoA)
            try await bench.getState()
            agent.autoTakeoverDecisionForTesting = nil
            let request = Task { @MainActor in await bench.refusal { _ = try await bench.edit(["light.exposure": 0.5]) } }
            let asked = await waitUntil(5) { agent.pendingTakeoverConfirmation != nil }
            check(asked, "the user is asked")
            // 点了允许、请求还没来得及继续时也可能换照片。
            if approvedFirst { agent.resolveTakeoverConfirmation(allowed: true) }
            model.open(bench.photoB)
            let why = await request.value
            check(why == "photo_changed" && agent.pendingTakeoverConfirmation == nil, "a switch while the prompt waits refuses the edit (\(why ?? "applied"))")
            try check(model.file == bench.photoB && model.settings.exposure == 0 && bench.stored(bench.photoB) == nil && bench.stored(bench.photoA) == nil,
                  "neither photo is changed")
            check(!agent.isTakeoverActive && !model.isAgentTakeoverLocked && !agent.isSessionRevoked("s"), "the window is free and the session is not revoked")
            check(model.saveStatus == L10n.text(RightPhotoBench.wrongPhotoText) && agent.steps.last?.status == .failed, "the window says that the edit was for another photo")

            let ready = await waitUntil { !model.busy && model.result != nil }
            check(ready, "the second photo renders")
            try await bench.getState()
            let again = Task { @MainActor in try await bench.edit(["light.exposure": 0.5]) }
            let askedAgain = await waitUntil(5) { agent.pendingTakeoverConfirmation != nil || agent.isTakeoverActive }
            check(askedAgain, "the session may ask again")
            agent.resolveTakeoverConfirmation(allowed: true)
            _ = try await again.value
            check(abs(model.settings.exposure - 0.5) < 1e-6, "and its new edit is applied")
        }
    }

    /// 回答之后占住主线程一会儿，再做 `then`：这时方案已经过了取消检查，正等着最后一次渲染。
    private struct LateVlmClient: AgentVlmClientProtocol {
        let changes: [String: JSONValue]
        let then: @MainActor @Sendable () -> Void
        func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
            let then = then
            DispatchQueue.main.async {
                Thread.sleep(forTimeInterval: 0.2)
                MainActor.assumeIsolated(then)
            }
            return AgentVlmPlannerResponse(stepSummary: "Late", reasoning: "Late", changes: changes, done: true)
        }
    }

    @MainActor
    static func testPlansOfAStoppedRunOrAnotherPhotoShowNothing() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        let changes: [String: JSONValue] = ["light.exposure": .number(-0.5)]
        func isCancelled(_ then: @escaping @MainActor @Sendable () -> Void) async -> Bool {
            do {
                _ = try await bench.plan(LateVlmClient(changes: changes, then: then))
                return false
            } catch { return error is CancellationError }
        }

        let stopped = await isCancelled { agent.stopActiveTakeover() }
        check(stopped && agent.assistantProposal == nil && !agent.isAssistantPreviewActive && !model.isAgentTakeoverLocked,
              "a plan stopped during its last render returns no proposal")

        let proposal = try await bench.plan(FixedVlmClient(changes: changes))
        check(!proposal.convergenceTriggered, "the plan asks and renders once, so the stop above came during its last render")
        check(agent.assistantProposal == proposal && agent.isAssistantPreviewActive, "a finished plan is kept by the window")
        await bench.open(bench.photoB)
        check(agent.assistantProposal == nil && !agent.isAssistantPreviewActive && agent.steps.isEmpty, "switching the photo drops card, preview and traces")

        // 卡片已经清掉，下面是第二道锁。
        let before = model.settings
        _ = try model.applyDarkroomProposal(proposal)
        try check(model.settings == before && bench.stored(bench.photoB) == nil && agent.statusMessage == L10n.text(RightPhotoBench.wrongPhotoText),
              "a proposal for another photo is not applied")
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        check(!agent.isAssistantPreviewActive && model.saveStatus == L10n.text(RightPhotoBench.wrongPhotoText), "nor previewed")
        let saved = await bench.refusal { _ = try model.saveDarkroomProposalAsPreset(proposal, name: "Other") }
        check(saved == "photo_mismatch", "nor saved as a preset (\(saved ?? "saved"))")

        let switched = await isCancelled {
            agent.isTakeoverLocked = false
            model.open(bench.photoA)
        }
        let ready = await waitUntil { !model.busy && model.result != nil }
        check(ready && switched && model.file == bench.photoA && agent.assistantProposal == nil && !agent.isAssistantPreviewActive
                && !agent.isTakeoverActive && agent.steps.isEmpty,
              "a plan whose photo was switched returns no proposal and leaves nothing behind")
    }

    @MainActor
    static func testAgentMaskEditsRespectWhatWasRead() async throws {
        let bench = try RightPhotoBench(), model = bench.model
        await bench.open(bench.photoA)

        // 共享用例：读到 known，之后用户把蒙版改成 stored。
        let url = URL(fileURLWithPath: FileManager.default.currentDirectoryPath).appendingPathComponent("Shared/fixtures/agent-mask-edits-v1.json")
        let fixture = try JSONSerialization.jsonObject(with: Data(contentsOf: url)) as! [String: Any]
        let presets = fixture["stored_presets"] as! [String: Any]
        func stack(_ object: Any?) throws -> LocalMaskStackSettings {
            try JSONDecoder().decode(LocalMaskStackSettings.self, from: JSONSerialization.data(withJSONObject: object!))
        }
        var count = 0
        for item in fixture["cases"] as! [[String: Any]] where item["client_known"] as? Bool == true {
            let id = item["id"] as! String, expected = item["expected_reason"] as! String
            count += 1
            if let known = item["known"] as? String {
                bench.userEdit { $0 = Adjustments(); $0.localMasks = try? stack(presets[known]) }
                try await bench.getState()
            }
            let held = try stack(presets[item["stored"] as! String])
            bench.userEdit { $0 = Adjustments(); $0.localMasks = held }
            let before = model.settings
            let reply = try await bench.edit(["local.masks": item["edit"]!, "light.contrast": 5.0])
            let refused = expected != "ok"
            check(reason(reply) == expected, "fixture \(id): \(expected) (got \(reply["mask_edit"] ?? "nothing"))")
            try check(model.settings.localMaskSettings == (refused ? held : stack(item["expected_masks"])), "fixture \(id): masks")
            check(abs(model.settings.contrast - 1.05) < 1e-6 && (reply["clamped_fields"] as? [String] ?? []).contains("local.masks") == refused,
                  "fixture \(id): the slider is applied and the reply says whether the masks were left out")
            try await bench.undoOnce()
            check(model.settings == before, "fixture \(id): one undo restores the photo")
        }
        check(count == 12, "all \(count) client_known cases are replayed")

        // 用户改了点名的图层又加了一层：拒绝，再发一次还是拒绝，读过之后才应用。
        bench.userEdit { $0 = Adjustments(); $0.localMaskSettings.layers = [layer("a"), layer("b")] }
        try await bench.getState()
        bench.userEdit { $0.localMaskSettings.layers[0].adjustments.exposureEv = 0.6; $0.localMaskSettings.layers.append(layer("c")) }
        let users = model.settings
        let editA: [String: Any] = ["local.masks": [mask("a", exposure: -1)], "light.contrast": 5.0]
        for round in 1...2 {
            let reply = try await bench.edit(editA)
            check(reason(reply) == "changed_since_read" && model.settings.localMaskSettings == users.localMaskSettings,
                  "round \(round): a layer the user changed since the read is kept")
        }
        check(abs(model.settings.contrast - 1.1) < 1e-6, "the sliders of both edits are applied")
        try await bench.getState()
        let beforeEdit = model.settings
        var reply = try await bench.edit(editA)
        check(reason(reply) == "ok" && model.settings.localMaskSettings.layers.map(\.adjustments.exposureEv) == [-1, 0.5, 0.5], "after a new read the layer is edited")

        // 自己刚写过的图层不用重读；没读过的用户改动仍然受保护。
        reply = try await bench.edit(["local.masks": [mask("a", exposure: -0.5)]])
        check(reason(reply) == "ok" && model.settings.localMaskSettings.layers[0].adjustments.exposureEv == -0.5, "a second edit of the same layer needs no read")
        model.agentController.isTakeoverLocked = false
        model.settings.localMaskSettings.layers[1].adjustments.exposureEv = 0.7
        reply = try await bench.edit(["local.masks": [mask("a", exposure: 0.1)]])
        check(reason(reply) == "ok" && model.settings.localMaskSettings.layers.map(\.adjustments.exposureEv) == [0.1, 0.7, 0.5],
              "a change of another layer does not matter and stays")
        // 用户的改动夹在中间，agent 自己写过的和新加的图层也不用重读。
        reply = try await bench.edit(["local.masks": [mask("a", exposure: 0.2), ["id": "sky", "kind": "linear_gradient"]]])
        check(reason(reply) == "ok" && model.settings.localMaskSettings.layers[0].adjustments.exposureEv == 0.2,
              "the agent's own layer needs no read either, although the user changed another one (\(reply["mask_edit"] ?? "nothing"))")
        reply = try await bench.edit(["local.masks": [mask("sky", exposure: -0.3)]])
        check(reason(reply) == "ok" && model.settings.localMaskSettings.layers.last?.adjustments.exposureEv == -0.3, "nor does a layer it has just added")
        reply = try await bench.edit(["local.masks": [mask("b", exposure: 0.1)]])
        check(reason(reply) == "changed_since_read" && model.settings.localMaskSettings.layers[1].adjustments.exposureEv == 0.7,
              "an accepted edit does not count as having read the user's change")
        try await bench.release()
        for _ in 0..<6 { model.undoAdjustment() }
        check(model.settings == beforeEdit, "undo goes back step by step to the state before the edits")

        // 用户删掉的图层，在 agent 改过别的图层之后也不能被它加回来。
        try await bench.getState()
        bench.userEdit { $0.localMaskSettings.layers.remove(at: 1) }
        let edits: [([String: Any], String)] = [(mask("a", exposure: 0.3), "ok"), (["id": "b", "kind": "radial"], "changed_since_read")]
        for (edit, expected) in edits {
            reply = try await bench.edit(["local.masks": [edit]])
            check(reason(reply) == expected && model.settings.localMaskSettings.layers.map(\.id) == ["a", "c"], "a layer the user deleted stays deleted")
        }
        try await bench.release()

        // HDR 里的回复不列蒙版：读到的还是以前那份。
        try await bench.getState()
        bench.userEdit { $0.localMaskSettings.layers[0].adjustments.exposureEv = 0.9; $0.hdr = HDRSettings() }
        let state = try await bench.getState()
        check((state["state_ui"] as? [String: Any])?["local.masks"] == nil, "in HDR the state lists no masks")
        bench.userEdit { $0.hdr = nil }
        reply = try await bench.edit(["local.masks": [mask("a", exposure: -1)]])
        check(reason(reply) == "changed_since_read" && model.settings.localMaskSettings.layers[0].adjustments.exposureEv == 0.9,
              "a read in HDR does not count as having read the masks")
    }

    @MainActor
    static func testProposalKeepsTheUsersLaterMaskChanges() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        bench.userEdit { $0.localMaskSettings.layers = [layer("a"), layer("b")] }
        let client = FixedVlmClient(changes: [
            "light.exposure": .number(0.4), "local.masks": JSONValue.from(foundation: [mask("a", exposure: -1)])!,
        ])
        var proposal = try await bench.plan(client)

        bench.userEdit { $0.localMaskSettings.layers[1].adjustments.exposureEv = 0.9 }
        let before = model.settings
        let preview = model.activeAgentPreviewSettings
        check(preview?.localMaskSettings.layers.map(\.adjustments.exposureEv) == [-1, 0.9], "the preview shows the proposal on the masks held now")
        check(proposal.maskSummary == L10n.text("修改 1 个蒙版"), "the card counts the proposal's own changes (\(proposal.maskSummary))")
        model.resetDarkroomProposalMetricsForTesting()
        for step in 1...5 {
            model.settings.contrast = 1 + Double(step) * 0.02
            _ = model.activeAgentPreviewSettings
        }
        check(model.darkroomProposalMaskDecodeCountForTesting == 0, "slider steps do not merge the masks again")
        model.settings.contrast = before.contrast
        check(model.saveEdits(), "the slider is saved")
        _ = try model.applyDarkroomProposal(proposal)
        check(model.settings == preview && agent.statusMessage == nil, "the result is what the preview showed (\(agent.statusMessage ?? "no text"))")
        model.undoAdjustment()
        check(model.settings == before, "one undo takes the whole proposal back")

        // 用户改了建议点名的图层：蒙版部分不应用，并说明。
        proposal = try await bench.plan(client)
        bench.userEdit { $0.localMaskSettings.layers[0].adjustments.exposureEv = 0.8 }
        let held = model.settings.localMaskSettings
        check(model.resolveDarkroomProposal(proposal).masksSkippedBecauseChanged && model.activeAgentPreviewSettings?.localMaskSettings == held,
              "a changed layer leaves the masks out of the preview")
        _ = try model.applyDarkroomProposal(proposal)
        check(model.settings.localMaskSettings == held && abs(model.settings.exposure - proposal.proposedChanges["light.exposure"]!.numberValue!) < 1e-6
                && agent.statusMessage == L10n.text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。"), "and out of the photo, and the window says so (\(agent.statusMessage ?? "nil"), \(model.settings.exposure))")

        // 生成之后照片切到 HDR：用真实的 HDR 状态判断，应用前后都说明原因。
        model.undoAdjustment()
        proposal = try await bench.plan(client)
        bench.userEdit { $0.hdr = HDRSettings() }
        let hdr = model.settings
        check(model.resolveDarkroomProposal(proposal).maskRefusal == .hdrUnsupported, "in HDR the card says that masks are left out")
        _ = try model.applyDarkroomProposal(proposal)
        check(model.settings.localMasks == hdr.localMasks && model.settings != hdr
                && agent.statusMessage == L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。"), "in HDR the rest is applied and the window says why the masks are not (\(agent.statusMessage ?? "nil"))")
    }

    @MainActor
    static func testSavesOfAnotherProcessAreNotLost() async throws {
        let bench = try RightPhotoBench(), model = bench.model
        await bench.open(bench.photoA)
        bench.userEdit { $0.localMaskSettings.layers = [layer("a"), layer("b")] }
        try await bench.getState()
        func saveElsewhere(_ change: (inout Adjustments) -> Void) throws {
            let other = try MacEditPersistence(directory: bench.root.appendingPathComponent("Edits"))
            let record = try other.readState(for: bench.photoA)
            var state = record.state!
            change(&state.settings)
            _ = try other.saveState(identity: record.identity, state: state)
        }

        try saveElsewhere { $0.contrast = 1.3; $0.localMaskSettings.layers[0].adjustments.exposureEv = 0.9 }
        let reply = try await bench.edit(["light.exposure": 0.5, "local.masks": [mask("a", exposure: -1)]])
        check(abs(model.settings.contrast - 1.3) < 1e-6 && abs(model.settings.exposure - 0.5) < 1e-6
                && model.settings.localMaskSettings.layers[0].adjustments.exposureEv == 0.9 && reason(reply) == "changed_since_read",
              "what another process saved after the read stays, masks included")
        try check(bench.stored(bench.photoA) == model.settings, "and is in the store")
        try await bench.undoOnce()
        check(abs(model.settings.contrast - 1.3) < 1e-6 && model.settings.exposure == 0, "undo takes only the agent's edit back")

        // 用户自己还有没存的改动：由用户决定留哪份，代理稍后再来。
        try await bench.getState()
        model.setInteracting(true)
        model.settings.saturation = 1.2
        try saveElsewhere { $0.contrast = 1.4 }
        let why = await bench.refusal { _ = try await bench.edit(["light.exposure": 0.5]) }
        check(why == AgentIpcErrorCode.busy.reason && model.pendingExternalReload != nil && model.settings.saturation == 1.2 && model.settings.exposure == 0,
              "with an unsaved change of the user the edit waits for the user's decision (\(why ?? "applied"))")
        try check(abs(bench.stored(bench.photoA)!.contrast - 1.4) < 1e-6, "and overwrites nothing")

        // 询问期间才遇到同样的情况：没写成，刚开始的接管也放开，用户才能去选。
        let late = try RightPhotoBench()
        await late.open(late.photoA)
        late.userEdit { $0.saturation = 1.1 }
        late.agent.autoTakeoverDecisionForTesting = nil
        let request = Task { @MainActor in await late.refusal { _ = try await late.edit(["light.exposure": 0.5]) } }
        let asked = await waitUntil(5) { late.agent.pendingTakeoverConfirmation != nil }
        late.model.setInteracting(true)
        late.model.settings.saturation = 1.2
        let other = try MacEditPersistence(directory: late.root.appendingPathComponent("Edits"))
        let record = try other.readState(for: late.photoA)
        var theirs = record.state!
        theirs.settings.contrast = 1.4
        _ = try other.saveState(identity: record.identity, state: theirs)
        late.agent.resolveTakeoverConfirmation(allowed: true)
        let lateWhy = await request.value
        check(asked && lateWhy == AgentIpcErrorCode.busy.reason && late.model.pendingExternalReload != nil && late.model.settings.exposure == 0
                && !late.agent.isTakeoverActive && !late.model.isAgentTakeoverLocked && !late.agent.isSessionRevoked("s"),
              "a takeover whose first edit has to wait is released (\(lateWhy ?? "applied"))")
    }

    @MainActor
    static func testAgentEditOutcomesAreShownInTheAppsLanguage() async throws {
        defer { UserDefaults.standard.removeVolatileDomain(forName: UserDefaults.argumentDomain) }
        for language in ["zh-Hans", "en"] {
            UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: language], forName: UserDefaults.argumentDomain)
            check((L10n.text(RightPhotoBench.changedText) == RightPhotoBench.changedText) == (language == "zh-Hans"), "\(language): the texts are translated")
            let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
            await bench.open(bench.photoA)
            bench.userEdit { $0.localMaskSettings.layers = [layer("a")] }
            func row(_ label: String, title: String, detail: String, _ status: AgentStepRecord.Status, line: String?) {
                let step = agent.steps.last
                check(step?.title == title && step?.detail == detail && step?.status == status,
                      "\(language), \(label): step (got \(step?.title ?? "none") | \(step?.detail ?? "") | \(step?.status.rawValue ?? ""))")
                check(model.saveStatusIsNotice == (line != nil) && (line == nil || model.saveStatus == line), "\(language), \(label): status line (got \(model.saveStatus))")
                check(step?.notice == (status == .failed || line != nil && line != L10n.text("未变化") ? line : nil), "\(language), \(label): takeover bar")
            }
            let changed = L10n.text(RightPhotoBench.changedText), unchanged = L10n.text("未变化")
            let edit: [String: Any] = ["local.masks": [mask("a", exposure: -1)]]

            for note in ["note", ""] {
                let sliders = edit.merging(["light.exposure": 0.2]) { $1 }
                _ = try await bench.edit(sliders, note: note)
                row("changed, masks left out", title: note.isEmpty ? L10n.text("已应用") : note, detail: "light.exposure · \(changed)", .completed, line: changed)
                let reply = try await bench.edit(edit, note: note)
                row("only masks, left out", title: note.isEmpty ? unchanged : note, detail: changed, .failed, line: changed)
                check(reply["applied"] as? Bool == true && (reply["applied_fields"] as? [String])?.isEmpty == true
                        && reply["clamped_fields"] as? [String] == ["local.masks"], "\(language): the reply says that nothing was applied")
                _ = try await bench.edit(["light.exposure": 0.2], note: note)
                row("changed", title: note.isEmpty ? L10n.text("已应用") : note, detail: "light.exposure", .completed, line: nil)
                _ = try await bench.edit(["light.exposure": 0.0], note: note)
                row("nothing changed", title: note.isEmpty ? unchanged : note, detail: unchanged, .completed, line: unchanged)
                let notApplied = L10n.text(RightPhotoBench.notAppliedText)
                let why = await bench.refusal { _ = try await bench.edit(["light.exposure": 3.0], note: note) }
                check(why == AgentIpcErrorCode.jumpConfirmationRequired.reason, "\(language): a large jump is refused (\(why ?? "applied"))")
                row("refused", title: note.isEmpty ? notApplied : note, detail: notApplied, .failed, line: notApplied)
            }

            // 还没问就拒绝的只在状态栏说；没人回答的另留一步；用户自己拒绝的不用再说。
            let notApplied = L10n.text(RightPhotoBench.notAppliedText)
            func refused(_ session: String = "s", while change: () async -> Void = {}) async -> (why: String?, steps: Int, line: String) {
                let steps = agent.steps.count
                model.saveStatusKey = ""
                let request = Task { @MainActor in await bench.refusal { _ = try await bench.edit(edit, session: session) } }
                await change()
                let why = await request.value
                return (why, agent.steps.count - steps, model.saveStatus)
            }
            model.exporting = true
            let duringExport = await refused()
            check(duringExport == (AgentIpcErrorCode.busy.reason, 0, notApplied), "\(language): an edit that comes during an export is not dropped silently")
            model.exporting = false
            try await bench.release()
            agent.autoTakeoverDecisionForTesting = nil
            agent.confirmationTimeoutSeconds = 0.2
            let unanswered = await refused("nobody")
            check(unanswered == (AgentIpcErrorCode.userRevoked.reason, 1, notApplied), "\(language): the window says that nobody answered")
            agent.confirmationTimeoutSeconds = 60
            let denied = await refused("denied") {
                _ = await waitUntil(5) { agent.pendingTakeoverConfirmation != nil }
                agent.resolveTakeoverConfirmation(allowed: false)
            }
            check(denied == (AgentIpcErrorCode.userRevoked.reason, 0, ""), "\(language): a user who denied is not told again")
            agent.autoTakeoverDecisionForTesting = true

            bench.userEdit { $0.hdr = HDRSettings() }
            try await bench.getState()
            _ = try await bench.edit(edit)
            let hdr = L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。")
            row("HDR", title: "note", detail: hdr, .failed, line: hdr)
        }
    }

    @MainActor
    static func testRestoreGoesBackToTheStateBeforeTheLastTakeover() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        try await bench.getState()
        let first = try await bench.edit(["light.exposure": 0.5])
        let same = try await bench.edit(["light.exposure": 0.1])
        check(first["baseline_snapshot_id"] as? String != nil && first["baseline_snapshot_id"] as? String == same["baseline_snapshot_id"] as? String,
              "edits of one takeover share a baseline")
        try await bench.release()
        bench.userEdit { $0.localMaskSettings.layers = [layer("a")] }
        let users = model.settings
        let second = try await bench.edit(["light.contrast": 10.0])
        check(second["baseline_snapshot_id"] as? String != first["baseline_snapshot_id"] as? String, "the next takeover of the session has its own baseline")
        try await bench.release()
        check(model.restoreBeforeAgentEdit() && model.settings == users, "restore keeps what the user did between two takeovers")

        // 同一会话换到另一张照片：基准是那张照片自己的，另一张照片上点恢复不起作用。
        _ = try await bench.edit(["light.contrast": 10.0])
        try await bench.release()
        let onA = model.settings
        await bench.open(bench.photoB)
        try await bench.getState()
        let idle = try await bench.edit(["light.contrast": 0.0])
        check(idle["baseline_snapshot_id"] is NSNull, "an edit without effect on the second photo reports no baseline of the first")
        _ = try await bench.edit(["light.contrast": 10.0])
        try await bench.release()
        check(agent.recentAgentEditBanner?.photoPath == model.canonicalSnapshotPhotoKey(bench.photoB)
                && agent.recentAgentEditBanner?.baselineSnapshot.photoKey == model.canonicalSnapshotPhotoKey(bench.photoB), "the second photo has its own baseline")
        await bench.open(bench.photoA)
        check(!model.restoreBeforeAgentEdit() && model.settings == onA, "restore does nothing on the other photo")
        await bench.open(bench.photoB)
        check(model.restoreBeforeAgentEdit() && model.settings.contrast == 1, "and works on its own")

        // 从没改过的 RAW：默认捕获锐化和默认降噪也要原样回来。
        let raw = bench.root.appendingPathComponent("new.DNG")
        try FileManager.default.copyItem(at: URL(fileURLWithPath: "lutools/examples/DJI_20250602164503_0444_D.DNG"), to: raw)
        await bench.open(raw)
        let opened = model.settings
        check(opened.captureSharpening == model.openBaselineCaptureSharpening && opened.captureSharpening != .v4LegacyDefault,
              "a new RAW opens with automatic capture sharpening")
        try await bench.getState()
        _ = try await bench.edit(["light.contrast": 10.0], target: raw.path)
        try await bench.release()
        check(model.restoreBeforeAgentEdit() && model.settings == opened, "restore on a new RAW brings back how it opened")
    }

    @MainActor
    static func testRunningStrokeIsKeptAndNoneStartsDuringATakeover() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        model.localEditMode = .localMasks
        bench.userEdit { $0.localMaskSettings.layers = [layer("a")] }
        let before = model.settings
        func beginStroke() {
            model.selectedMaskLayerID = nil
            model.selectedMaskComponentID = nil
            check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.2)), "a stroke starts")
            model.appendMaskBrushPoint(LocalMaskPoint(x: 0.5, y: 0.5))
        }
        func strokes() -> Int { model.settings.localMaskSettings.layers.flatMap(\.components).reduce(0) { $0 + $1.brush.strokes.count } }

        try await bench.getState()
        beginStroke()
        agent.autoTakeoverDecisionForTesting = nil
        let request = Task { @MainActor in try await bench.edit(["local.masks": [mask("a", exposure: -1)]]) }
        let asked = await waitUntil(5) { agent.pendingTakeoverConfirmation != nil }
        check(asked && !model.isMaskBrushStrokeActive && strokes() == 1 && !model.scheduler.interacting, "the running stroke is finished before the user is asked")
        agent.resolveTakeoverConfirmation(allowed: true)
        let reply = try await request.value
        check(reason(reply) == "ok" && strokes() == 1 && model.settings.localMaskSettings.layers.first { $0.id == "a" }?.adjustments.exposureEv == -1,
              "the stroke is kept and the agent's own layer is edited")

        // 锁住时画布上不能再画，已经打开的“选择对象”除外。
        check(!model.canUseLocalMaskCanvasTools && !model.showsLocalEditCanvas && !model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.3, y: 0.3)),
              "no stroke starts during a takeover")
        model.localEditMode = .spotHeal
        check(!model.canUseSpotHealCanvasTools && !model.beginSpotHealGesture(at: SpotHealPoint(x: 0.3, y: 0.3)), "nor a spot")
        model.localEditMode = .localMasks
        try await bench.release()
        check(model.canUseLocalMaskCanvasTools && model.showsLocalEditCanvas, "after the takeover the tools are back")
        model.undoAdjustment()
        check(strokes() == 1 && model.settings.localMaskSettings.layers.first { $0.id == "a" }?.adjustments.exposureEv == 0.5, "the first undo takes the agent's edit back")
        model.undoAdjustment()
        check(model.settings == before, "the second undo takes the stroke back")

        bench.userEdit { $0.localMaskSettings.layers = [layer("range", shape: .luminanceRange(.init()))] }
        model.selectedMaskLayerID = "range"
        model.selectedMaskComponentID = "range-c"
        model.maskRangeEyedropperEnabled = true
        let sampling = model.maskRangeEyedropperActive
        agent.beginOrContinueTakeover(sessionID: "s", sourceKind: .agentMCP, label: "")
        check(sampling && !model.maskRangeEyedropperActive, "the range eyedropper waits during a takeover")
        model.maskRangeEyedropperEnabled = false
        try await bench.release()

        // 画布上别的取色和拖动工具也一样：拖到一半的不再跟着指针改照片。
        let tools: [(EditorAdjustmentTool, ReferenceWritableKeyPath<EditorModel, Bool>, KeyPath<EditorModel, Bool>)] = [
            (.hsl, \.hslTargetEnabled, \.hslTargetActive), (.toneCurve, \.curveTargetEnabled, \.curveTargetActive),
            (.whiteBalance, \.wbEyedropperEnabled, \.wbProbeActive), (.pointColor, \.pointColorEyedropperEnabled, \.pointColorEyedropperActive),
        ]
        for (tool, enabled, active) in tools {
            model.selectAdjustmentTool(tool)
            model[keyPath: enabled] = true
            let before = model[keyPath: active]
            agent.beginOrContinueTakeover(sessionID: "s", sourceKind: .agentMCP, label: "")
            check(before && !model[keyPath: active], "the \(tool) tool on the canvas waits during a takeover (\(before))")
            try await bench.release()
            model[keyPath: enabled] = false
        }
        model.localEditMode = .localMasks

        // 会话已获准时没有询问，手柄拖到一半和污点画到一半也要留下；暗房助手自己的方案也一样。
        agent.autoTakeoverDecisionForTesting = true
        model.setInteracting(true)
        model.settings.localMaskSettings.layers[0].adjustments.exposureEv = 0.7
        _ = try await bench.edit(["light.exposure": 0.5])
        try await bench.undoOnce()
        check(model.settings.localMaskSettings.layers[0].adjustments.exposureEv == 0.7 && model.settings.exposure == 0, "a dragged handle is kept as the user's own step")
        model.localEditMode = .spotHeal
        check(model.beginSpotHealGesture(at: SpotHealPoint(x: 0.3, y: 0.3)), "a spot starts")
        _ = try await bench.edit(["light.exposure": 0.5])
        try await bench.undoOnce()
        check(model.settings.spotHealSettings.items.count == 1 && model.settings.exposure == 0, "a spot is kept as the user's own step")
        model.localEditMode = .localMasks
        beginStroke()
        var proposal: DarkroomAssistantProposal?
        for _ in 0..<5 where proposal == nil {
            // 收笔会引起一次渲染，正好撞上读示波器时方案报忙，再来一次即可。
            proposal = try? await model.runDarkroomAssistant(prompt: "x", vlmClient: FixedVlmClient(changes: ["light.exposure": .number(-0.4)]))
        }
        check(strokes() == 1 && proposal?.baseMasks == model.settings.localMasks, "a plan of the assistant starts from the finished stroke")
    }

    @MainActor
    static func testClosingTheSidebarEndsThePreview() async throws {
        let bench = try RightPhotoBench(), model = bench.model, agent = bench.agent
        await bench.open(bench.photoA)
        agent.assistantSidebarOpen = true
        let client = FixedVlmClient(changes: ["light.exposure": .number(0.4)])
        let proposal = try await bench.plan(client)
        check(proposal.targetSettings.exposure > 0.1 && model.activeAgentPreviewSettings == proposal.targetSettings, "the preview is on")
        let previewed = await waitUntil { !model.busy && model.publishedResultTileRenderID == model.detailTileRenderID }
        check(previewed, "the preview renders")
        let shown = model.result?.storageIdentity
        agent.assistantSidebarOpen.toggle()
        check(!agent.isAssistantPreviewActive && model.activeAgentPreviewSettings == nil, "closing the sidebar turns the preview off")
        let rendered = await waitUntil { !model.busy && model.result?.storageIdentity !== shown && model.publishedResultTileRenderID == model.detailTileRenderID }
        check(rendered, "and the photo is rendered as it is stored")
        agent.assistantSidebarOpen.toggle()
        check(agent.assistantProposal == proposal && !agent.isAssistantPreviewActive, "the card is back with the preview off")
        _ = try model.applyDarkroomProposal(proposal)
        check(model.settings == proposal.targetSettings, "and can be applied")

        // 分析时关掉侧栏：建议留着，试看不自己打开。
        model.undoAdjustment()
        _ = try await bench.plan(LateVlmClient(changes: ["light.exposure": .number(0.4)]) { agent.assistantSidebarOpen = false })
        check(agent.assistantProposal != nil && !agent.isAssistantPreviewActive, "a plan that ends with the sidebar closed starts no preview")
    }

    @MainActor
    static func testQuarterTurnsGoRound() async throws {
        let bench = try RightPhotoBench(), model = bench.model
        await bench.open(bench.photoA)
        for (from, mode, value, expected) in [(3, "diff", 1.0, 0), (0, "diff", -1.0, 3), (2, "absolute", 5.0, 1), (1, "absolute", -1.0, 3)] {
            bench.userEdit {
                $0 = Adjustments()
                var geometry = $0.geometrySettings
                geometry.quarterTurns = from
                $0.setGeometrySettings(geometry)
                $0.contrast = 1.01 + Double(from) * 0.01
            }
            let before = model.settings
            let reply = try await bench.edit(["geometry.quarter_turns": value], extra: ["mode": mode])
            check(model.settings.geometrySettings.quarterTurns == expected && (reply["clamped_fields"] as? [String]) == [],
                  "\(mode) \(value) from \(from) turns to \(expected) (got \(model.settings.geometrySettings.quarterTurns), \(reply["clamped_fields"] ?? ""))")
            try await bench.undoOnce()
            check(model.settings == before, "one undo turns the photo back")
        }
    }

    private final class TwoStepLookVlmClient: AgentVlmClientProtocol, @unchecked Sendable {
        private var turn = 0
        private let knownRecipeID: String
        init(knownRecipeID: String) { self.knownRecipeID = knownRecipeID }
        func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
            turn += 1
            if turn == 1 {
                return AgentVlmPlannerResponse(
                    stepSummary: "Apply known recipe",
                    reasoning: "Valid recipe look",
                    changes: ["looks.reference": .object(["kind": .string("recipe"), "id": .string(knownRecipeID)])],
                    done: false
                )
            }
            return AgentVlmPlannerResponse(
                stepSummary: "Try unknown look with exposure",
                reasoning: "Unknown look must be left out",
                changes: [
                    "looks.reference": .object(["kind": .string("builtin"), "id": .string("nope.cube")]),
                    "light.exposure": .number(0.25),
                ],
                done: true
            )
        }
    }

    @MainActor
    static func testUnknownLookIsNamedAsLeftOut() async throws {
        let bench = try RightPhotoBench(), model = bench.model
        await bench.open(bench.photoA)
        _ = try await bench.getState()

        let unknownLook: [String: Any] = ["kind": "builtin", "id": "nope.cube"]
        let both = try await bench.edit(["looks.reference": unknownLook, "light.exposure": 0.5])
        check(both["applied_fields"] as? [String] == ["light.exposure"],
              "unknown look is omitted from applied_fields (got \(both["applied_fields"] ?? ""))")
        check(both["clamped_fields"] as? [String] == ["looks.reference"],
              "unknown look is listed in clamped_fields (got \(both["clamped_fields"] ?? ""))")
        check(abs(model.settings.exposure - 0.5) < 1e-6 && model.selectedFilmID.isEmpty && model.settings.masterRecipeID == nil,
              "other fields apply while photo look stays untouched")

        let only = try await bench.edit(["looks.reference": unknownLook])
        check(only["applied_fields"] as? [String] == [],
              "unknown-only look edit applies nothing (got \(only["applied_fields"] ?? ""))")
        check(only["clamped_fields"] as? [String] == ["looks.reference"],
              "unknown-only look edit reports looks.reference in clamped_fields (got \(only["clamped_fields"] ?? ""))")

        do {
            _ = try await model.handleAgentRpc(
                method: "render_preview",
                params: ["adjustments_override": ["changes": ["looks.reference": unknownLook]]]
            )
            check(false, "render_preview must reject an unknown look")
        } catch let err as AgentRpcError {
            check(err.code == .invalidParams && err.message.contains("looks.reference"),
                  "render_preview names looks.reference in InvalidParams (\(err.message))")
        }
        try await bench.release()

        // 照片已经在用、只是文件暂时不在的外观，发回来时在三种模式下都保留。
        for mode in ["diff", "absolute", "replace"] {
            var s = Adjustments()
            var film = "/gone/my look.cube"
            let sentBack = AgentV25ParameterMapper.snapshotUIState(
                from: s, filmID: film, activePhotoPath: nil, windowID: "w", isRaw: false
            )["state_ui"]?.objectValue?["looks.reference"]?.foundationObject ?? [:]
            let clamped = try AgentV25ParameterMapper.applyChanges(
                ["looks.reference": sentBack], to: &s, filmID: &film, films: [], mode: mode
            )
            check(film == "/gone/my look.cube" && clamped.isEmpty,
                  "\(mode): look whose file is missing is kept when sent back (film=\(film), clamped=\(clamped))")
        }

        // 暗房助手步骤里遇到不存在的外观时保留原外观，且从该步修改与最终建议中剔除。
        if let knownRecipeID = MasterRecipe.allRecipes.first?.id {
            let proposal = try await bench.plan(TwoStepLookVlmClient(knownRecipeID: knownRecipeID))
            check(proposal.targetSettings.masterRecipeID == knownRecipeID,
                  "assistant preserves the known look when a later step names an unknown look")
            check(proposal.steps.count >= 2
                    && proposal.steps[0].proposedChanges["looks.reference"] != nil
                    && proposal.steps[1].proposedChanges["looks.reference"] == nil,
                  "assistant removes unknown look from the step that proposed it")
        }

        // LooksNamedLikeTheCatalogAreFoundInARealReply: list_catalog_looks 给的文件名、名称对象与纯文本名称在真实模型回复中都能命中。
        let tealFilm = Film(name: "Teal", url: URL(fileURLWithPath: "/x/LUTs/Teal_Test.cube"))
        for lookJSON in [#"{"kind":"builtin","id":"Teal_Test.cube"}"#, #"{"id":"Teal"}"#, #""Teal""#] {
            let parsed = try AgentVlmPlannerResponse.parse(
                fromContent: #"{"reasoning":"r","mode":"diff","done":true,"changes":{"looks.reference":"# + lookJSON + "}}"
            )
            var s = Adjustments()
            var film = ""
            let clamped = try AgentV25ParameterMapper.applyChanges(
                parsed.changes.mapValues(\.foundationObject), to: &s, filmID: &film, films: [tealFilm]
            )
            check(film == "/x/LUTs/Teal_Test.cube" && clamped.isEmpty,
                  "catalog look \(lookJSON) resolves to Teal_Test.cube (got film=\(film), clamped=\(clamped))")
        }

        // OnlyAClearRequestRemovesTheLook: 只有明确的清除请求才移除当前外观；无有效 id 的对象或数字保持原样并记入 clamped。
        func parseAnyJSON(_ text: String) throws -> Any {
            try JSONSerialization.jsonObject(with: Data(text.utf8), options: [.fragmentsAllowed])
        }
        for (lookJSON, shouldClear) in [
            (#"{"kind":"builtin","name":"Velvia"}"#, false),
            (#"{"kind":"builtin","id":5}"#, false),
            ("5", false),
            ("null", true),
            (#""""#, true),
            (#"{"kind":"neutral"}"#, true),
            (#"{"kind":"neutral","id":null}"#, true),
            (#"{"id":null}"#, true),
        ] {
            var s = Adjustments()
            var film = "/x/LUTs/Teal_Test.cube"
            let rawLook = try parseAnyJSON(lookJSON)
            let clamped = try AgentV25ParameterMapper.applyChanges(
                ["looks.reference": rawLook], to: &s, filmID: &film, films: []
            )
            check(film == (shouldClear ? "" : "/x/LUTs/Teal_Test.cube"),
                  "OnlyAClearRequestRemovesTheLook(\(lookJSON)): film=\(film), expected clear=\(shouldClear)")
            check(clamped == (shouldClear ? [] : ["looks.reference"]),
                  "OnlyAClearRequestRemovesTheLook(\(lookJSON)): clamped=\(clamped)")
        }

        // LookThatCannotBeUsedHereIsLeftOut: 类型不对或 HDR 下请求换外观都记入 clamped，原样传回照片已有外观则不报。
        for (lookJSON, isHDR) in [
            ("true", false),
            (#"["Teal"]"#, false),
            (#""Teal""#, true),
            (#"{"kind":"recipe","id":"\#(MasterRecipe.allRecipes.first!.id)"}"#, true),
            ("null", true),
        ] {
            var s = Adjustments()
            if isHDR { s.hdr = HDRSettings() }
            var film = "/x/LUTs/Other.cube"
            let rawLook = try parseAnyJSON(lookJSON)
            let clamped = try AgentV25ParameterMapper.applyChanges(
                ["looks.reference": rawLook], to: &s, filmID: &film, films: [tealFilm]
            )
            check(film == "/x/LUTs/Other.cube" && clamped == ["looks.reference"],
                  "LookThatCannotBeUsedHereIsLeftOut(\(lookJSON), hdr=\(isHDR)): film=\(film), clamped=\(clamped)")
            if isHDR {
                let sentBack = AgentV25ParameterMapper.snapshotUIState(
                    from: s, filmID: film, activePhotoPath: nil, windowID: "w", isRaw: false
                )["state_ui"]?.objectValue?["looks.reference"]?.foundationObject ?? NSNull()
                let echoClamped = try AgentV25ParameterMapper.applyChanges(
                    ["looks.reference": sentBack], to: &s, filmID: &film, films: [tealFilm]
                )
                check(film == "/x/LUTs/Other.cube" && echoClamped.isEmpty,
                      "HDR echo of photo's current look is never reported (clamped=\(echoClamped))")
            }
        }

        // LookAskedForInHdrIsNamedAsLeftOut: HDR 照片上通过 apply_edits / render_preview 请求换外观。
        bench.userEdit { $0 = Adjustments(); $0.hdr = HDRSettings() }
        _ = try await bench.getState()
        let hdrChanges: [String: Any] = [
            "looks.reference": ["kind": "recipe", "id": MasterRecipe.allRecipes.first!.id],
            "light.exposure": 0.5,
        ]
        let hdrReply = try await bench.edit(hdrChanges)
        check(hdrReply["applied_fields"] as? [String] == ["light.exposure"],
              "HDR look request omitted from applied_fields (got \(hdrReply["applied_fields"] ?? ""))")
        check(hdrReply["clamped_fields"] as? [String] == ["looks.reference"],
              "HDR look request listed in clamped_fields (got \(hdrReply["clamped_fields"] ?? ""))")
        do {
            _ = try await model.handleAgentRpc(
                method: "render_preview",
                params: ["adjustments_override": ["changes": hdrChanges]]
            )
            check(false, "HDR render_preview must reject a look change")
        } catch let err as AgentRpcError {
            check(err.code == .invalidParams && err.message.contains("looks.reference"),
                  "HDR render_preview names looks.reference in InvalidParams (\(err.message))")
        }
        try await bench.release()
    }

    /// 普通照片的 AI 助手白平衡（预览、应用、提案、撤销、大师配方锁定与 RAW 不变）。
    @MainActor
    static func testAgentRasterWhiteBalanceRealRender() async throws {
        func meanRGB(_ image: CGImage) -> (r: Double, g: Double, b: Double) {
            let w = min(image.width, 64), h = min(image.height, 64)
            var px = [UInt8](repeating: 0, count: w * h * 4)
            let cs = CGColorSpace(name: CGColorSpace.sRGB)!
            let ctx = CGContext(data: &px, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                                space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
            var sr = 0.0, sg = 0.0, sb = 0.0
            for i in stride(from: 0, to: px.count, by: 4) {
                sr += Double(px[i]); sg += Double(px[i + 1]); sb += Double(px[i + 2])
            }
            let n = Double(w * h)
            return (sr / n, sg / n, sb / n)
        }
        func makeNeutralGreyPNG(at url: URL) throws {
            let w = 128, h = 96
            var px = [UInt8](repeating: 255, count: w * h * 4)
            for i in stride(from: 0, to: px.count, by: 4) { px[i] = 140; px[i + 1] = 140; px[i + 2] = 140 }
            let cs = CGColorSpace(name: CGColorSpace.sRGB)!
            let img = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4,
                              space: cs, bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue),
                              provider: CGDataProvider(data: Data(px) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
            let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
            CGImageDestinationAddImage(dest, img, nil)
            check(CGImageDestinationFinalize(dest), "neutral grey PNG written")
        }

        let bench = try RightPhotoBench()
        let grey = bench.root.appendingPathComponent("neutral-grey.png")
        try makeNeutralGreyPNG(at: grey)
        let model = bench.model
        func waitSettled(_ label: String) async {
            let ok = await waitUntil { !model.busy && model.result != nil }
            check(ok, label)
        }
        await bench.open(grey)
        let neutralRGB = meanRGB(model.result!.image)
        check(abs(neutralRGB.r - neutralRGB.b) < 3.0, "neutral PNG starts neutral: \(neutralRGB)")

        // 1. 助手给 PNG 设 4000 K：预览与应用一致、画面真的变冷、模式保持 camera、撤销一步还原。
        _ = try await bench.getState()
        let preview = try await model.renderZeroWriteAgentPreview(
            changes: ["color.white_balance.temperature_kelvin": 4000.0],
            mode: "diff", units: "ui", maxEdge: 256, format: "png"
        )
        check(preview.settings.whiteBalanceMode == .camera && abs(preview.settings.temperature - 4000.0) < 1e-3,
              "raster preview keeps mode=.camera and 4000 K (got mode=\(preview.settings.whiteBalanceMode), T=\(preview.settings.temperature))")
        let previewImage = CGImageSourceCreateImageAtIndex(
            CGImageSourceCreateWithData(Data(base64Encoded: preview.encodedBase64)! as CFData, nil)!, 0, nil)!
        let previewRGB = meanRGB(previewImage)
        check(previewRGB.b > previewRGB.r + 15.0, "raster preview really shifts cooler at 4000 K: \(previewRGB)")

        let reply4000 = try await bench.edit(["color.white_balance.temperature_kelvin": 4000.0])
        check(reply4000["applied_fields"] as? [String] == ["color.white_balance.temperature_kelvin"],
              "4000 K reported in applied_fields (got \(reply4000["applied_fields"] ?? ""))")
        check((reply4000["clamped_fields"] as? [String] ?? []).isEmpty, "4000 K has no clamped_fields")
        await waitSettled("render settles after 4000 K apply")
        check(model.settings.whiteBalanceMode == .camera && abs(model.settings.temperature - 4000.0) < 1e-3,
              "applied raster WB stays .camera / 4000 K after render")
        let appliedRGB = meanRGB(model.result!.image)
        check(appliedRGB.b > appliedRGB.r + 15.0 && abs(appliedRGB.r - previewRGB.r) < 4.0 && abs(appliedRGB.b - previewRGB.b) < 4.0,
              "applied raster image matches preview and really shifts cooler: apply=\(appliedRGB), preview=\(previewRGB)")

        // 提案预览（EditorModel+DarkroomProposal.swift 第三调用方）同样保持 .camera 且产出 4000 K。
        try await bench.release()
        model.undoAdjustment()
        let undoneOk = await waitUntil { !model.busy && abs(model.settings.temperature - 6500.0) < 1e-3 }
        check(undoneOk, "single undo restores neutral temperature")
        let undoneRGB = meanRGB(model.result!.image)
        check(abs(undoneRGB.r - neutralRGB.r) < 3.0 && abs(undoneRGB.b - neutralRGB.b) < 3.0,
              "single undo restores neutral pixels: \(undoneRGB)")

        let proposal = DarkroomAssistantProposal(
            prompt: "cool",
            proposedChanges: ["color.white_balance.temperature_kelvin": .number(-2500.0)],
            targetSettings: model.settings,
            targetFilmID: model.selectedFilmID,
            steps: [],
            finalScopes: preview.scopes,
            convergenceTriggered: false,
            jumpCheck: .none,
            requiresJumpConfirmation: false,
            jumpConfirmed: true,
            previewJPEGBase64: nil,
            photoPath: model.file!.resolvingSymlinksInPath().standardizedFileURL.path
        )
        let resolvedProp = model.resolveDarkroomProposal(proposal)
        check(resolvedProp.targetSettings.whiteBalanceMode == .camera && abs(resolvedProp.targetSettings.temperature - 4000.0) < 1e-3,
              "resolveDarkroomProposal keeps .camera / 4000 K on raster (got \(resolvedProp.targetSettings.whiteBalanceMode) / \(resolvedProp.targetSettings.temperature))")

        // 2. 用户已设 4000 / +18，助手只改 tint +5：4000 K 保留、tint 变 +23、画面仍偏冷；mode=temperature/relative 不改数值；mode=camera/none 回到 6500/0。
        bench.userEdit { $0.whiteBalanceMode = .camera; $0.temperature = 4000; $0.tint = 18 }
        await waitSettled("user 4000/+18 renders")
        _ = try await bench.getState()
        _ = try await bench.edit(["color.white_balance.tint": 5.0])
        await waitSettled("render settles after tint +5")
        check(model.settings.whiteBalanceMode == .camera && abs(model.settings.temperature - 4000.0) < 1e-3 && abs(model.settings.tint - 23.0) < 1e-3,
              "tint-only edit keeps 4000 K and updates tint to +23 (got \(model.settings.whiteBalanceMode) \(model.settings.temperature)/\(model.settings.tint))")
        let tintedRGB = meanRGB(model.result!.image)
        check(tintedRGB.b > tintedRGB.r + 12.0, "tint-only edit keeps cool rendered pixels: \(tintedRGB)")

        for modeName in ["temperature", "relative"] {
            _ = try await bench.edit(["color.white_balance.mode": modeName])
            check(model.settings.whiteBalanceMode == .camera && abs(model.settings.temperature - 4000.0) < 1e-3 && abs(model.settings.tint - 23.0) < 1e-3,
                  "mode=\(modeName) on raster changes no numbers")
        }
        for resetMode in ["camera", "none"] {
            bench.userEdit { $0.whiteBalanceMode = .camera; $0.temperature = 4000; $0.tint = 18 }
            _ = try await bench.getState()
            _ = try await bench.edit(["color.white_balance.mode": resetMode])
            await waitSettled("render settles after mode=\(resetMode)")
            check(model.settings.whiteBalanceMode == .camera && abs(model.settings.temperature - 6500.0) < 1e-3 && abs(model.settings.tint) < 1e-3,
                  "mode=\(resetMode) on raster resets to 6500 / 0")
            let resetRGB = meanRGB(model.result!.image)
            check(abs(resetRGB.r - neutralRGB.r) < 3.0 && abs(resetRGB.b - neutralRGB.b) < 3.0,
                  "mode=\(resetMode) renders neutral pixels: \(resetRGB)")
        }

        // 3. 大师配方 v6 叠加语义与普通照片白平衡解锁（任务单 60 第 5、9 条 & 任务单 65 第 4 条）。
        try await bench.release()
        let v6Recipe = MasterRecipe.selectableRecipes[0]
        bench.userEdit {
            $0 = Adjustments()
            $0.exposure = 0.65
            $0.highlights = -0.20
            $0.shadows = 0.15
            $0.temperature = 5200
            $0.tint = 9
            $0.whiteBalanceMode = .asShot
        }
        await waitSettled("raster base edits before v6 recipe")
        _ = try await bench.getState()
        let applyV6 = try await bench.edit([
            "looks.reference": ["kind": "recipe", "id": v6Recipe.id],
        ])
        check(applyV6["applied_fields"] as? [String] == ["looks.reference"],
              "agent applies v6 recipe cleanly (got \(applyV6["applied_fields"] ?? ""))")
        check((applyV6["clamped_fields"] as? [String] ?? []).isEmpty,
              "agent v6 recipe has no clamped fields (got \(applyV6["clamped_fields"] ?? ""))")
        check(model.settings.masterRecipeID == v6Recipe.id &&
              model.settings.hasActiveRecipeOverlay &&
              model.settings.recipeOverlay == v6Recipe.overlay &&
              abs(model.settings.exposure - 0.65) < 1e-6 &&
              abs(model.settings.highlights - (-0.20)) < 1e-6 &&
              abs(model.settings.shadows - 0.15) < 1e-6 &&
              abs(model.settings.temperature - 5200) < 1e-6 &&
              abs(model.settings.tint - 9) < 1e-6,
              "agent v6 recipe writes recipeOverlay and preserves all five user base values")

        let uiSnapshot = AgentV25ParameterMapper.snapshotUIState(
            from: model.settings, filmID: model.selectedFilmID, activePhotoPath: nil, windowID: "w", isRaw: false
        )
        let stateUI = uiSnapshot["state_ui"]?.objectValue ?? [:]
        let topOverlay = uiSnapshot["recipe_overlay"]?.objectValue
        let nestedOverlay = stateUI["looks.recipe_overlay"]?.objectValue
        check(topOverlay?["id"]?.stringValue == v6Recipe.id &&
              nestedOverlay?["id"]?.stringValue == v6Recipe.id &&
              topOverlay?["exposure"]?.numberValue == v6Recipe.overlay.exposure,
              "snapshotUIState exposes read-only recipe_overlay metadata")

        // 停用配方 cinestill_800t 必须被明确拒绝，不可静默替换为其他配方。
        let retiredReply = try await bench.edit([
            "looks.reference": ["kind": "recipe", "id": "cinestill_800t"],
        ])
        check((retiredReply["applied_fields"] as? [String] ?? []).isEmpty &&
              retiredReply["clamped_fields"] as? [String] == ["looks.reference"] &&
              model.settings.masterRecipeID == v6Recipe.id,
              "retired cinestill_800t is refused cleanly without substituting another look")

        // v6 普通照片不再锁白平衡：色温、色调可直接修改。
        let unlockedWB = try await bench.edit([
            "color.white_balance.temperature_kelvin": 4400.0,
            "color.white_balance.tint": 14.0,
        ])
        check(Set(unlockedWB["applied_fields"] as? [String] ?? []) ==
              Set(["color.white_balance.temperature_kelvin", "color.white_balance.tint"]) &&
              (unlockedWB["clamped_fields"] as? [String] ?? []).isEmpty &&
              abs(model.settings.temperature - 4400.0) < 1e-3 &&
              abs(model.settings.tint - 23.0) < 1e-3,
              "v6 recipe on raster unlocks agent white balance edits (got \(unlockedWB))")

        // 旧版（v5 无 recipeOverlay）大师配方在普通照片上仍保持锁白平衡兼容行为。
        try await bench.release()
        let v5RecipeData = try JSONEncoder().encode(v6Recipe)
        var v5RecipeRow = try JSONSerialization.jsonObject(with: v5RecipeData) as! [String: Any]
        v5RecipeRow["settingsVersion"] = 5
        v5RecipeRow.removeValue(forKey: "opticalDiffusion")
        v5RecipeRow.removeValue(forKey: "filmEmulsion")
        let legacyV5Recipe = try JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: v5RecipeRow))
        bench.userEdit { $0.applyMasterRecipe(legacyV5Recipe) }
        await waitSettled("legacy v5 master recipe renders on raster")
        let recipeBefore = model.settings
        _ = try await bench.getState()
        let lockedOnly = try await bench.edit([
            "color.white_balance.temperature_kelvin": 4000.0,
            "color.white_balance.tint": 15.0,
            "color.white_balance.mode": "temperature",
        ])
        check((lockedOnly["applied_fields"] as? [String] ?? []).isEmpty,
              "legacy v5 raster master recipe locks WB out of applied_fields (got \(lockedOnly["applied_fields"] ?? ""))")
        check(Set(lockedOnly["clamped_fields"] as? [String] ?? []) == Set(["color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint"]),
              "legacy v5 raster master recipe lists locked WB in clamped_fields (got \(lockedOnly["clamped_fields"] ?? ""))")
        check(model.settings == recipeBefore, "legacy v5 raster master recipe settings unchanged when only locked WB requested")

        let mixedReply = try await bench.edit(["light.exposure": 0.3, "color.white_balance.temperature_kelvin": 4000.0])
        check(mixedReply["applied_fields"] as? [String] == ["light.exposure"],
              "mixed edit applies exposure while excluding locked legacy WB (got \(mixedReply["applied_fields"] ?? ""))")
        check(mixedReply["clamped_fields"] as? [String] == ["color.white_balance.temperature_kelvin"],
              "mixed edit puts locked legacy WB in clamped_fields (got \(mixedReply["clamped_fields"] ?? ""))")
        let mixedPreview = try await model.renderZeroWriteAgentPreview(
            changes: ["light.exposure": 0.1, "color.white_balance.temperature_kelvin": 4000.0],
            mode: "diff", units: "ui", maxEdge: 256, format: "png"
        )
        check(abs(mixedPreview.settings.temperature - model.settings.temperature) < 1e-3,
              "preview with locked legacy WB succeeds and matches apply")
        try await bench.release()

        // 4. RAW 照片行为保持原样（设色温切 .custom，设 camera 回到相机白平衡）。
        let rawSrc = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
            .appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
        let rawCopy = bench.root.appendingPathComponent("sample.dng")
        try FileManager.default.copyItem(at: rawSrc, to: rawCopy)
        await bench.open(rawCopy)
        let rawAsShot = model.settings.asShotWhiteBalance
        _ = try await bench.getState()
        _ = try await bench.edit(["color.white_balance.temperature_kelvin": 4000.0])
        await waitSettled("RAW 4000 K renders")
        check(model.settings.whiteBalanceMode == .custom && abs(model.settings.temperature - 4000.0) < 1e-3,
              "RAW assistant WB still switches to .custom / 4000 K")
        _ = try await bench.edit(["color.white_balance.mode": "camera"])
        check(model.settings.whiteBalanceMode == .camera, "RAW mode=camera restores .camera")
        if let rawAsShot {
            check(abs(model.settings.temperature - rawAsShot.temperature) < 1.0,
                  "RAW mode=camera restores camera temperature")
        }
        try await bench.release()
    }

    static func testAgentReplaceClearsActiveV6RecipeEffectsAndKeepsUserAnalog() throws {
        let film = Film(name: "PortraTest", url: URL(fileURLWithPath: "/x/LUTs/PortraTest.cube"))
        for recipeID in ["iwona_fairy_tale", "billy_dinh_cinema"] {
            guard let recipe = MasterRecipe.selectableRecipes.first(where: { $0.id == recipeID }) else {
                check(false, "missing selectable v6 recipe \(recipeID)")
                continue
            }
            var neutralSettings = Adjustments()
            check(neutralSettings.applyMasterRecipe(recipe, fromOriginal: false, isRaw: false),
                  "\(recipeID): apply v6 recipe")
            check(neutralSettings.hasActiveRecipeOverlay && neutralSettings.opticalDiffusionSettings.enabled,
                  "\(recipeID): v6 recipe enables opticalDiffusion")
            if recipeID == "iwona_fairy_tale" {
                check(neutralSettings.filmEmulsionSettings.enabled,
                      "\(recipeID): v6 recipe enables filmEmulsion")
            }

            var filmID = ""
            var leftOut: [String] = []
            _ = try AgentV25ParameterMapper.applyChanges(
                ["looks.reference": ["kind": "neutral"], "light.exposure": 0.25],
                to: &neutralSettings, filmID: &filmID, films: [film], mode: "replace",
                isRaster: false, leftOut: &leftOut
            )
            check(leftOut.isEmpty && neutralSettings.masterRecipeID == nil && !neutralSettings.hasActiveRecipeOverlay &&
                  filmID.isEmpty && abs(neutralSettings.exposure - 0.25) < 1e-6 &&
                  !neutralSettings.opticalDiffusionSettings.enabled && !neutralSettings.filmEmulsionSettings.enabled,
                  "\(recipeID) -> replace neutral clears recipe diffusion/emulsion and applies neutral")

            var filmSettings = Adjustments()
            check(filmSettings.applyMasterRecipe(recipe, fromOriginal: false, isRaw: false),
                  "\(recipeID): re-apply v6 recipe before film replace")
            var targetFilmID = ""
            var filmLeftOut: [String] = []
            _ = try AgentV25ParameterMapper.applyChanges(
                ["looks.reference": ["kind": "builtin", "id": "PortraTest.cube"]],
                to: &filmSettings, filmID: &targetFilmID, films: [film], mode: "replace",
                isRaster: false, leftOut: &filmLeftOut
            )
            check(filmLeftOut.isEmpty && filmSettings.masterRecipeID == nil && !filmSettings.hasActiveRecipeOverlay &&
                  targetFilmID == film.url.path &&
                  !filmSettings.opticalDiffusionSettings.enabled && !filmSettings.filmEmulsionSettings.enabled,
                  "\(recipeID) -> replace film look clears recipe diffusion/emulsion and activates film look")
        }

        // Without an active v6 recipe, user-configured optical diffusion and film emulsion are preserved across replace.
        var userSettings = Adjustments()
        userSettings.opticalDiffusion = OpticalDiffusionSettings(enabled: true, intensity: 0.65)
        userSettings.filmEmulsion = FilmEmulsionSettings(enabled: true, stock: "Portra 400", strength: 0.72)
        var userFilmID = ""
        var userLeftOut: [String] = []
        _ = try AgentV25ParameterMapper.applyChanges(
            ["light.exposure": 0.3],
            to: &userSettings, filmID: &userFilmID, films: [film], mode: "replace",
            isRaster: false, leftOut: &userLeftOut
        )
        check(userLeftOut.isEmpty && abs(userSettings.exposure - 0.3) < 1e-6 &&
              userSettings.opticalDiffusionSettings.enabled &&
              abs(userSettings.opticalDiffusionSettings.intensity - 0.65) < 1e-6 &&
              userSettings.filmEmulsionSettings.enabled &&
              userSettings.filmEmulsionSettings.stock == "Portra 400" &&
              abs(userSettings.filmEmulsionSettings.strength - 0.72) < 1e-6,
              "replace without active v6 recipe preserves user opticalDiffusion and filmEmulsion")
    }
}
