import AppKit
import RawLabKit
import RawLabNative
import SwiftUI

/// 整个编辑界面放在屏幕外的窗口里，应用不到前台也要按「窗口在用」来分派按键。
final class PanCheckApplication: NSApplication {
    var front: NSWindow?
    override var keyWindow: NSWindow? { front ?? super.keyWindow }
    override var isActive: Bool { front != nil || super.isActive }
}

private final class PanCheckWindow: NSWindow {
    var pointer = CGPoint(x: -1, y: -1)
    override var isKeyWindow: Bool { true }
    override var canBecomeKey: Bool { true }
    override var mouseLocationOutsideOfEventStream: NSPoint { pointer }
    // 系统不给后台窗口送按键。
    override func sendEvent(_ event: NSEvent) {
        switch event.type {
        case .keyDown: firstResponder?.keyDown(with: event)
        case .keyUp: firstResponder?.keyUp(with: event)
        default: super.sendEvent(event)
        }
    }
}

private final class CenterObjectCore: ObjectMaskCore, @unchecked Sendable {
    var installed = true
    func modelDirectory() throws -> URL {
        guard installed else { throw ObjectMaskFailure.modelMissing }
        return URL(fileURLWithPath: "/model")
    }
    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {}
    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? { try object(fine: false) }
    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try object(fine: true)
    }
    private func object(fine: Bool) throws -> ObjectSelection {
        var pixels = [UInt8](repeating: 0, count: 240 * 160)
        for y in 60..<100 { for x in 90..<150 { pixels[y * 240 + x] = 255 } }
        let data = try SubjectMaskDetector.encode(pixels, width: 240, height: 160)!
        return ObjectSelection(raster: LocalMaskRaster(width: 240, height: 160, data: data, source: "fake/object/1")!,
                               coverage: Data(pixels), hasFineEdge: fine)
    }
    func idle() {}
    func close() {}
}

/// 「选择物体」打开着、照片放大到三倍时怎样移动照片，以及第一次看到的提示。用正式的编辑界面，事件只在进程里送。
@MainActor struct ObjectSelectPanChecks {
    private let app: PanCheckApplication
    private let window: PanCheckWindow
    private let host: NSHostingView<EditorView>
    private let model: EditorModel
    private let core = CenterObjectCore()
    private let output: URL
    private static let suite = "dev.rawlab.object-pan-checks.\(getpid())"
    private let defaults = UserDefaults(suiteName: Self.suite)!

    static func run(output: URL) throws {
        // 要在别处第一次用到 NSApp 之前。
        guard let app = PanCheckApplication.shared as? PanCheckApplication else { throw failure("NSApp was made too early") }
        app.setActivationPolicy(.prohibited)
        app.finishLaunching()
        let checks = try ObjectSelectPanChecks(app: app, output: output)
        defer { checks.finish() }
        try checks.panning()
        try checks.tip()
    }

