import AppKit
import SwiftUI

/// Keep the editor's native close action inside the same draft transaction.
struct MacGeometryWindowGuard: NSViewRepresentable {
    let model: EditorModel
    var onWillClose: (() -> Void)? = nil
    var onWindowChange: ((NSWindow?) -> Void)? = nil

    func makeNSView(context: Context) -> GuardView {
        let view = GuardView(model: model)
        view.onWillClose = onWillClose
        view.proxy.onWillClose = onWillClose
        view.onWindowChange = onWindowChange
        return view
    }
    func updateNSView(_ view: GuardView, context: Context) {
        view.proxy.model = model
        view.onWillClose = onWillClose
        view.proxy.onWillClose = onWillClose
        view.onWindowChange = onWindowChange
        view.notifyWindowIfAttached()
    }
    static func dismantleNSView(_ view: GuardView, coordinator: ()) { view.restoreDelegate() }

    final class GuardView: NSView {
        let proxy: CloseDelegate
        var onWillClose: (() -> Void)? {
            didSet { proxy.onWillClose = onWillClose }
        }
        var onWindowChange: ((NSWindow?) -> Void)?
        private weak var guardedWindow: NSWindow?

        init(model: EditorModel) {
            proxy = CloseDelegate(model: model)
            super.init(frame: .zero)
        }
        required init?(coder: NSCoder) { fatalError("init(coder:) is not supported") }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            let nextWindow = window
            restoreDelegate(notifyNil: nextWindow == nil)
            guard let nextWindow else { return }
            guardedWindow = nextWindow
            proxy.previous = nextWindow.delegate
            nextWindow.delegate = proxy
            onWindowChange?(nextWindow)
        }

        func notifyWindowIfAttached() {
            if let window = guardedWindow {
                onWindowChange?(window)
            }
        }

        func restoreDelegate(notifyNil: Bool = true) {
            if let window = guardedWindow {
                if window.delegate === proxy { window.delegate = proxy.previous }
                guardedWindow = nil
                if notifyNil { onWindowChange?(nil) }
            }
        }
    }

    final class CloseDelegate: NSObject, NSWindowDelegate {
        weak var model: EditorModel?
        weak var previous: NSWindowDelegate?
        var onWillClose: (() -> Void)?
        private weak var closeAfterSheet: NSWindow?
        init(model: EditorModel) { self.model = model }

        func windowShouldClose(_ sender: NSWindow) -> Bool {
            guard let model else { return previous?.windowShouldClose?(sender) ?? true }
            ParameterValueField.cancelPendingInputs()
            if model.geometryDraftHasChanges {
                model.requestLeavingGeometryDraft { [weak self, weak sender] in
                    guard let self, let sender else { return }
                    // SwiftUI 尚未移除确认表单时，AppKit 会忽略关闭操作。
                    if sender.attachedSheet != nil { self.closeAfterSheet = sender }
                    else { sender.performClose(nil) }
                }
                return false
            }
            guard model.saveEdits() else { return false }
            model.cancelGeometryDraft()
            let shouldClose = previous?.windowShouldClose?(sender) ?? true
            if shouldClose {
                onWillClose?()
            }
            return shouldClose
        }

        func windowDidEndSheet(_ notification: Notification) {
            previous?.windowDidEndSheet?(notification)
            guard let window = notification.object as? NSWindow, closeAfterSheet === window else { return }
            closeAfterSheet = nil
            DispatchQueue.main.async { [weak self, weak window] in
                guard let self, let window, window.delegate === self, window.attachedSheet == nil,
                      self.model?.geometryDraftDeparturePending != true else { return }
                window.performClose(nil)
            }
        }

        override func responds(to selector: Selector!) -> Bool {
            super.responds(to: selector) || previous?.responds(to: selector) == true
        }
        override func forwardingTarget(for selector: Selector!) -> Any? {
            previous?.responds(to: selector) == true ? previous : super.forwardingTarget(for: selector)
        }
    }
}

