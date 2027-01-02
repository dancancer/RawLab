import RawLabKit
import AppKit
import SwiftUI

@main enum ToneCurveInputTests {
    private static func findPointInputViews(_ root: NSView) -> [ToneCurveInputView] {
        (root as? ToneCurveInputView).map { [$0] } ?? root.subviews.flatMap(findPointInputViews)
    }

    private static func findParametricInputViews(_ root: NSView) -> [ToneCurveParametricInputView] {
        (root as? ToneCurveParametricInputView).map { [$0] } ?? root.subviews.flatMap(findParametricInputViews)
    }

    @MainActor static func main() {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        let input = ToneCurveInputView(frame: NSRect(x: 0, y: 0, width: 268, height: 268))
        let window = NSWindow(contentRect: input.frame, styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = input
        defer { window.contentView = nil; window.close() }

        // 1. 方向键步长（普通 1/255，按住 Shift 10/255）、预提交与焦点保持
        var curve = ToneCurveSettings.identity.inserting(x: 0.5, y: 0.5)
        var selected: Int? = 1
        var commits = 0
        func configurePointInput(scope: String = "source") {
            input.session.configure(.init(
                read: { curve },
                selected: selected,
                scope: scope,
                fine: false,
                enabled: true,
                isCurrent: { true },
                prepare: { window.makeFirstResponder(nil); return true },
                begin: { true },
                select: { selected = $0 },
                change: { curve = $0 },
                end: { commits += 1 },
                cancel: {}
            ))
        }
        configurePointInput()
        window.makeFirstResponder(input)
        let upKey = NSEvent.keyEvent(
            with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 126
        )!
        for _ in 0..<2 {
            configurePointInput()
            input.keyDown(with: upKey)
            guard window.firstResponder === input else {
                fatalError("Curve nudge must retain keyboard focus after committing pending input")
            }
        }
        guard commits == 2 && abs(curve.points[1].y - (0.5 + 2.0 / 255.0)) < 1e-12 else {
            fatalError("Consecutive normal arrow nudges must step by 1/255 each")
        }

        let shiftUpKey = NSEvent.keyEvent(
            with: .keyDown, location: .zero, modifierFlags: [.shift], timestamp: 0,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 126
        )!
        configurePointInput()
        input.keyDown(with: shiftUpKey)
        guard commits == 3 && abs(curve.points[1].y - (0.5 + 12.0 / 255.0)) < 1e-12 else {
            fatalError("Shift + arrow nudge must step by 10/255")
        }

        // 未选中任何控制点时按 Delete：无动作
        selected = nil
        configurePointInput(scope: "no-selection")
        let deleteKey = NSEvent.keyEvent(
            with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 51
        )!
        input.keyDown(with: deleteKey)
        guard commits == 3 && curve.points.count == 3 else {
            fatalError("Delete key without selected point must be a no-op")
        }

        // 端点方向键移动（x 与 y 均可按 1/255 微调）
        var endpointCurve = ToneCurveSettings.identity
        input.session.configure(.init(
            read: { endpointCurve }, selected: 0, scope: "endpoint", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { true },
            select: { _ in }, change: { endpointCurve = $0 }, end: { commits += 1 }, cancel: {}
        ))
        input.keyDown(with: upKey)
        guard commits == 4 && endpointCurve.points[0].x == 0 && abs(endpointCurve.points[0].y - 1.0 / 255.0) < 1e-12 else {
            fatalError("Endpoint vertical nudge must move y by 1/255 while keeping x at 0")
        }
        let rightKey = NSEvent.keyEvent(
            with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 124
        )!
        input.session.configure(.init(
            read: { endpointCurve }, selected: 0, scope: "endpoint", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { true },
            select: { _ in }, change: { endpointCurve = $0 }, end: { commits += 1 }, cancel: {}
        ))
        input.keyDown(with: rightKey)
        guard commits == 5 && abs(endpointCurve.points[0].x - 1.0 / 255.0) < 1e-12 &&
              abs(endpointCurve.points[0].y - 1.0 / 255.0) < 1e-12 else {
            fatalError("Endpoint horizontal nudge must move x by 1/255 while retaining y and focus")
        }

        func viewLocation(in view: NSView, x: Double, y: Double) -> NSPoint {
            let inset = ToneCurveCanvas.plotInset
            let local = NSPoint(
                x: inset + x * (view.bounds.width - inset * 2),
                y: inset + (1 - y) * (view.bounds.height - inset * 2)
            )
            return view.convert(local, to: nil)
        }

        // 2. 拖动中途按下与松开 Option / Shift 只切换 1/4 速度，绝不取消拖动也不跳变
        var dragCurve = ToneCurveSettings.identity.inserting(x: 0.4, y: 0.4)
        var dragBefore = dragCurve
        var dragCancels = 0
        var dragEnds = 0
        input.session.configure(.init(
            read: { dragCurve }, selected: 1, scope: "mid-drag-modifier", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { dragBefore = dragCurve; return true },
            select: { _ in }, change: { dragCurve = $0 }, end: { dragEnds += 1 },
            cancel: { dragCurve = dragBefore; dragCancels += 1 }
        ))
        let downEvent = NSEvent.mouseEvent(
            with: .leftMouseDown, location: viewLocation(in: input, x: 0.4, y: 0.4), modifierFlags: [],
            timestamp: 1, windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1
        )!
        input.mouseDown(with: downEvent)
        let dragNormal = NSEvent.mouseEvent(
            with: .leftMouseDragged, location: viewLocation(in: input, x: 0.5, y: 0.6), modifierFlags: [],
            timestamp: 1.1, windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1
        )!
        input.mouseDragged(with: dragNormal)
        guard abs(dragCurve.points[1].y - 0.6) < 1e-9 else {
            fatalError("Normal drag must track pointer delta 1:1")
        }
        let optionDown = NSEvent.keyEvent(
            with: .flagsChanged, location: .zero, modifierFlags: [.option], timestamp: 1.2,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 58
        )!
        input.flagsChanged(with: optionDown)
        guard input.session.isActive && dragCancels == 0 && abs(dragCurve.points[1].y - 0.6) < 1e-9 else {
            fatalError("Pressing Option mid-drag must neither cancel nor jump")
        }
        let dragOption = NSEvent.mouseEvent(
            with: .leftMouseDragged, location: viewLocation(in: input, x: 0.5, y: 0.8), modifierFlags: [.option],
            timestamp: 1.3, windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 1
        )!
        input.mouseDragged(with: dragOption)
        guard abs(dragCurve.points[1].y - 0.65) < 1e-9 else {
            fatalError("Option mid-drag must move at quarter speed (0.25x)")
        }
        let shiftRelease = NSEvent.keyEvent(
            with: .flagsChanged, location: .zero, modifierFlags: [], timestamp: 1.4,
            windowNumber: window.windowNumber, context: nil, characters: "",
            charactersIgnoringModifiers: "", isARepeat: false, keyCode: 56
        )!
        input.flagsChanged(with: shiftRelease)
        guard input.session.isActive && dragCancels == 0 && abs(dragCurve.points[1].y - 0.65) < 1e-9 else {
            fatalError("Releasing modifier mid-drag must neither cancel nor jump")
        }
        let upEvent = NSEvent.mouseEvent(
            with: .leftMouseUp, location: viewLocation(in: input, x: 0.5, y: 0.75), modifierFlags: [],
            timestamp: 1.5, windowNumber: window.windowNumber, context: nil, eventNumber: 1, clickCount: 1, pressure: 0
        )!
        input.mouseUp(with: upEvent)
        guard dragEnds == 1 && dragCancels == 0 && abs(dragCurve.points[1].y - 0.60) < 1e-9 else {
            fatalError("Resumed 1x drag after releasing Option must commit cleanly")
        }

        // 3. 右键与 Control 点击不再直接删点，而是构建上下文菜单；点在控制点上时“删除控制点”才可用
        var menuCurve = ToneCurveSettings.identity.inserting(x: 0.3, y: 0.35).inserting(x: 0.7, y: 0.75)
        var resetOneCount = 0
        var resetAllCount = 0
        input.session.configure(.init(
            read: { menuCurve }, selected: nil, scope: "context-menu", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { true },
            select: { _ in }, change: { menuCurve = $0 }, end: {}, cancel: {}
        ))
        input.menuActions = ToneCurvePointMenuActions(
            canResetChannel: { !menuCurve.master.isIdentity },
            onResetChannel: { resetOneCount += 1; menuCurve = .identity },
            canResetAll: { true },
            onResetAll: { resetAllCount += 1; menuCurve = ToneCurveSettings() }
        )
        let rightOnEmpty = NSEvent.mouseEvent(
            with: .rightMouseDown, location: viewLocation(in: input, x: 0.5, y: 0.1), modifierFlags: [],
            timestamp: 2.0, windowNumber: window.windowNumber, context: nil, eventNumber: 2, clickCount: 1, pressure: 1
        )!
        guard let emptyMenu = input.menu(for: rightOnEmpty), emptyMenu.items.count == 3 else {
            fatalError("Point curve context menu must expose 3 items")
        }
        guard !emptyMenu.items[0].isEnabled && emptyMenu.items[1].isEnabled && emptyMenu.items[2].isEnabled else {
            fatalError("Delete point item must be disabled when right-clicking empty space")
        }
        guard menuCurve.points.count == 4 else {
            fatalError("Right-click must never immediately delete a point")
        }

        let ctrlOnPoint = NSEvent.mouseEvent(
            with: .leftMouseDown, location: viewLocation(in: input, x: 0.3, y: 0.35), modifierFlags: [.control],
            timestamp: 2.1, windowNumber: window.windowNumber, context: nil, eventNumber: 3, clickCount: 1, pressure: 1
        )!
        guard let pointMenu = input.menu(for: ctrlOnPoint), pointMenu.items[0].isEnabled else {
            fatalError("Delete point item must be enabled when Control-clicking an interior control point")
        }
        _ = pointMenu.items[0].target?.perform(pointMenu.items[0].action)
        guard menuCurve.points.count == 3 && abs(menuCurve.points[1].x - 0.7) < 1e-12 else {
            fatalError("Choosing Delete point from context menu must remove the clicked interior point")
        }
        _ = pointMenu.items[1].target?.perform(pointMenu.items[1].action)
        guard resetOneCount == 1 && resetAllCount == 0 else {
            fatalError("Choosing Reset this curve from context menu must invoke channel reset")
        }

        // 4. 挂载检查：点曲线挂载 ToneCurveInputView，参数曲线挂载可交互的 ToneCurveParametricInputView
        var hostedCurve = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)],
            parametric: ToneCurveParametric(shadows: 20)
        )
        var hostedSelected: Int? = 1
        let pointHost = NSHostingView(rootView: ToneCurveCanvas(
            value: Binding(get: { hostedCurve }, set: { hostedCurve = $0 }),
            selectedPoint: Binding(get: { hostedSelected }, set: { hostedSelected = $0 }),
            scope: "hosted.rgb",
            channel: .rgb,
            showSplitMarkers: false,
            allowsPointEditing: true
        ).frame(width: 240, height: 240))
        pointHost.frame = NSRect(x: 0, y: 0, width: 240, height: 240)
        window.contentView = pointHost
        pointHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
        guard !findPointInputViews(pointHost).isEmpty && findParametricInputViews(pointHost).isEmpty else {
            fatalError("Point-curve ToneCurveCanvas must mount ToneCurveInputView only")
        }

        let expectedWhitePoints: [ToneCurvePoint] = [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]
        let expectedRedShape = ToneCurveShape(
            mode: .custom,
            points: [.init(x: 0, y: 0.05), .init(x: 0.55, y: 0.68), .init(x: 1, y: 0.95)]
        )
        hostedCurve = ToneCurveSettings(
            mode: .custom,
            points: expectedWhitePoints,
            channels: ToneCurveChannels(red: expectedRedShape),
            parametric: ToneCurveParametric(shadows: 20, splitShadow: 0.20)
        )
        var resetBandsCalled = 0
        var resetAllCurvesCalled = 0
        func makeParametricHost() -> NSHostingView<some View> {
            NSHostingView(rootView: ToneCurveCanvas(
                value: Binding(get: { hostedCurve }, set: { hostedCurve = $0 }),
                selectedPoint: Binding(get: { hostedSelected }, set: { hostedSelected = $0 }),
                scope: "hosted.rgb",
                channel: .rgb,
                showSplitMarkers: true,
                allowsPointEditing: false,
                allowsParametricEditing: true,
                canResetChannel: { !hostedCurve.parametric.isDefault },
                onResetChannel: { hostedCurve.parametric = ToneCurveParametric() },
                canResetAll: {
                    !hostedCurve.master.isIdentity || !hostedCurve.channels.isDefault || !hostedCurve.parametric.isDefault
                },
                onResetAll: {
                    resetAllCurvesCalled += 1
                    hostedCurve = ToneCurveSettings()
                },
                onResetParametricBands: {
                    resetBandsCalled += 1
                    hostedCurve.parametric = hostedCurve.parametric.resettingBands()
                },
                onResetParametricSplits: {
                    hostedCurve.parametric = hostedCurve.parametric.resettingSplits()
                }
            ).frame(width: 240, height: 240))
        }
        let parametricHost = makeParametricHost()
        parametricHost.frame = NSRect(x: 0, y: 0, width: 240, height: 240)
        window.contentView = parametricHost
        parametricHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
        let paramViews = findParametricInputViews(parametricHost)
        guard findPointInputViews(parametricHost).isEmpty && paramViews.count == 1 else {
            fatalError("Mac parametric ToneCurveCanvas must mount ToneCurveParametricInputView")
        }
        let pView = paramViews[0]
        let pDown = NSEvent.mouseEvent(
            with: .leftMouseDown, location: viewLocation(in: pView, x: 0.35, y: 0.4), modifierFlags: [],
            timestamp: 3.0, windowNumber: window.windowNumber, context: nil, eventNumber: 4, clickCount: 1, pressure: 1
        )!
        let pDrag = NSEvent.mouseEvent(
            with: .leftMouseDragged, location: viewLocation(in: pView, x: 0.35, y: 0.475), modifierFlags: [],
            timestamp: 3.1, windowNumber: window.windowNumber, context: nil, eventNumber: 4, clickCount: 1, pressure: 1
        )!
        let pUp = NSEvent.mouseEvent(
            with: .leftMouseUp, location: viewLocation(in: pView, x: 0.35, y: 0.475), modifierFlags: [],
            timestamp: 3.2, windowNumber: window.windowNumber, context: nil, eventNumber: 4, clickCount: 1, pressure: 0
        )!
        pView.mouseDown(with: pDown)
        pView.mouseDragged(with: pDrag)
        pView.mouseUp(with: pUp)
        guard abs(hostedCurve.parametric.darks - 50.0) < 1e-6 else {
            fatalError("Dragging vertically in parametric darks region must adjust darks band")
        }
        guard let paramMenu = pView.menu(for: pDown), paramMenu.items.count == 3 else {
            fatalError("Parametric curve context menu must expose 3 reset items")
        }
        guard paramMenu.items[0].isEnabled && paramMenu.items[1].isEnabled && paramMenu.items[2].isEnabled else {
            fatalError("All 3 parametric reset items must be enabled when bands and splits are modified")
        }
        // 先验“全部重置”（第 3 项）：点曲线、红色与参数曲线同时改过时，只重置参数曲线（四段 + 分割点），点曲线与红色原样保留
        _ = paramMenu.items[2].target?.perform(paramMenu.items[2].action)
        guard resetAllCurvesCalled == 0 &&
              hostedCurve.parametric == ToneCurveParametric() &&
              hostedCurve.points == expectedWhitePoints &&
              hostedCurve.shape(.red) == expectedRedShape else {
            fatalError("Parametric context menu 'Reset All' must reset ONLY parametric curve while preserving white & red curves")
        }
        // 再改一次暗部并测“重置四段”
        hostedCurve.parametric = ToneCurveParametric(darks: -30, splitShadow: 0.22)
        let refreshedHost = makeParametricHost()
        refreshedHost.frame = NSRect(x: 0, y: 0, width: 240, height: 240)
        window.contentView = refreshedHost
        refreshedHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
        let refreshedPView = findParametricInputViews(refreshedHost)[0]
        guard let paramMenu2 = refreshedPView.menu(for: pDown), paramMenu2.items.count == 3 else {
            fatalError("Refreshed parametric context menu must expose 3 reset items")
        }
        _ = paramMenu2.items[0].target?.perform(paramMenu2.items[0].action)
        guard resetBandsCalled == 1 && hostedCurve.parametric.isIdentity &&
              abs(hostedCurve.parametric.splitShadow - 0.22) < 1e-12 else {
            fatalError("Parametric context menu Reset regions must reset bands while preserving splits")
        }

        print("PASS: 1/255 & 10/255 nudges, mid-drag Option/Shift speed switch, context menus, and parametric canvas interaction")
    }
}
