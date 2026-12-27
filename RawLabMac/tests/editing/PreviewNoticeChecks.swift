import RawLabKit
import AppKit

/// “预览未更新”只在画面真的停住时出现，显影途中不出现。
enum PreviewNoticeChecks {
    /// 只有精确画面做统计，在统计处拦住，就能稳定停在“粗略画面已显示、精确画面未完成”。
    private final class Gate: @unchecked Sendable {
        private let condition = NSCondition()
        private var closed = false
        func set(closed value: Bool) {
            condition.lock(); closed = value; condition.broadcast(); condition.unlock()
        }
        func pass() {
            condition.lock()
            while closed { condition.wait() }
            condition.unlock()
        }
    }

    private static func check(_ value: Bool, _ message: String) throws {
        guard value else {
            throw NSError(domain: "PreviewNoticeChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
        }
    }

    private static func turn() { RunLoop.main.run(until: Date().addingTimeInterval(0.005)) }

    /// 等到条件成立；途中任何一刻出现提示都算错。
    private static func wait(_ model: EditorModel, _ label: String, until done: () -> Bool) throws {
        let deadline = Date().addingTimeInterval(120)
        while !done() {
            try check(Date() < deadline, "\(label): timed out")
            try check(!model.showsPreviewNotUpdated, "\(label): the notice must stay hidden while the photo is developing")
            turn()
        }
    }

    static func run(root: URL, raw: URL) throws {
        let folder = root.appendingPathComponent("preview-notice")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let photos = try (0..<10).map { index -> URL in
            let url = folder.appendingPathComponent("\(index).dng")
            try FileManager.default.copyItem(at: raw, to: url)
            return url
        }
        let gate = Gate()
        defer { gate.set(closed: false) }
        let model = EditorModel(lookDirectory: folder.appendingPathComponent("looks"),
                                editDirectory: folder.appendingPathComponent("edits"),
                                batchDirectory: folder.appendingPathComponent("batch"))
        model.films = []
        model.engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF, statisticsProvider: { buffer in
            gate.pass()
            return PreviewStatistics.analyze(&buffer)
        })
        model.updatePreviewLongEdge(256)

        func openToRoughPicture(_ url: URL) throws {
            gate.set(closed: true)
            model.open(url)
            try wait(model, "rough picture") { model.result != nil && model.previewOutdated }
            try check(model.busy && model.previewUpdating && !model.showsPreviewNotUpdated,
                      "a rough picture is still developing, not a failed preview")
        }
        func settle(_ label: String) throws {
            gate.set(closed: false)
            try wait(model, label) { !model.busy }
            try check(!model.previewOutdated && !model.previewUpdating && !model.showsPreviewNotUpdated && model.error == nil,
                      "\(label): the finished picture is current")
        }

        // 粗略画面期间点到重试，不能另起一次显影。
        try openToRoughPicture(photos[0])
        let running = model.scheduler.latest?.id
        model.retryPreview()
        try check(model.scheduler.latest?.id == running && !model.scheduler.hasPending,
                  "retry must not restart a development that is already running")
        try settle("cold RAW")

        // 没显影完就换到下一张。
        try openToRoughPicture(photos[1])
        model.open(photos[2])
        try check(model.busy && !model.showsPreviewNotUpdated, "leaving an unfinished photo is not a failure")
        try settle("photo left unfinished")

        // 显影途中改参数，旧请求被取代。
        try openToRoughPicture(photos[3])
        model.settings.exposure += 0.2
        try check(model.previewOutdated && !model.showsPreviewNotUpdated, "a replaced request is not a failure")
        try settle("replaced request")

        for photo in photos { model.open(photo); turn() }
        try settle("quick switching")
        try check(model.file == photos.last, "quick switching ends on the last photo")

        // 真的失败：提示出现；拖动滑块时不闪；还没修好时松手后仍然出现。
        let current = photos[9], moved = folder.appendingPathComponent("moved.dng")
        try FileManager.default.moveItem(at: current, to: moved)
        model.settings.exposure += 0.2
        try wait(model, "real failure") { !model.busy }
        try check(model.error != nil && model.showsPreviewNotUpdated, "a real failure shows the notice")
        model.setInteracting(true)
        for _ in 0..<10 {
            model.settings.exposure += 0.02
            for _ in 0..<4 {
                turn()
                try check(!model.showsPreviewNotUpdated, "the notice must not flicker while a slider moves")
            }
        }
        model.setInteracting(false)
        try wait(model, "slider released") { !model.busy }
        try check(model.showsPreviewNotUpdated, "a repeated failure shows the notice again")
        model.importing = true
        try check(model.previewUpdating && !model.showsPreviewNotUpdated, "opening the next photo hides the old failure")
        model.importing = false
        try FileManager.default.moveItem(at: moved, to: current)
        model.retryPreview()
        try check(model.busy && !model.showsPreviewNotUpdated, "retry starts developing and hides the notice")
        try settle("retry")

        // AI 降噪：运行时不算失败；失败、模型没就绪、取消后要等用户，提示保留；画布上的“重试”和面板走同一条路。
        let savedAvailableProvider = RenderEngine.aiAvailableProvider
        let savedHardwareProvider = RenderEngine.aiHardwareAvailableProvider
        let savedModelOverride = RenderEngine.aiModelOverrideDirectory
        let syntheticModel = folder.appendingPathComponent("synthetic-ai-model", isDirectory: true)
        try FileManager.default.createDirectory(at: syntheticModel, withIntermediateDirectories: true)
        RenderEngine.aiAvailableProvider = { true }
        RenderEngine.aiHardwareAvailableProvider = { true }
        RenderEngine.aiModelOverrideDirectory = syntheticModel
        defer {
            RenderEngine.aiAvailableProvider = savedAvailableProvider
            RenderEngine.aiHardwareAvailableProvider = savedHardwareProvider
            RenderEngine.aiModelOverrideDirectory = savedModelOverride
        }
        try check(model.canStartAI, "synthetic AI setup enables manual AI retry")
        for failure in [RenderError.aiFailed("broken"), .aiNotReady("missing"), .aiCancelled] {
            let aiGate = Gate()
            aiGate.set(closed: true)
            defer { aiGate.set(closed: false) }
            model.prepareAIOperation = { _, _, _ in aiGate.pass(); throw failure }
            model.updatingMetadata = true
            model.settings.activeAIDenoise = true
            model.updatingMetadata = false
            model.requestAIDenoise()
            try check(model.aiState.isRunning && model.previewOutdated && !model.showsPreviewNotUpdated,
                      "running AI denoise is not a failed preview")
            if failure.isAICancelled { model.cancelAIDenoise() }
            aiGate.set(closed: false)
            try wait(model, "AI denoise") { !model.previewUpdating }
            try check(model.showsPreviewNotUpdated, "AI denoise that waits for the user keeps the notice")

            var retried = false
            RenderEngine.aiHardwareAvailableProvider = { false }
            model.prepareAIOperation = { _, _, _ in DispatchQueue.main.async { retried = true } }
            model.retryPreview()
            try check(!model.canRetryPreview, "a retry that cannot start AI denoise is not offered")
            try check(!model.canStartAI && !retried && !model.aiState.isRunning && model.showsPreviewNotUpdated,
                      "notice retry respects canStartAI just like the AI panel button")

            RenderEngine.aiHardwareAvailableProvider = { true }
            try check(model.canRetryPreview, "retry is offered again once AI denoise can start")
            let retryGate = Gate()
            retryGate.set(closed: true)
            defer { retryGate.set(closed: false) }
            model.prepareAIOperation = { _, _, _ in
                DispatchQueue.main.async { retried = true }
                retryGate.pass()
                throw RenderError.aiCancelled
            }
            model.retryPreview()
            try check(model.aiState.isRunning && !model.showsPreviewNotUpdated,
                      "notice retry restarts AI denoise through requestAIDenoise")
            try wait(model, "AI retry started") { retried }
            model.cancelAIDenoise()
            retryGate.set(closed: false)
            try wait(model, "AI retry cancelled") { !model.previewUpdating }
            try check(model.showsPreviewNotUpdated, "cancelled manual retry returns to waiting notice")

            model.setAIEnabled(false)
            try settle("AI denoise off")
        }

        // 缺外观由横幅说明，不重复提示；同时出错时才提示。
        model.selectedFilmID = folder.appendingPathComponent("missing.cube").path
        try wait(model, "missing look") { !model.busy }
        try check(model.previewOutdated && model.lookDegradationNotice != nil && !model.showsPreviewNotUpdated,
                  "a missing look keeps its own banner")
        model.error = "failed"
        try check(model.showsPreviewNotUpdated, "a missing look plus a real failure shows the notice")
        print("PASS: the preview notice appears only after a real failure")
    }
}
