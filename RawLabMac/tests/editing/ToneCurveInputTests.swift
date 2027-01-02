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

        var resetBandsCalled = 0
        let parametricHost = NSHostingView(rootView: ToneCurveCanvas(
            value: Binding(get: { hostedCurve }, set: { hostedCurve = $0 }),
            selectedPoint: Binding(get: { hostedSelected }, set: { hostedSelected = $0 }),
            scope: "hosted.rgb",
            channel: .rgb,
            showSplitMarkers: true,
            allowsPointEditing: false,
            allowsParametricEditing: true,
            canResetAll: { true },
            onResetAll: {},
            onResetParametricBands: { resetBandsCalled += 1 },
            onResetParametricSplits: {}
        ).frame(width: 240, height: 240))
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
        _ = paramMenu.items[0].target?.perform(paramMenu.items[0].action)
        guard resetBandsCalled == 1 else {
            fatalError("Parametric context menu Reset regions must invoke callback")
        }

        print("PASS: 1/255 & 10/255 nudges, mid-drag Option/Shift speed switch, context menus, and parametric canvas interaction")

        // 5. 助手边界（总控复核三项中的前两项）：
        // (a) 总开关为 hue_preserving 时，默认照片只写非零 light.s_curve（未传 algorithm）按 per_channel 写入，不报错；
        // (b) 已有 hue_preserving 新曲线的照片未传 algorithm 而传 apply_to_luminosity: true 时同样自动转为 refine_saturation = 0 并返回说明。
        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.huePreserving) {
            var failures: [String] = []
            do {
                var s = Adjustments()
                var film = ""
                var leftOut: [String] = []
                var notes: [String] = []
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["light.s_curve": 20.0],
                    to: &s,
                    filmID: &film,
                    films: [],
                    mode: "absolute",
                    units: "ui",
                    leftOut: &leftOut,
                    notesOut: &notes
                )
                if !(abs(s.toneCurve - 0.20) < 1e-9 && s.curveSettings.algorithm == .perChannel && s.toneCurveConfig == nil) {
                    failures.append("item1: s_curve state mismatch")
                }
                var diffS = Adjustments()
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["light.s_curve": -15.0],
                    to: &diffS,
                    filmID: &film,
                    films: [],
                    mode: "diff",
                    units: "ui",
                    leftOut: &leftOut
                )
                if !(abs(diffS.toneCurve - (-0.15)) < 1e-9 && diffS.curveSettings.algorithm == .perChannel) {
                    failures.append("item1: diff s_curve state mismatch")
                }
                // 已有新曲线或显式传 hue_preserving 时再写非零 s_curve 仍须报错
                var existingHp = Adjustments()
                existingHp.curveSettings = ToneCurveSettings(
                    parametric: ToneCurveParametric(shadows: 25),
                    algorithm: .huePreserving
                )
                if (try? AgentV25ParameterMapper.applyChanges(
                    ["light.s_curve": 20.0], to: &existingHp, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
                )) != nil {
                    failures.append("item1: existing hue_preserving must reject non-zero s_curve")
                }
                var explicitHp = Adjustments()
                if (try? AgentV25ParameterMapper.applyChanges(
                    ["light.s_curve": 20.0, "light.curve": ["mode": "legacy", "points": [Any](), "algorithm": "hue_preserving"]],
                    to: &explicitHp, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
                )) != nil {
                    failures.append("item1: explicit hue_preserving must reject non-zero s_curve")
                }
            } catch {
                failures.append("item1: \(error)")
            }

            do {
                var existingNew = Adjustments()
                var film = ""
                var leftOut: [String] = []
                existingNew.curveSettings = ToneCurveSettings(
                    mode: .custom,
                    points: [.init(x: 0, y: 0), .init(x: 0.35, y: 0.72), .init(x: 1, y: 1)],
                    algorithm: .huePreserving,
                    refineSaturation: 65
                )
                var secondNotes: [String] = []
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["tone_curve": [
                        "mode": "custom",
                        "points": [[0.0, 0.0], [0.5, 0.8], [1.0, 1.0]],
                        "apply_to_luminosity": true,
                    ]],
                    to: &existingNew,
                    filmID: &film,
                    films: [],
                    mode: "absolute",
                    units: "ui",
                    leftOut: &leftOut,
                    notesOut: &secondNotes
                )
                if !(existingNew.curveSettings.algorithm == .huePreserving &&
                     !existingNew.curveSettings.applyToLuminosity &&
                     abs(existingNew.curveSettings.refineSaturation) < 1e-9 &&
                     secondNotes.contains(AgentV25AdvancedMapper.luminosityConvertedNote)) {
                    failures.append("item2: existing hue_preserving state mismatch")
                }
                // 显式传 algorithm: "hue_preserving" 又带 apply_to_luminosity: true 时仍须报错
                if (try? AgentV25ParameterMapper.applyChanges(
                    ["tone_curve": [
                        "mode": "custom",
                        "points": [[0.0, 0.0], [0.5, 0.8], [1.0, 1.0]],
                        "algorithm": "hue_preserving",
                        "apply_to_luminosity": true,
                    ]],
                    to: &existingNew, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
                )) != nil {
                    failures.append("item2: explicit hue_preserving must reject apply_to_luminosity=true")
                }
            } catch {
                failures.append("item2: \(error)")
            }

            if !failures.isEmpty {
                fatalError("Agent curve review regression failed: \(failures.joined(separator: " | "))")
            }
        }
        print("PASS: Agent s_curve default per_channel & existing hue_preserving apply_to_luminosity conversion")
    }
}