    private init(app: PanCheckApplication, output: URL) throws {
        self.app = app
        self.output = output
        let root = output.appendingPathComponent("object-pan-\(UUID().uuidString)", isDirectory: true)
        let photo = try MacUITestRobot.makeRasterFixtures(in: root).jpg
        model = MacUITestRobot.isolatedModel(root: root)
        model.objectSelect = Self.newTool(core, defaults)
        host = NSHostingView(rootView: EditorView(model: model))
        host.frame = NSRect(x: 0, y: 0, width: 1320, height: 860)
        host.appearance = NSAppearance(named: .darkAqua)
        window = PanCheckWindow(contentRect: host.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = host
        app.front = window
        app.setValue(true, forKey: "accessibilityEnhancedUserInterface")  // 没有读屏软件时 SwiftUI 不建无障碍树
        window.setFrameOrigin(NSPoint(x: -9000, y: -9000))
        window.orderBack(nil)
        model.open(photo)
        try wait("photo") { model.result != nil && !model.busy }
        model.selectLocalEditMode(.localMasks, restoreExpansion: false, keepCategoryOpen: true)
        pump(0.8)
    }

    private static func newTool(_ core: CenterObjectCore, _ defaults: UserDefaults) -> ObjectSelectTool {
        ObjectSelectTool(package: { nil }, core: { _ in core }, defaults: defaults)
    }

    private func finish() {
        app.front = nil
        window.contentView = nil
        window.close()
        defaults.removePersistentDomain(forName: Self.suite)
    }

    // MARK: 移动照片

    private func panning() throws {
        while photoRect.width < 3 * 772 { scroll(lines: 1) }
        try check(!model.objectSelect.state.isOpen, "the photo is zoomed before the tool opens")

        // 打开前光标在数值框里。
        if let field = MacUITestRobot.fields(host).first { window.makeFirstResponder(field) }
        try press("localMasks.selectObject")
        try wait("tool") { model.objectSelect.hint == .draw }
        try spaceDrag("right after the button that opens the tool")
        try press("localMasks.overlayToggle")
        try spaceDrag("after the switch of the panel")
        click(at: middle)
        try wait("selection") { model.objectSelect.state.selection != nil }
        try spaceDrag("after a click on the photo")
        try press("localMasks.selectObject.stepBack")
        try spaceDrag("after a button of the tool")

        // 「键盘导航」打开时，焦点可以真的在按钮上。
        var presses = 0
        let button = PanCheckButton { presses += 1 }
        button.frame = NSRect(x: 4, y: 4, width: 30, height: 20)
        host.addSubview(button)
        defer { button.removeFromSuperview() }
        window.makeFirstResponder(button)
        try spaceDrag("with the keyboard focus on a button")
        try check(presses == 0, "and the button is not pressed")
        window.makeFirstResponder(button)
        window.pointer = CGPoint(x: button.frame.midX, y: button.frame.midY)
        key(.keyDown); key(.keyUp)
        try check(presses == 1, "away from the photo the space bar presses the focused button")
        window.pointer = middle
        window.makeFirstResponder(button)
        key(.keyDown, repeated: true)
        key(.keyUp)
        try check(presses == 2, "a key that is held since before the pointer came over the photo stays with the button")

        let start = photoRect, prompt = model.objectSelect.state.prompt
        scroll(x: 20, y: -30)
        try check(moved(from: start, by: CGSize(width: 20, height: -30)), "two fingers on the trackpad move the photo")
        middleDrag(from: middle, by: CGSize(width: -50, height: 35))
        try check(moved(from: start, by: CGSize(width: -30, height: 5)), "the middle mouse button moves the photo")
        try check(model.objectSelect.state.prompt == prompt && model.objectSelect.drag == nil, "and draws and clicks nothing")
        let still = photoRect
        middleDrag(from: middle, by: .zero) { key(.keyDown); key(.keyUp) }
        try check(photoRect == still, "tapping the space bar while the middle button is held does not change the zoom")

        // 移动以后，点、框和已有的点都还在照片的原处。
        let spot = CGPoint(x: middle.x + 40, y: middle.y + 25)
        let expected = onPhoto(spot)
        click(at: spot)
        try check(model.objectSelect.state.prompt.points.last.map { hypot($0.x - expected.x, $0.y - expected.y) < 0.002 } == true,
                  "the next click lands where the pointer is")
        middleDrag(from: middle, by: CGSize(width: 60, height: -20))
        click(at: CGPoint(x: spot.x + 60, y: spot.y + 20))
        try check(model.objectSelect.state.prompt.points.isEmpty, "a click on the mark of the moved point takes it away again")
        let corner = CGPoint(x: middle.x - 60, y: middle.y + 60), first = onPhoto(corner), last = onPhoto(CGPoint(x: corner.x + 150, y: corner.y - 120))
        leftDrag(from: corner, by: CGSize(width: 150, height: 120))
        try check(model.objectSelect.state.prompt.box.map {
            abs($0.minX - first.x) < 0.002 && abs($0.minY - first.y) < 0.002 && abs($0.maxX - last.x) < 0.002 && abs($0.maxY - last.y) < 0.002
        } == true, "the next box is where it was drawn")
        try press("localMasks.selectObject.cancel")
        try check(!model.objectSelect.state.isOpen, "Cancel closes the tool")
    }

    // MARK: 提示

    private func tip() throws {
        let card = "localMasks.selectObject.panTip", closeButton = card + ".close", neverButton = card + ".never"
        model.objectSelect = Self.newTool(core, defaults)
        core.installed = false
        try press("localMasks.selectObject")
        try wait("missing model") { model.objectSelect.hint == .modelMissing }
        try check(frame(card) == nil, "no tip while the model is missing")
        core.installed = true
        model.changeObjectSelect { $0.modelInstalled() }
        try wait("model") { model.objectSelect.hint == .draw }
        pump(0.3)
        guard let shown = frame(card) else { throw Self.failure("no tip on opening the tool") }
        let photo = canvasFrame
        try check(photo.contains(shown) && photo.maxY - shown.maxY < 30 && abs(shown.midX - photo.midX) < 2, "the tip is at the top edge of the canvas")
        let names = [card + ".text", neverButton, closeButton].map(label)
        try check(names == ["放大后想移动照片：按住空格键或鼠标中键拖动，触控板用双指滑动。", "不再提醒", "关闭提示"].map { L10n.text($0) },
                  "text and both buttons have names for screen readers (\(names))")
        try MacUITestRobot.png(host).write(to: output.appendingPathComponent("object-pan-tip.png"))
        try check(!(host.hitTest(CGPoint(x: shown.minX + 60, y: shown.midY)) is MacPhotoCanvasResponder), "the card itself takes its clicks")
        for beside in [CGPoint(x: shown.minX - 6, y: shown.midY), CGPoint(x: shown.maxX + 6, y: shown.midY), CGPoint(x: shown.midX, y: shown.minY - 4)] {
            try check(host.hitTest(beside) is MacPhotoCanvasResponder, "a click beside the card reaches the photo")
        }
        click(at: CGPoint(x: shown.midX, y: shown.minY - 8))
        try wait("selection") { model.objectSelect.state.selection != nil }
        try check(frame(card) != nil, "the tip stays while the user works")

        window.makeFirstResponder(host.hitTest(middle))
        let focused = window.firstResponder
        try press(closeButton)
        try check(frame(card) == nil && window.firstResponder === focused, "Close hides the tip and takes no keyboard focus")
        click(at: middle)
        pump(0.3)
        try check(frame(card) == nil && model.objectSelect.state.isOpen, "it does not come back while the tool stays open")

        try press("localMasks.selectObject.cancel")
        try press("localMasks.selectObject")
        try check(frame(card) != nil, "it is there again the next time")
        model.inspection.selectOverlay(.sketchLuminance)
        pump(0.3)
        guard let chip = frame("inspection.overlay.chip"), let below = frame(card) else { throw Self.failure("no overlay chip") }
        try check(below.maxY < chip.minY, "the tip stands clear of the observation layer's notice")
        model.inspection.selectOverlay(.none)
        pump(0.3)
        // 照片信息也在上边。
        key(.keyDown, code: 34, characters: "i")
        try wait("photo information") { frame(card).map { $0.maxY < shown.maxY - 20 } == true }
        try MacUITestRobot.png(host).write(to: output.appendingPathComponent("object-pan-tip-information.png"))
        key(.keyDown, code: 53, characters: "\u{1b}")
        try check(!model.objectSelect.state.isOpen && frame(card) == nil, "Escape takes the tip away with the tool")

        try press("localMasks.selectObject")
        try press(neverButton)
        try check(frame(card) == nil && model.objectSelect.state.isOpen, "Don't Show Again hides the tip and leaves the tool open")
        try press("localMasks.selectObject.cancel")
        try press("localMasks.selectObject")
        try check(model.objectSelect.state.isOpen && frame(card) == nil, "and the next time there is none")
        try press("localMasks.selectObject.cancel")
        model.objectSelect = Self.newTool(core, defaults)
        try press("localMasks.selectObject")
        try check(model.objectSelect.state.isOpen && frame(card) == nil, "nor after a restart")
        try press("localMasks.selectObject.cancel")
    }

    // MARK: 工具

    private static func failure(_ text: String) -> NSError { NSError(domain: "ObjectSelectPan", code: 1, userInfo: [NSLocalizedDescriptionKey: text]) }
    private func check(_ condition: Bool, _ text: String) throws {
        guard condition else { throw Self.failure(text) }
        print("PASS: \(text)")
    }
    private func pump(_ seconds: Double) {
        let end = Date().addingTimeInterval(seconds)
        repeat {
            if let event = app.nextEvent(matching: .any, until: Date().addingTimeInterval(0.01), inMode: .default, dequeue: true) { app.sendEvent(event) }
        } while Date() < end
    }
    private func wait(_ text: String, _ condition: () -> Bool) throws {
        let end = Date().addingTimeInterval(30)
        while !condition() {
            guard Date() < end else { throw Self.failure("timeout: \(text)") }
            pump(0.03)
        }
    }

    private var canvas: NSView {
        func find(_ view: NSView) -> NSView? { view is MacPhotoCanvasResponder ? view : view.subviews.lazy.compactMap(find).first }
        return find(host)!
    }
    private var canvasFrame: CGRect { canvas.convert(canvas.bounds, to: nil) }
    private var photoRect: CGRect { (canvas as! MacPhotoCanvasResponder).photoRect }
    /// 画布中间，窗口坐标。
    private var middle: CGPoint { CGPoint(x: canvasFrame.midX, y: canvasFrame.midY) }
    private func onPhoto(_ point: CGPoint) -> CGPoint {
        let inside = canvas.convert(point, from: nil), rect = photoRect
        return CGPoint(x: (inside.x - rect.minX) / rect.width, y: (inside.y - rect.minY) / rect.height)
    }
    private func moved(from start: CGRect, by offset: CGSize) -> Bool {
        abs(photoRect.minX - start.minX - offset.width) < 0.5 && abs(photoRect.minY - start.minY - offset.height) < 0.5 && photoRect.width == start.width
    }

    private func element(_ identifier: String) -> AnyObject? {
        func find(_ element: AnyObject, _ depth: Int) -> AnyObject? {
            if element.accessibilityIdentifier?() == identifier { return element }
            guard depth < 60 else { return nil }
            return ((element.accessibilityChildren?() ?? nil) ?? []).lazy.compactMap { find($0 as AnyObject, depth + 1) }.first
        }
        return find(host, 0)
    }
    private func frame(_ identifier: String) -> CGRect? {
        element(identifier)?.accessibilityFrame?().offsetBy(dx: -window.frame.minX, dy: -window.frame.minY)
    }
    private func label(_ identifier: String) -> String? {
        guard let found = element(identifier) else { return nil }
        if let text = found.accessibilityLabel?(), !text.isEmpty { return text }
        return ["accessibilityTitle", "accessibilityValue"].lazy.map(NSSelectorFromString).filter(found.responds)
            .compactMap { found.perform($0)?.takeUnretainedValue() as? String }.first { !$0.isEmpty }
    }

    private func press(_ identifier: String) throws {
        guard let frame = frame(identifier) else { throw Self.failure("no element \(identifier)") }
        let at = CGPoint(x: frame.midX, y: frame.midY)
        window.pointer = at
        for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] { app.postEvent(mouse(type, at), atStart: false) }
        pump(0.35)
    }
    private func mouse(_ type: NSEvent.EventType, _ at: CGPoint) -> NSEvent {
        NSEvent.mouseEvent(with: type, location: at, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                           windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1)!
    }
    /// 不在前台的窗口会吞掉照片上的第一下，所以直接送给指针下面的视图。
    private func leftDrag(from start: CGPoint, by offset: CGSize) {
        guard let target = host.hitTest(start) else { return }
        window.pointer = start
        target.mouseDown(with: mouse(.leftMouseDown, start)); pump(0.03)
        for step in steps(start, offset) { target.mouseDragged(with: mouse(.leftMouseDragged, step)); pump(0.03) }
        target.mouseUp(with: mouse(.leftMouseUp, steps(start, offset).last!)); pump(0.1)
    }
    private func click(at point: CGPoint) { leftDrag(from: point, by: .zero) }
    private func middleDrag(from start: CGPoint, by offset: CGSize, whenPressed: () -> Void = {}) {
        guard let target = host.hitTest(start) else { return }
        window.pointer = start
        target.otherMouseDown(with: mouse(.otherMouseDown, start).withMiddleButton()); pump(0.03)
        whenPressed()
        for step in steps(start, offset) { target.otherMouseDragged(with: mouse(.otherMouseDragged, step).withMiddleButton()); pump(0.03) }
        target.otherMouseUp(with: mouse(.otherMouseUp, steps(start, offset).last!).withMiddleButton()); pump(0.1)
    }
    /// `offset` 向下为正，和照片的坐标一样；窗口坐标向上为正。
    private func steps(_ start: CGPoint, _ offset: CGSize) -> [CGPoint] {
        (1...4).map { CGPoint(x: start.x + offset.width * Double($0) / 4, y: start.y - offset.height * Double($0) / 4) }
    }
    private func key(_ type: NSEvent.EventType, code: UInt16 = 49, characters: String = " ", repeated: Bool = false) {
        func find(_ view: NSView) -> MacViewingKeyboard.KeyboardView? {
            view as? MacViewingKeyboard.KeyboardView ?? view.subviews.lazy.compactMap(find).first
        }
        let event = NSEvent.keyEvent(with: type, location: .zero, modifierFlags: [], timestamp: ProcessInfo.processInfo.systemUptime,
                                     windowNumber: window.windowNumber, context: nil, characters: characters, charactersIgnoringModifiers: characters,
                                     isARepeat: repeated, keyCode: code)!
        if let left = find(host)!.routeKeyEvent(event, in: window) { window.sendEvent(left) }
        pump(0.15)
    }
    private func spaceDrag(_ when: String) throws {
        let start = photoRect, prompt = model.objectSelect.state.prompt
        window.pointer = middle
        key(.keyDown)
        leftDrag(from: middle, by: CGSize(width: -40, height: 30))
        key(.keyUp)
        try check(moved(from: start, by: CGSize(width: -40, height: 30)) && model.objectSelect.state.prompt == prompt, "the space bar moves the photo \(when)")
        // 移回去，几次下来不会碰到边。
        middleDrag(from: middle, by: CGSize(width: 40, height: -30))
    }
    private func scroll(lines: Int32) { scroll(CGEvent(scrollWheelEvent2Source: nil, units: .line, wheelCount: 1, wheel1: lines, wheel2: 0, wheel3: 0)!) }
    private func scroll(x: Int32, y: Int32) { scroll(CGEvent(scrollWheelEvent2Source: nil, units: .pixel, wheelCount: 2, wheel1: y, wheel2: x, wheel3: 0)!) }
    private func scroll(_ event: CGEvent) {
        // 这样建的事件不属于窗口，位置是屏幕坐标；缩放以画布中间为准。
        event.location = CGPoint(x: middle.x, y: NSScreen.screens[0].frame.maxY - middle.y)
        canvas.scrollWheel(with: NSEvent(cgEvent: event)!)
        pump(0.1)
    }
}

private final class PanCheckButton: NSButton {
    private let pressed: () -> Void
    init(_ pressed: @escaping () -> Void) {
        self.pressed = pressed
        super.init(frame: .zero)
        target = self
        action = #selector(press)
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not supported") }
    override var acceptsFirstResponder: Bool { true }
    // 系统里焦点按钮由空格按下；这里只数按键有没有送到。
    override func keyDown(with event: NSEvent) { if event.keyCode == 49 { press() } else { super.keyDown(with: event) } }
    override func keyUp(with event: NSEvent) {}
    @objc private func press() { pressed() }
}
