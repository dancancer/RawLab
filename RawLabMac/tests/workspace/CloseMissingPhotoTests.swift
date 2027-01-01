import RawLabKit
import AppKit
import ImageIO

private struct Failure: Error { let message: String }

private func check(_ value: @autoclosure () throws -> Bool, _ message: String) throws {
    if try !value() { throw Failure(message: message) }
}

private func writeTestPNG(to url: URL) throws {
    let width = 4, height = 4
    var bytes = [UInt8](repeating: 160, count: width * height * 3)
    bytes[0] = 220; bytes[1] = 100; bytes[2] = 60
    let image = CGImage(
        width: width,
        height: height,
        bitsPerComponent: 8,
        bitsPerPixel: 24,
        bytesPerRow: width * 3,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
        provider: CGDataProvider(data: Data(bytes) as CFData)!,
        decode: nil,
        shouldInterpolate: false,
        intent: .defaultIntent
    )!
    guard let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else {
        throw Failure(message: "无法创建测试 PNG")
    }
    CGImageDestinationAddImage(destination, image, nil)
    guard CGImageDestinationFinalize(destination) else {
        throw Failure(message: "无法写出测试 PNG")
    }
}

private func snapshotDirectory(_ directory: URL) throws -> [String: Data] {
    var result: [String: Data] = [:]
    guard FileManager.default.fileExists(atPath: directory.path) else { return result }
    let items = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: [.isRegularFileKey])
    for item in items where !item.lastPathComponent.hasSuffix("-shm") {
        if (try? item.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true {
            result[item.lastPathComponent] = try Data(contentsOf: item)
        }
    }
    return result
}

@MainActor
private func waitForRender(_ model: EditorModel, _ label: String, draft: Bool = false) throws {
    let deadline = Date().addingTimeInterval(30)
    while Date() < deadline && (model.busy || model.importing || model.result == nil || (draft && !model.geometryDraftPreviewReady)) {
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.02))
    }
    try check(!model.busy && !model.importing && model.result != nil && (!draft || model.geometryDraftPreviewReady),
              "\(label)：预览应渲染完成")
}

@MainActor
private func settle(_ seconds: TimeInterval = 0.05) {
    RunLoop.main.run(until: Date(timeIntervalSinceNow: seconds))
}