@MainActor final class RawLabMacDelegate: NSObject, NSApplicationDelegate {
    // 退出时最多等统计 SDK 收尾这么久（秒）
    static let usageShutdownLimit: TimeInterval = 3
    weak var model: EditorModel?
    weak var updates: DesktopUpdateController?
    private var updateQuitPending = false
    private var pendingOpenRequests: [[URL]] = []
    private var openingPhotos = false
    private var editorWindowRequested = false
    // 在 Scene 构建时绑定，文档冷启动不必先有窗口内容才能请求首窗。
    var openEditorWindow: (() -> Void)? {
        didSet {
            if !pendingOpenRequests.isEmpty, openPhotos == nil { requestEditorWindow() }
        }
    }
    // 用户选择留在当前照片也算已处理；只有暂时阻塞或保存失败才保留请求。
    var openPhotos: (([URL], @escaping (Bool) -> Void) -> Void)? {
        didSet { editorWindowRequested = false; retryOpenPhotos() }
    }

    private func requestEditorWindow() {
        guard !editorWindowRequested, let openEditorWindow else { return }
        editorWindowRequested = true
        DispatchQueue.main.async { openEditorWindow() }
    }

    func retryOpenPhotos() {
        guard !openingPhotos, let openPhotos, let urls = pendingOpenRequests.first else { return }
        openingPhotos = true
        var replied = false
        openPhotos(urls) { [weak self] consumed in
            guard let self, !replied else { return }
            replied = true
            self.openingPhotos = false
            if consumed {
                self.pendingOpenRequests.removeFirst()
                DispatchQueue.main.async { [weak self] in self?.retryOpenPhotos() }
            }
        }
    }

    func application(_ application: NSApplication, open urls: [URL]) {
        // 冷启动的文件事件可能早于更新检查和编辑器初始化，保留每次请求的多选边界。
        guard !urls.isEmpty else { return }
        pendingOpenRequests.append(urls)
        if openPhotos != nil { editorWindowRequested = false }
        requestEditorWindow()
        retryOpenPhotos()
        application.activate(ignoringOtherApps: true)
    }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard !updateQuitPending else { return .terminateCancel }
        guard let updates else { return continueTermination(sender) }
        updateQuitPending = true
        DispatchQueue.main.async { [weak self, weak sender] in
            guard let self, let sender else { return }
            updates.prepareForQuit { [weak self, weak sender] allow in
                guard let self, let sender else { return }
                self.updateQuitPending = false
                guard allow else { sender.reply(toApplicationShouldTerminate: false); return }
                let reply = self.continueTermination(sender)
                if reply != .terminateLater { sender.reply(toApplicationShouldTerminate: reply == .terminateNow) }
            }
        }
        return .terminateLater
    }

    private func continueTermination(_ sender: NSApplication) -> NSApplication.TerminateReply {
        ParameterValueField.cancelPendingInputs()
        guard let model else {
            return finishTermination(sender)
        }
        guard !model.geometryDraftHasChanges else {
            guard !model.geometryDraftDeparturePending else { return .terminateCancel }
            model.requestLeavingGeometryDraft({ [weak self, weak sender] in
                guard let self, let sender else { return }
                let reply = self.finishTermination(sender)
                if reply != .terminateLater {
                    sender.reply(toApplicationShouldTerminate: reply == .terminateNow)
                }
            }, onStay: { [weak sender] in
                sender?.reply(toApplicationShouldTerminate: false)
            })
            return .terminateLater
        }
        guard model.saveEdits() else { return .terminateCancel }
        return finishTermination(sender)
    }

    private func finishTermination(_ sender: NSApplication, allow: Bool = true) -> NSApplication.TerminateReply {
        guard allow else {
            sender.reply(toApplicationShouldTerminate: false)
            return .terminateLater
        }
#if RAWLAB_RUM
        var replied = false
        let reply: () -> Void = { [weak sender] in
            guard !replied else { return }
            replied = true
            sender?.reply(toApplicationShouldTerminate: true)
        }
        UsageRUM.shutdown { DispatchQueue.main.async(execute: reply) }
        // 网络失联不允许统计服务阻塞退出；超时视为异常终止，未发出的统计丢弃。
        DispatchQueue.main.asyncAfter(deadline: .now() + Self.usageShutdownLimit, execute: reply)
        return .terminateLater
#else
        return .terminateNow
#endif
    }
}
