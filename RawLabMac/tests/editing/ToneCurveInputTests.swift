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

        // 6. Mac 面板显示规则、单页重置（向量 #13）、局部蒙版隔离与助手完整契约（向量 #14）
        func collectAllViews(_ root: NSView) -> [NSView] {
            [root] + root.subviews.flatMap(collectAllViews)
        }

        RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(.perChannel) {
            guard !MacToneCurveControls.showsRefineSaturation(settings: ToneCurveSettings(), legacyPercent: 0, isHDR: false),
                  MacToneCurveControls.legacyLuminosityTooltip(
                      settings: ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]),
                      legacyPercent: 0,
                      isHDR: false
                  ) == nil else {
                fatalError("Switch=0 must hide Refine Saturation on default curves and omit legacy tooltip")
            }
            let explicitHP = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.4, y: 0.8), .init(x: 0.7, y: 0.2), .init(x: 1, y: 1)],
                algorithm: .huePreserving,
                refineSaturation: 60
            )
            guard MacToneCurveControls.showsRefineSaturation(settings: explicitHP, legacyPercent: 0, isHDR: false),
                  MacToneCurveControls.isRefineSaturationEnabled(settings: explicitHP, legacyPercent: 0) else {
                fatalError("Explicit hue_preserving photo must show enabled Refine Saturation even when switch=0")
            }
        }

        do {
            let savedProvider = RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider
            RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider = { .huePreserving }
            defer { RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider = savedProvider }

            // 直线默认态：显示优化饱和度滑杆，但整条变灰禁用
            guard MacToneCurveControls.showsRefineSaturation(settings: ToneCurveSettings(), legacyPercent: 0, isHDR: false),
                  !MacToneCurveControls.isRefineSaturationEnabled(settings: ToneCurveSettings(), legacyPercent: 0),
                  !MacToneCurveControls.showsRefineSaturation(settings: ToneCurveSettings(), legacyPercent: 0, isHDR: true),
                  !MacToneCurveControls.showsRefineSaturation(settings: ToneCurveSettings(), legacyPercent: 0, isHDR: false, isLocalMask: true) else {
                fatalError("Switch=1 visibility/enabled matrix for Refine Saturation mismatch")
            }
            // 老曲线勾选框悬停提示仅在非默认老曲线且非 HDR/非蒙版时出现
            let legacyCurve = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)],
                algorithm: .perChannel
            )
            guard !MacToneCurveControls.showsRefineSaturation(settings: legacyCurve, legacyPercent: 0, isHDR: false),
                  let tip = MacToneCurveControls.legacyLuminosityTooltip(settings: legacyCurve, legacyPercent: 0, isHDR: false),
                  !tip.isEmpty,
                  MacToneCurveControls.legacyLuminosityTooltip(settings: legacyCurve, legacyPercent: 0, isHDR: true) == nil,
                  MacToneCurveControls.legacyLuminosityTooltip(settings: legacyCurve, legacyPercent: 0, isHDR: false, isLocalMask: true) == nil else {
                fatalError("Legacy luminosity checkbox tooltip matrix mismatch")
            }

            // 挂载真实 MacToneCurveControls：验证直线时滑杆禁用 + 悬停说明“先调整点曲线”，以及向量 #13 单页重置
            var panelCurve = ToneCurveSettings()
            var panelLegacy = 0.0
            func makePanelHost() -> NSHostingView<AnyView> {
                NSHostingView(rootView: AnyView(
                    MacToneCurveControls(
                        settings: Binding(get: { panelCurve }, set: { panelCurve = $0 }),
                        legacy: Binding(get: { panelLegacy }, set: { panelLegacy = $0 }),
                        source: "panel-test",
                        isCurrent: { true },
                        onEditingChanged: { _ in },
                        onCancelled: {}
                    )
                    .frame(width: 300)
                ))
            }
            let panelHost = makePanelHost()
            panelHost.frame = NSRect(x: 0, y: 0, width: 300, height: 460)
            window.contentView = panelHost
            panelHost.layoutSubtreeIfNeeded()
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
            let slidersLinear = collectAllViews(panelHost).compactMap { $0 as? NativeParameterSlider }
            guard slidersLinear.count == 1, !slidersLinear[0].isEnabled else {
                fatalError("Linear white point tab under switch=1 must mount 1 disabled Refine Saturation slider")
            }

            // 向量 #13：既有红通道曲线又有白色下降点曲线且 refineSaturation = 45，点顶栏“重置这条曲线”只重置白点曲线并将优化饱和度恢复 100，保留红通道与 hue_preserving
            panelCurve = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.35, y: 0.8), .init(x: 0.65, y: 0.25), .init(x: 1, y: 1)],
                channels: ToneCurveChannels(
                    red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)])
                ),
                algorithm: .huePreserving,
                refineSaturation: 45
            )
            panelHost.rootView = makePanelHost().rootView
            panelHost.layoutSubtreeIfNeeded()
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.05))
            let slidersActive = collectAllViews(panelHost).compactMap { $0 as? NativeParameterSlider }
            guard slidersActive.count == 1, slidersActive[0].isEnabled else {
                fatalError("Non-linear hue_preserving white curve must enable Refine Saturation slider")
            }
            guard let ptView = findPointInputViews(panelHost).first else {
                fatalError("Expected mounted ToneCurveInputView with reset menuActions")
            }
            let resetAction = ptView.menuActions
            resetAction.onResetChannel?()
            guard panelCurve.master.isDefault,
                  panelCurve.refineSaturation == 100,
                  !panelCurve.channels.red.isDefault,
                  panelCurve.algorithm == .huePreserving else {
                fatalError("Resetting RGB tab must clear white curve and restore refineSaturation=100 while preserving red channel & hue_preserving")
            }
            resetAction.onResetAll?()
            guard panelCurve.isDefault, panelCurve.algorithm == .perChannel else {
                fatalError("Resetting all curves must clear algorithm back to per_channel")
            }

            // 局部蒙版曲线（isLocalMask = true）即使在开关 = 1 下拖点也必须固定走 per_channel 并禁止下降点
            var maskCurve = ToneCurveSettings()
            var maskSel: Int? = nil
            let maskHost = NSHostingView(rootView: ToneCurveCanvas(
                value: Binding(get: { maskCurve }, set: { maskCurve = $0 }),
                selectedPoint: Binding(get: { maskSel }, set: { maskSel = $0 }),
                scope: "mask.curve",
                channel: .rgb,
                showSplitMarkers: false,
                allowsPointEditing: true,
                isLocalMask: true
            ).frame(width: 220, height: 220))
            maskHost.frame = NSRect(x: 0, y: 0, width: 220, height: 220)
            window.contentView = maskHost
            maskHost.layoutSubtreeIfNeeded()
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.04))
            guard let maskInput = findPointInputViews(maskHost).first else {
                fatalError("Local mask canvas must mount ToneCurveInputView")
            }
            maskInput.mouseDown(with: NSEvent.mouseEvent(
                with: .leftMouseDown, location: viewLocation(in: maskInput, x: 0.3, y: 0.3), modifierFlags: [],
                timestamp: 4.0, windowNumber: window.windowNumber, context: nil, eventNumber: 10, clickCount: 1, pressure: 1
            )!)
            maskInput.mouseDragged(with: NSEvent.mouseEvent(
                with: .leftMouseDragged, location: viewLocation(in: maskInput, x: 0.3, y: 0.8), modifierFlags: [],
                timestamp: 4.1, windowNumber: window.windowNumber, context: nil, eventNumber: 10, clickCount: 1, pressure: 1
            )!)
            maskInput.mouseUp(with: NSEvent.mouseEvent(
                with: .leftMouseUp, location: viewLocation(in: maskInput, x: 0.3, y: 0.8), modifierFlags: [],
                timestamp: 4.2, windowNumber: window.windowNumber, context: nil, eventNumber: 10, clickCount: 1, pressure: 0
            )!)
            guard maskCurve.algorithm == .perChannel else {
                fatalError("Local mask curve must remain per_channel even when switch=1")
            }

            // 向量 #14：全新照片收到助手局部修改 apply_to_luminosity: true（未传 algorithm）-> 转 refine_saturation=0 + notes
            do {
                var freshAgent = Adjustments()
                var film = ""
                var leftOut: [String] = []
                var notes: [String] = []
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["tone_curve": [
                        "mode": "custom",
                        "points": [[0.0, 0.0], [0.4, 0.7], [1.0, 1.0]],
                        "apply_to_luminosity": true,
                    ]],
                    to: &freshAgent,
                    filmID: &film,
                    films: [],
                    mode: "absolute",
                    units: "ui",
                    leftOut: &leftOut,
                    notesOut: &notes
                )
                guard freshAgent.curveSettings.algorithm == .huePreserving,
                      !freshAgent.curveSettings.applyToLuminosity,
                      freshAgent.curveSettings.refineSaturation == 0,
                      notes == [AgentV25AdvancedMapper.luminosityConvertedNote] else {
                    fatalError("Vector #14 default photo apply_to_luminosity conversion failed")
                }
            } catch {
                fatalError("Vector #14 threw unexpected error: \(error)")
            }
        }
        print("PASS: MacToneCurveControls visibility, disabled tooltip, single-tab reset, local mask guard, and Agent vector #14")

        // 7. 第二批总控复核五项回归（A / B / C / E；D 在 ToneCurveV30TransferTests）：
        var batch2Failures: [String] = []

        // A. 助手写 light.curve 必须是整块替换（没写的 parametric / channels / apply_to_luminosity / refine_saturation 全回默认）
        do {
            var oldPhoto = Adjustments()
            oldPhoto.curveSettings = ToneCurveSettings(
                channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)])),
                applyToLuminosity: true,
                parametric: ToneCurveParametric(highlights: -20, shadows: 30),
                algorithm: .perChannel
            )
            var film = "", leftOut: [String] = []
            _ = try AgentV25ParameterMapper.applyChanges(
                ["light.curve": ["mode": "custom", "points": [[0.0, 0.0], [0.5, 0.62], [1.0, 1.0]]]],
                to: &oldPhoto, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
            )
            if !(oldPhoto.curveSettings.parametric.isDefault &&
                 oldPhoto.curveSettings.channels.isDefault &&
                 !oldPhoto.curveSettings.applyToLuminosity &&
                 oldPhoto.curveSettings.algorithm == .perChannel) {
                batch2Failures.append("A.old: expected parametric/channels/applyToLuminosity reset to default")
            }

            var newPhoto = Adjustments()
            newPhoto.curveSettings = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.35, y: 0.78), .init(x: 0.65, y: 0.25), .init(x: 1, y: 1)],
                channels: ToneCurveChannels(blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.8), .init(x: 1, y: 0.2)])),
                parametric: ToneCurveParametric(darks: -25),
                algorithm: .huePreserving,
                refineSaturation: 40
            )
            _ = try AgentV25ParameterMapper.applyChanges(
                ["light.curve": ["mode": "custom", "points": [[0.0, 0.0], [0.4, 0.75], [0.7, 0.22], [1.0, 1.0]]]],
                to: &newPhoto, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
            )
            if !(newPhoto.curveSettings.algorithm == .huePreserving &&
                 newPhoto.curveSettings.refineSaturation == 100.0 &&
                 newPhoto.curveSettings.parametric.isDefault &&
                 newPhoto.curveSettings.channels.isDefault) {
                batch2Failures.append("A.new: expected refineSaturation=100 and parametric/channels reset on light.curve whole-block replace")
            }
        } catch {
            batch2Failures.append("A.throw: \(error)")
        }

        // B. HDR 编辑时 snapshotUIState 与 diff 必须读写同一条 HDR 曲线，SDR 曲线丝毫不动
        do {
            var hdrPhoto = Adjustments()
            hdrPhoto.toneCurve = 0.15
            hdrPhoto.curveSettings = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.75), .init(x: 1, y: 1)]
            )
            var hdr = HDRSettings()
            hdr.mode = .hdr
            hdr.toneSettings.curveStrength = 30.0
            hdr.toneSettings.curve = ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.25, y: 0.35), .init(x: 1, y: 1)],
                applyToLuminosity: true,
                parametric: ToneCurveParametric(shadows: 18)
            )
            hdrPhoto.hdr = hdr
            let savedSDRCurve = hdrPhoto.curveSettings
            var film = "", leftOut: [String] = []
            _ = try AgentV25ParameterMapper.applyChanges(
                ["light.s_curve": 10.0],
                to: &hdrPhoto, filmID: &film, films: [], mode: "diff", units: "ui", leftOut: &leftOut
            )
            let snap = AgentV25ParameterMapper.snapshotUIState(from: hdrPhoto, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
            let ui = snap["state_ui"]?.objectValue ?? [:]
            let snapPointsCount = ui["light.curve"]?.objectValue?["points"]?.arrayValue?.count
            let snapLum = ui["light.curve.apply_to_luminosity"]?.boolValue
            let snapShadows = ui["light.curve.parametric"]?.objectValue?["shadows"]?.numberValue
            if !(abs((hdrPhoto.hdr?.toneSettings.curveStrength ?? 0) - 40.0) < 1e-6 &&
                 abs((ui["light.s_curve"]?.numberValue ?? 0) - 40.0) < 1e-6 &&
                 snapPointsCount == 3 &&
                 snapLum == true &&
                 abs((snapShadows ?? 0) - 18.0) < 1e-6 &&
                 abs(hdrPhoto.toneCurve - 0.15) < 1e-9 &&
                 hdrPhoto.curveSettings == savedSDRCurve) {
                batch2Failures.append("B.hdr: expected HDR s_curve 30+10=40 and HDR curve in snapshot without touching SDR")
            }
        } catch {
            batch2Failures.append("B.throw: \(error)")
        }

        // C. 格式坏的 light.curve（点越界、顺序错、缺键）不许让整包请求作废：坏曲线进 leftOut，同请求的曝光与饱和度照常生效
        for (badLabel, badCurve) in [
            ("out_of_bounds", ["mode": "custom", "points": [[0.0, 0.0], [0.5, 1.8], [1.0, 1.0]]] as Any),
            ("wrong_order", ["mode": "custom", "points": [[0.0, 0.0], [0.7, 0.6], [0.3, 0.8], [1.0, 1.0]]] as Any),
            ("missing_points", ["mode": "custom"] as Any),
        ] {
            do {
                var s = Adjustments()
                let beforeCurve = ToneCurveSettings(
                    mode: .custom,
                    points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.55), .init(x: 1, y: 1)]
                )
                s.curveSettings = beforeCurve
                var film = "", leftOut: [String] = []
                let clamped = try AgentV25ParameterMapper.applyChanges(
                    ["light.exposure": 0.65, "color.saturation": 15.0, "light.curve": badCurve],
                    to: &s, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut
                )
                if !(abs(s.exposure - 0.65) < 1e-6 &&
                     abs(s.saturation - 1.15) < 1e-6 &&
                     s.curveSettings == beforeCurve &&
                     leftOut.contains("light.curve") &&
                     clamped.contains("light.curve")) {
                    batch2Failures.append("C.\(badLabel): expected exposure/saturation applied, curve untouched, light.curve in leftOut")
                }
            } catch {
                batch2Failures.append("C.\(badLabel).throw: \(error)")
            }
        }

        // 坏字段里写的算法跟着作废：同请求的其他曲线项照常生效，照片原有的老曲线不许被换成新算法
        for (label, changes, edit) in [
            ("light.curve", ["light.curve": ["mode": "custom", "points": [[0.0, 0.0], [0.5, 1.8], [1.0, 1.0]], "algorithm": "hue_preserving"],
                             "light.curve.parametric": ["highlights": 20.0]], { $0.parametric.highlights = 20 }),
            ("light.curve.parametric", ["light.curve.parametric": ["highlight": 20.0, "algorithm": "hue_preserving"],
                                        "light.curve.apply_to_luminosity": true], { $0.applyToLuminosity = true }),
        ] as [(String, [String: Any], (inout ToneCurveSettings) -> Void)] {
            var s = Adjustments(), film = "", leftOut: [String] = []
            s.curveSettings = ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.55), .init(x: 1, y: 1)])
            var expected = s.curveSettings
            edit(&expected)
            do {
                _ = try AgentV25ParameterMapper.applyChanges(changes, to: &s, filmID: &film, films: [], mode: "absolute", units: "ui", leftOut: &leftOut)
                if s.curveSettings != expected || leftOut != [label] {
                    batch2Failures.append("C.algorithm.\(label): got \(s.curveSettings), leftOut \(leftOut)")
                }
            } catch {
                batch2Failures.append("C.algorithm.\(label).throw: \(error)")
            }
        }

        // E. ParameterRow 在 disabledHelp == nil 时不加外层变暗（0.45 透明度）与空悬停提示，保持其他 120 处滑杆原貌
        func maxPixelAlphaOrLuma(_ view: NSView) -> Double {
            view.layoutSubtreeIfNeeded()
            view.displayIfNeeded()
            guard let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return 0 }
            view.cacheDisplay(in: view.bounds, to: rep)
            var peak = 0.0
            for y in 0..<rep.pixelsHigh {
                for x in 0..<min(110, rep.pixelsWide) {
                    if let c = rep.colorAt(x: x, y: y)?.usingColorSpace(.sRGB) {
                        peak = max(peak, Double(max(c.redComponent, c.greenComponent, c.blueComponent)) * Double(c.alphaComponent))
                    }
                }
            }
            return peak
        }
        var dummyVal = 50.0
        let normalEnabledHost = NSHostingView(rootView: ParameterRow(
            title: "曝光", value: Binding(get: { dummyVal }, set: { dummyVal = $0 }),
            range: 0...100, defaultValue: 50, identifier: "value.test.normal.on", compact: true
        ).environment(\.colorScheme, .dark).frame(width: 260, height: 48))
        normalEnabledHost.frame = NSRect(x: 0, y: 0, width: 260, height: 48)
        let normalDisabledHost = NSHostingView(rootView: ParameterRow(
            title: "曝光", value: Binding(get: { dummyVal }, set: { dummyVal = $0 }),
            range: 0...100, defaultValue: 50, identifier: "value.test.normal.off", compact: true
        ).disabled(true).environment(\.colorScheme, .dark).frame(width: 260, height: 48))
        normalDisabledHost.frame = NSRect(x: 0, y: 0, width: 260, height: 48)
        let refineDisabledHost = NSHostingView(rootView: ParameterRow(
            title: "优化饱和度", value: Binding(get: { dummyVal }, set: { dummyVal = $0 }),
            range: 0...100, defaultValue: 100, identifier: "value.test.refine.off",
            disabledHelp: "先调整点曲线", compact: true
        ).disabled(true).environment(\.colorScheme, .dark).frame(width: 260, height: 48))
        refineDisabledHost.frame = NSRect(x: 0, y: 0, width: 260, height: 48)

        window.contentView = normalEnabledHost
        let peakEnabled = maxPixelAlphaOrLuma(normalEnabledHost)
        window.contentView = normalDisabledHost
        let peakNormalDisabled = maxPixelAlphaOrLuma(normalDisabledHost)
        window.contentView = refineDisabledHost
        let peakRefineDisabled = maxPixelAlphaOrLuma(refineDisabledHost)
        if !(abs(peakNormalDisabled - peakEnabled) < 0.08 && peakRefineDisabled < peakEnabled * 0.70) {
            batch2Failures.append("E.opacity: peakEnabled=\(peakEnabled) peakNormalDisabled=\(peakNormalDisabled) peakRefineDisabled=\(peakRefineDisabled)")
        }
        let normalDisabledSliders = collectAllViews(normalDisabledHost).compactMap { $0 as? NativeParameterSlider }
        let refineDisabledSliders = collectAllViews(refineDisabledHost).compactMap { $0 as? NativeParameterSlider }
        if !(normalDisabledSliders.first?.toolTip == nil && refineDisabledSliders.first?.toolTip == "先调整点曲线") {
            batch2Failures.append("E.tooltip: normal=\(String(describing: normalDisabledSliders.first?.toolTip)) refine=\(String(describing: refineDisabledSliders.first?.toolTip))")
        }

        if !batch2Failures.isEmpty {
            fatalError("Review batch 2 regressions failed: \(batch2Failures.joined(separator: " || "))")
        }
        print("PASS: Review batch 2 items A (whole-block light.curve), B (HDR read/write parity), C (malformed curve leftOut), E (scoped ParameterRow dimming)")
    }
}