@main
struct CloseMissingPhotoTests {
    @MainActor
    static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)

        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-close-missing-\(UUID().uuidString)")
        do {
            try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: root) }

            let photosDir = root.appendingPathComponent("photos")
            try FileManager.default.createDirectory(at: photosDir, withIntermediateDirectories: true)
            let photoA = photosDir.appendingPathComponent("a.png")
            let photoB = photosDir.appendingPathComponent("b.png")
            let photoC = photosDir.appendingPathComponent("c.png")
            try writeTestPNG(to: photoA)
            try writeTestPNG(to: photoB)
            try writeTestPNG(to: photoC)

            let editDir = root.appendingPathComponent("edits")
            let model = EditorModel(
                lookDirectory: root.appendingPathComponent("looks"),
                editDirectory: editDir,
                batchDirectory: root.appendingPathComponent("batch"),
                presetDirectory: root.appendingPathComponent("presets")
            )

            // 1. 照片还在且正处于交互拖动中：关闭前应先结束交互并保存，不误弹确认框
            model.open(photoA)
            try waitForRender(model, "打开照片 A")
            var prompts: [(title: String, reason: String?)] = []
            var nextChoice = false
            model.confirmDiscardUnsavedChanges = { title, reason in
                prompts.append((title, reason))
                return nextChoice
            }
            model.setInteracting(true)
            model.settings.exposure = 0.75
            model.edited()
            try check(model.dirty && model.scheduler.interacting, "拖动滑杆期间应处于未保存的交互状态")
            try check(model.saveEditsOrConfirmClose(), "照片存在且正在交互时关闭应先结束交互并保存成功")
            try check(prompts.isEmpty && !model.dirty && !model.scheduler.interacting,
                      "照片存在且正在交互时关闭不应弹确认框并应结束交互")
            let persistedStore = try MacEditPersistence(directory: editDir)
            try check(persistedStore.state(for: photoA)?.settings.exposure == 0.75,
                      "照片存在且正在交互时关闭应把调整写入编辑库")

            // 1b. 保存基线调整后删除照片 A
            model.settings.exposure = 0.4
            model.edited()
            try check(model.saveEdits(), "基线调整应成功保存")
            let baselineSnapshot = try snapshotDirectory(editDir)
            try FileManager.default.removeItem(at: photoA)

            let window = NSWindow(
                contentRect: NSRect(x: -1000, y: -1000, width: 320, height: 200),
                styleMask: [.titled, .closable],
                backing: .buffered,
                defer: false
            )
            window.isReleasedWhenClosed = false
            let closeDelegate = MacGeometryWindowGuard.CloseDelegate(model: model)
            var willCloseCount = 0
            closeDelegate.onWillClose = { willCloseCount += 1 }
            window.delegate = closeDelegate
            defer { window.delegate = nil; window.close() }

            let appDelegate = RawLabMacDelegate()
            appDelegate.model = model

            // 2. 没有未保存调整时：删掉照片后直接关窗口和退出，不弹确认框
            try check(!model.dirty, "删除照片后尚无未保存调整")
            try check(closeDelegate.windowShouldClose(window), "无未保存调整时应直接允许关闭窗口")
            try check(prompts.isEmpty && willCloseCount == 1, "无未保存调整关窗不应弹确认框")
            try check(appDelegate.applicationShouldTerminate(app) == .terminateNow, "无未保存调整时应直接允许退出")
            try check(prompts.isEmpty, "无未保存调整退出不应弹确认框")
            try check(try snapshotDirectory(editDir) == baselineSnapshot, "无未保存调整时编辑库不应变动")

            // 3. 有未保存调整 + 照片已删除 -> 关窗口（先选取消，验证重入防连弹，再关一次选“不保存并关闭”）
            model.settings.exposure = 1.2
            model.edited()
            settle(0.1)
            try check(!model.saveEdits(), "照片被删除后保存应失败")
            try check(model.dirty && model.saveError != nil, "保存失败后应保留未保存状态与错误信息")

            var reentrantCloseAllowed: Bool?
            var reentrantQuitReply: NSApplication.TerminateReply?
            model.confirmDiscardUnsavedChanges = { title, reason in
                prompts.append((title, reason))
                // 确认框弹出期间重入关闭与退出都应被拒绝，不连弹两次
                reentrantCloseAllowed = closeDelegate.windowShouldClose(window)
                reentrantQuitReply = appDelegate.applicationShouldTerminate(app)
                return nextChoice
            }

            nextChoice = false
            try check(!closeDelegate.windowShouldClose(window), "选取消时窗口应保持打开")
            try check(prompts.count == 1, "关闭窗口保存失败应只弹一次确认框")
            try check(prompts[0].title == L10n.text("不保存并关闭"), "关闭确认框按钮文字应为“不保存并关闭”")
            try check(!(prompts[0].reason ?? "").isEmpty, "确认框应携带现有错误原因")
            try check(reentrantCloseAllowed == false && reentrantQuitReply == .terminateCancel,
                      "确认框显示期间重入关闭或退出应被拦截且不连弹")
            try check(model.dirty && model.settings.exposure == 1.2, "选取消后应保持当前未保存状态")
            try check(try snapshotDirectory(editDir) == baselineSnapshot, "选取消后编辑库不应被改动")

            // 再次关闭窗口并选择“不保存并关闭”
            nextChoice = true
            try check(closeDelegate.windowShouldClose(window), "再次关闭选“不保存并关闭”后应允许关闭窗口")
            try check(prompts.count == 2 && willCloseCount == 2, "再次关闭应再次弹框并触发关闭回调")
            try check(!model.dirty, "放弃保存后应清除未保存标记")
            try check(try snapshotDirectory(editDir) == baselineSnapshot, "选“不保存并关闭”不能改动编辑库里原有调整")

            // 放弃保存关窗后再退出，不再二次弹框也不写库
            try check(appDelegate.applicationShouldTerminate(app) == .terminateNow, "放弃保存关窗后再退出应直接退出")
            try check(prompts.count == 2, "放弃保存关窗后再退出不应连弹第二次框")
            try check(try snapshotDirectory(editDir) == baselineSnapshot, "后续退出不应写入编辑库")

            // 4. 有未保存调整 + 照片已删除 -> 退出程序（先选取消，再退一次选“不保存并关闭”）
            model.settings.exposure = 1.5
            model.edited()
            settle(0.1)
            try check(!model.saveEdits() && model.dirty, "再次编辑已删除照片应保存失败")

            prompts.removeAll()
            model.confirmDiscardUnsavedChanges = { title, reason in
                prompts.append((title, reason))
                return nextChoice
            }
            nextChoice = false
            try check(appDelegate.applicationShouldTerminate(app) == .terminateCancel, "退出时选取消应取消退出")
            try check(prompts.count == 1 && prompts[0].title == L10n.text("不保存并关闭"), "退出确认框应使用“不保存并关闭”")
            try check(model.dirty, "退出选取消后应保留未保存状态")

            nextChoice = true
            try check(appDelegate.applicationShouldTerminate(app) == .terminateNow, "再次退出选“不保存并关闭”应继续退出")
            try check(prompts.count == 2 && !model.dirty, "再次退出应弹一次框并清除未保存标记")
            try check(try snapshotDirectory(editDir) == baselineSnapshot, "退出选“不保存并关闭”不得改动编辑库")

            // 5. 切换照片时保存失败：弹出同一个框，按钮为“不保存并继续”
            model.open(photoC)
            try waitForRender(model, "打开照片 C")
            model.settings.exposure = 0.5
            model.edited()
            try check(model.saveEdits(), "照片 C 基线应保存成功")
            let photoCSnapshot = try snapshotDirectory(editDir)
            try FileManager.default.removeItem(at: photoC)

            model.settings.exposure = 1.4
            model.edited()
            settle(0.1)
            try check(!model.saveEdits() && model.dirty, "照片 C 删除后保存应失败")

            prompts.removeAll()
            nextChoice = false
            model.open(photoB)
            try check(prompts.count == 1 && prompts[0].title == L10n.text("不保存并继续"), "切换照片确认框应使用“不保存并继续”")
            try check(!(prompts[0].reason ?? "").isEmpty, "切换照片确认框应携带现有错误原因")
            try check(model.file == photoC && model.dirty, "切换照片选取消后应留在原照片")
            try check(try snapshotDirectory(editDir) == photoCSnapshot, "切换照片选取消后编辑库不变")

            nextChoice = true
            model.open(photoB)
            try waitForRender(model, "切换到照片 B")
            try check(prompts.count == 2 && model.file == photoB && model.saveError == nil && !model.dirty,
                      "选“不保存并继续”后应切到新照片并清理旧保存错误")
            try check(try snapshotDirectory(editDir) == photoCSnapshot, "切换照片选“不保存并继续”不得改动编辑库里原有调整")

            // 6. 与裁切草稿共存：先走裁切草稿确认，不和保存失败框叠在一起
            try check(model.beginGeometryDraft(tab: .crop), "进入照片 B 裁切草稿")
            try waitForRender(model, "照片 B 裁切草稿预览", draft: true)
            model.updateGeometryDraft { $0.cropX = 0.05; $0.cropWidth = 0.9 }
            try FileManager.default.removeItem(at: photoB)
            prompts.removeAll()
            try check(!closeDelegate.windowShouldClose(window), "有未提交裁切草稿时关闭窗口应先等待裁切草稿确认")
            try check(model.geometryDraftDeparturePending && prompts.isEmpty, "裁切草稿确认期间不应叠弹保存失败确认框")
            model.resolveGeometryDraftDeparture(.discard)
            settle(0.1)
            try check(!model.geometryDraftDeparturePending && model.geometryDraft == nil && prompts.isEmpty,
                      "放弃裁切草稿且之前无未保存修改时不应误弹保存失败确认框")

            print("PASS: CloseMissingPhotoTests (all scenarios verified)")
        } catch {
            fputs("FAIL: \(error)\n", stderr)
            exit(1)
        }
    }
}
