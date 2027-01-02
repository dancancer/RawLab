import Foundation
import RawLabKit
import RawLabNative
import SwiftUI
import UIKit

@MainActor
enum ToneCurveUIChecks {
    private static func check(_ condition: Bool, _ message: String, line: Int = #line) {
        guard condition else {
            fputs("FAIL (ToneCurveUIChecks:\(line)): \(message)\n", stderr)
            exit(1)
        }
        print("PASS: \(message)")
    }

    private static func enableAccessibilityTree() {
        typealias Setter = @convention(c) (Int32) -> Void
        let lib = dlopen("/usr/lib/libAccessibility.dylib", RTLD_NOW)
        guard let symbol = dlsym(lib, "_AXSSetAutomationEnabled") else {
            check(false, "libAccessibility _AXSSetAutomationEnabled missing")
            return
        }
        unsafeBitCast(symbol, to: Setter.self)(1)
    }

    private static func findPointInputViews(_ root: UIView) -> [ToneCurveInputView] {
        (root as? ToneCurveInputView).map { [$0] } ?? root.subviews.flatMap(findPointInputViews)
    }

    private static func findParametricInputViews(_ root: UIView) -> [ToneCurveParametricInputView] {
        (root as? ToneCurveParametricInputView).map { [$0] } ?? root.subviews.flatMap(findParametricInputViews)
    }

    private static func findAXElement(_ id: String, in root: NSObject) -> NSObject? {
        if root.responds(to: Selector(("accessibilityIdentifier"))),
           root.value(forKey: "accessibilityIdentifier") as? String == id {
            return root
        }
        var children = (root.accessibilityElements ?? []).compactMap { $0 as? NSObject }
        if children.isEmpty, root.accessibilityElementCount() != NSNotFound, root.accessibilityElementCount() > 0 {
            children = (0..<root.accessibilityElementCount()).compactMap { root.accessibilityElement(at: $0) as? NSObject }
        }
        children += (root as? UIView)?.subviews ?? []
        return children.lazy.compactMap { findAXElement(id, in: $0) }.first
    }

    private static func viewPoint(in view: UIView, x: Double, y: Double) -> CGPoint {
        let inset = ToneCurveCanvas.plotInset
        return CGPoint(
            x: inset + x * (view.bounds.width - inset * 2),
            y: inset + (1.0 - y) * (view.bounds.height - inset * 2)
        )
    }

    private static func invokeUIAction(_ action: UIAction) {
        typealias HandlerBlock = @convention(block) (UIAction) -> Void
        guard action.responds(to: Selector(("handler"))),
              let raw = action.value(forKey: "handler") else {
            // Fallback via performWithSender:target: on UIMenuElement
            let sel = NSSelectorFromString("performWithSender:target:")
            if action.responds(to: sel) {
                _ = action.perform(sel, with: nil, with: nil)
                return
            }
            check(false, "Unable to invoke UIAction \(action.title)")
            return
        }
        let block = unsafeBitCast(raw as AnyObject, to: HandlerBlock.self)
        block(action)
    }

    private static func invokeAXCustomAction(_ action: UIAccessibilityCustomAction) {
        if let handler = action.actionHandler {
            _ = handler(action)
        } else if let target = action.target {
            _ = (target as AnyObject).perform(action.selector, with: action)
        } else {
            check(false, "UIAccessibilityCustomAction '\(action.name)' missing handler and target")
        }
    }

    static func run() {
        enableAccessibilityTree()
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 393, height: 852))
        window.isHidden = false
        defer {
            window.rootViewController = nil
            window.isHidden = true
            UserDefaults.standard.removeObject(forKey: L10n.preferenceKey)
        }

        // 1. 顶栏 7 个图标按钮在 320pt（SE 窄屏）、336pt（iPad 侧栏）、375pt、393pt 下均单行不换行、不重叠且每个 >= 44x44pt；
        //    同时校验 iPhone SE 矮屏（320x548 与 375x647）下整张正方形曲线图无需滚动完整可见，且照片高度 >= 屏幕四成。
        let expectedKeys = ["target", "parametric", "rgb", "red", "green", "blue", "reset"]
        for (w, totalH, side, label) in [
            (CGFloat(320), CGFloat(548), false, "SE-1st-320x548"),
            (CGFloat(375), CGFloat(647), false, "SE-3rd-375x647"),
            (CGFloat(393), CGFloat(759), false, "iPhone16-393x759"),
            (CGFloat(336), CGFloat(834), true, "iPad-Side-336x834"),
        ] {
            let panelBudget = CGFloat(EditorLayoutPolicy.curvePanelHeightBudget(
                totalHeight: totalH,
                side: side,
                accessibility: false
            ))
            if !side {
                let photoHeight = totalH - panelBudget - 50
                check(photoHeight >= totalH * 0.40,
                      "\(label): photo keeps >= 40% of workspace height (\(photoHeight) / \(totalH))")
            }
            var settings = ToneCurveSettings()
            var legacy = 0.0
            var targetOn = false
            var frames: [String: CGRect] = [:]
            let panelView = ScrollView(.vertical) {
                IOSToneCurveControls(
                    settings: Binding(get: { settings }, set: { settings = $0 }),
                    legacy: Binding(get: { legacy }, set: { legacy = $0 }),
                    onEditingChanged: { _ in },
                    onCancelled: {},
                    targetEnabled: Binding(get: { targetOn }, set: { targetOn = $0 }),
                    onHeaderFrames: { frames = $0 }
                )
                .environment(\.editorPanelAvailableWidth, w)
                .environment(\.editorPanelMaxHeight, panelBudget)
                .frame(width: w)
            }
            .ignoresSafeArea()

            let host = UIHostingController(rootView: panelView)
            window.frame = CGRect(x: 0, y: 0, width: w, height: totalH)
            window.rootViewController = host
            host.view.frame = CGRect(x: 0, y: 0, width: w, height: panelBudget)
            host.view.layoutIfNeeded()
            RunLoop.main.run(until: Date().addingTimeInterval(0.06))

            check(Set(expectedKeys).isSubset(of: Set(frames.keys)),
                  "\(label): all 7 header icon buttons reported frames")
            let minY = frames["target"]?.minY ?? 0
            var sortedRects: [CGRect] = []
            for key in expectedKeys {
                let rect = frames[key] ?? .zero
                check(rect.width.rounded() >= 44 && rect.height.rounded() >= 44,
                      "\(label): header icon '\(key)' >= 44x44pt (\(rect.size))")
                check(abs(rect.minY - minY) <= 1.5,
                      "\(label): header icon '\(key)' stays on single row without wrapping")
                check(rect.minX >= -0.5 && rect.maxX <= w + 0.5,
                      "\(label): header icon '\(key)' fits within \(w)pt container (\(rect))")
                sortedRects.append(rect)
            }
            sortedRects.sort { $0.minX < $1.minX }
            for i in 1..<sortedRects.count {
                check(sortedRects[i].minX >= sortedRects[i - 1].maxX - 0.5,
                      "\(label): adjacent header icons do not overlap (\(sortedRects[i - 1]) vs \(sortedRects[i]))")
            }

            let pointViews = findPointInputViews(host.view)
            check(pointViews.count == 1, "\(label): mounts single ToneCurveInputView")
            let graphBounds = pointViews[0].bounds
            check(abs(graphBounds.width - graphBounds.height) < 0.5 && graphBounds.width > 194,
                  "\(label): curve graph is 1:1 square and larger than legacy 194pt (\(graphBounds.size))")
            let graphInPanel = pointViews[0].convert(graphBounds, to: host.view)
            check(graphInPanel.minY >= -0.5 && graphInPanel.maxY <= panelBudget + 1.0,
                  "\(label): entire square curve graph (\(graphInPanel.minY)...\(graphInPanel.maxY)pt) fits inside panel height (\(panelBudget)pt) without scrolling")
        }

        // 2. UIKit 点曲线交互：20pt 触控容差、UIScrollView 防跟滚、外接键盘 1/255 与 Shift 10/255、中途 Option/Shift 0.25x 切速、长按菜单不预先加点
        let inputView = ToneCurveInputView(frame: CGRect(x: 0, y: 0, width: 280, height: 280))
        let scrollView = UIScrollView(frame: CGRect(x: 0, y: 0, width: 320, height: 300))
        scrollView.contentSize = CGSize(width: 320, height: 700)
        scrollView.addSubview(inputView)
        window.frame = CGRect(x: 0, y: 0, width: 320, height: 480)
        let bareVC = UIViewController()
        bareVC.view.addSubview(scrollView)
        window.rootViewController = bareVC
        bareVC.view.layoutIfNeeded()

        let curvePan = inputView.gestureRecognizers?.compactMap { $0 as? ToneCurvePanGestureRecognizer }.first
        check(curvePan != nil && inputView.gestureRecognizer(curvePan!, shouldBeRequiredToFailBy: scrollView.panGestureRecognizer),
              "ToneCurvePanGestureRecognizer blocks enclosing UIScrollView from scrolling while dragging curve")
        let expectedTol = Double(20.0 / (280.0 - 28.0))
        check(abs(inputView.hitTolerance.0 - expectedTol) < 1e-9 && abs(inputView.hitTolerance.1 - expectedTol) < 1e-9,
              "UIKit ToneCurveInputView uses 20pt touch hit radius")

        var curve = ToneCurveSettings.identity.inserting(x: 0.5, y: 0.5)
        var selected: Int? = 1
        var commits = 0
        var resetOneCount = 0
        var resetAllCount = 0
        func configurePoint(scope: String = "ios-point") {
            inputView.session.configure(.init(
                read: { curve },
                selected: selected,
                scope: scope,
                fine: false,
                enabled: true,
                evaluateY: { c, x in c.sampledPointCurveValue(at: x, channel: .rgb) },
                isCurrent: { true },
                prepare: { true },
                begin: { true },
                select: { selected = $0 },
                change: { curve = $0 },
                end: { commits += 1 },
                cancel: {}
            ))
            inputView.menuActions = ToneCurvePointMenuActions(
                canResetChannel: { !curve.master.isIdentity },
                onResetChannel: { resetOneCount += 1; curve = .identity; selected = nil },
                canResetAll: { true },
                onResetAll: { resetAllCount += 1; curve = ToneCurveSettings(); selected = nil }
            )
        }
        configurePoint()
        _ = inputView.becomeFirstResponder()
        check(inputView.handleKeyPress(.keyboardUpArrow), "iPad Up arrow key handled")
        configurePoint()
        check(inputView.handleKeyPress(.keyboardUpArrow), "2nd iPad Up arrow key handled")
        configurePoint()
        check(inputView.handleKeyPress(.keyboardUpArrow, modifierFlags: [.shift]), "iPad Shift+Up arrow key handled")
        check(commits == 3 && abs(curve.points[1].y - (0.5 + 12.0 / 255.0)) < 1e-12,
              "iPad keyboard arrow nudges step 1/255 normal and 10/255 with Shift")

        // 未选中任何点时按 Delete 无动作
        selected = nil
        configurePoint(scope: "ios-no-sel")
        _ = inputView.handleKeyPress(.keyboardDeleteOrBackspace)
        check(commits == 3 && curve.points.count == 3, "iPad Delete key without selection is a no-op")

        // 中途按下/松开 Option 硬件修饰键：切换 0.25x 慢速，不取消拖动也不跳变
        curve = ToneCurveSettings.identity.inserting(x: 0.4, y: 0.4)
        selected = 1
        var cancels = 0
        var beforeDrag = curve
        inputView.session.configure(.init(
            read: { curve }, selected: selected, scope: "ios-fine-mid", fine: false, enabled: true,
            isCurrent: { true }, prepare: { true }, begin: { beforeDrag = curve; return true },
            select: { selected = $0 }, change: { curve = $0 }, end: {},
            cancel: { curve = beforeDrag; cancels += 1 }
        ))
        _ = inputView.session.begin(x: 0.4, y: 0.4, toleranceX: expectedTol, toleranceY: expectedTol)
        inputView.session.move(x: 0.5, y: 0.6)
        inputView.setHardwareModifiers([.alternate])
        check(inputView.session.isActive && cancels == 0 && abs(curve.points[1].y - 0.6) < 1e-9,
              "Pressing Option mid-drag on iPad neither cancels nor jumps")
        inputView.session.move(x: 0.5, y: 0.8)
        check(abs(curve.points[1].y - 0.65) < 1e-9, "Holding Option mid-drag moves at 0.25x speed")
        inputView.setHardwareModifiers([])
        inputView.session.move(x: 0.5, y: 0.75)
        inputView.session.end()
        check(cancels == 0 && abs(curve.points[1].y - 0.60) < 1e-9,
              "Releasing Option mid-drag resumes 1x speed cleanly")

        // 长按空白处构建菜单：绝不预先加点或改动曲线；删除控制点禁用；长按中间点时删除控制点可用并可执行
        curve = ToneCurveSettings.identity.inserting(x: 0.3, y: 0.35).inserting(x: 0.7, y: 0.75)
        selected = nil
        configurePoint(scope: "ios-menu")
        let beforeMenuCurve = curve
        guard let emptyMenu = inputView.buildContextMenu(at: viewPoint(in: inputView, x: 0.52, y: 0.15)),
              let emptyActions = emptyMenu.children as? [UIAction], emptyActions.count == 3 else {
            check(false, "Point curve long-press menu exposes 3 UIActions")
            return
        }
        check(curve == beforeMenuCurve, "Long-pressing empty curve area must NOT pre-add a point or modify values")
        check(emptyActions[0].attributes.contains(.disabled) &&
              !emptyActions[1].attributes.contains(.disabled) &&
              !emptyActions[2].attributes.contains(.disabled),
              "Long-press on empty area disables Delete Control Point while enabling Reset options")

        guard let hitMenu = inputView.buildContextMenu(at: viewPoint(in: inputView, x: 0.3, y: 0.35)),
              let hitActions = hitMenu.children as? [UIAction] else {
            check(false, "Point curve long-press on interior point builds menu")
            return
        }
        check(!hitActions[0].attributes.contains(.disabled) && selected == 1,
              "Long-pressing within 20pt of interior point selects it and enables Delete Control Point")
        invokeUIAction(hitActions[0])
        check(curve.points.count == 3 && abs(curve.points[1].x - 0.7) < 1e-12,
              "Choosing Delete Control Point removes the hit interior point")
        invokeUIAction(hitActions[1])
        check(resetOneCount == 1 && curve == .identity, "Choosing Reset This Curve invokes channel reset")

        // 3. UIKit 参数曲线输入：挂载 ToneCurveParametricInputView、20pt 分割点命中、长按三项重置菜单与键盘微调分割点
        var hostedCurve = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.58), .init(x: 1, y: 1)],
            parametric: ToneCurveParametric(darks: -20, splitShadow: 0.22)
        )
        var hostedSelPt: Int? = nil
        var hostedSelSplit: ToneCurveParametricSplit? = .shadow
        var resetBandsCount = 0
        var resetSplitsCount = 0
        var resetParamChannelCount = 0
        var resetGlobalAllCount = 0
        let paramHost = UIHostingController(rootView: ToneCurveCanvas(
            value: Binding(get: { hostedCurve }, set: { hostedCurve = $0 }),
            selectedPoint: Binding(get: { hostedSelPt }, set: { hostedSelPt = $0 }),
            scope: "ios-param-host",
            channel: .rgb,
            showSplitMarkers: true,
            allowsPointEditing: false,
            allowsParametricEditing: true,
            selectedSplit: Binding(get: { hostedSelSplit }, set: { hostedSelSplit = $0 }),
            accessibilityStrings: .iosDefault,
            canResetChannel: { !hostedCurve.parametric.isDefault },
            onResetChannel: { resetParamChannelCount += 1 },
            canResetAll: { true },
            onResetAll: { resetGlobalAllCount += 1 },
            onResetParametricBands: { resetBandsCount += 1 },
            onResetParametricSplits: { resetSplitsCount += 1 }
        ).frame(width: 260, height: 260).ignoresSafeArea())
        window.rootViewController = paramHost
        paramHost.view.frame = CGRect(x: 0, y: 0, width: 260, height: 260)
        paramHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))

        let paramViews = findParametricInputViews(paramHost.view)
        check(findPointInputViews(paramHost.view).isEmpty && paramViews.count == 1,
              "iOS parametric ToneCurveCanvas mounts ToneCurveParametricInputView")
        let pView = paramViews[0]
        let pTol = Double(20.0 / (260.0 - 28.0))
        check(abs(pView.splitHitGeometry.toleranceX - pTol) < 1e-9 && abs(pView.splitHitGeometry.maxY - pTol) < 1e-9,
              "iOS ToneCurveParametricInputView uses 20pt split triangle hit radius")
        check(pView.handleKeyPress(.keyboardRightArrow) && abs(hostedCurve.parametric.splitShadow - 0.23) < 1e-9,
              "iPad Right arrow nudges selected parametric split triangle by +1%")
        check(pView.handleKeyPress(.keyboardRightArrow, modifierFlags: [.shift]) &&
              abs(hostedCurve.parametric.splitShadow - 0.28) < 1e-9,
              "iPad Shift+Right arrow nudges selected parametric split triangle by +5%")

        let beforeParamMenu = hostedCurve.parametric
        guard let paramMenu = pView.buildContextMenu(at: viewPoint(in: pView, x: 0.4, y: 0.5)),
              let paramActions = paramMenu.children as? [UIAction], paramActions.count == 3 else {
            check(false, "Parametric curve long-press menu exposes 3 reset actions")
            return
        }
        check(hostedCurve.parametric == beforeParamMenu,
              "Long-pressing parametric graph does NOT pre-modify band or split values")
        invokeUIAction(paramActions[0])
        invokeUIAction(paramActions[1])
        invokeUIAction(paramActions[2])
        check(resetBandsCount == 1 && resetSplitsCount == 1 &&
              resetParamChannelCount == 1 && resetGlobalAllCount == 0,
              "Parametric long-press menu 'Reset All' invokes channel reset without triggering global Reset All Curves")

        // 真实 IOSToneCurveControls 验证：白色点曲线、红色曲线、参数曲线同时改过时，参数曲线菜单点“全部重置”只重置参数曲线，点曲线与红色原样保留
        let expectedWhite = ToneCurveShape(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.62), .init(x: 1, y: 1)]
        )
        let expectedRed = ToneCurveShape(
            mode: .custom,
            points: [.init(x: 0, y: 0.04), .init(x: 0.6, y: 0.72), .init(x: 1, y: 0.96)]
        )
        var multiSettings = ToneCurveSettings()
            .replacing(.rgb, with: expectedWhite)
            .replacing(.red, with: expectedRed)
        multiSettings.parametric = ToneCurveParametric(highlights: -15, darks: -24, splitShadow: 0.21)
        let multiHost = UIHostingController(
            rootView: IOSToneCurveControls(
                settings: Binding(get: { multiSettings }, set: { multiSettings = $0 }),
                legacy: .constant(0),
                onEditingChanged: { _ in },
                onCancelled: {},
                initialTabOverride: .parametric
            )
            .frame(width: 375)
            .ignoresSafeArea()
        )
        window.rootViewController = multiHost
        multiHost.view.frame = CGRect(x: 0, y: 0, width: 375, height: 640)
        multiHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))
        let multiParamViews = findParametricInputViews(multiHost.view)
        check(multiParamViews.count == 1, "IOSToneCurveControls parametric tab mounts ToneCurveParametricInputView")
        guard let multiMenu = multiParamViews[0].buildContextMenu(at: viewPoint(in: multiParamViews[0], x: 0.4, y: 0.5)),
              let multiActions = multiMenu.children as? [UIAction], multiActions.count == 3 else {
            check(false, "IOSToneCurveControls parametric menu exposes 3 UIActions")
            return
        }
        check(!multiActions[2].attributes.contains(.disabled),
              "Parametric menu 'Reset All' is enabled while parametric curve is modified")
        invokeUIAction(multiActions[2])
        check(multiSettings.parametric == ToneCurveParametric() &&
              multiSettings.shape(.rgb) == expectedWhite &&
              multiSettings.shape(.red) == expectedRed,
              "Choosing 'Reset All' from iPhone parametric menu resets ONLY parametric curve and preserves white & red curves")

        // Restore paramHost for the VoiceOver parametric split checks below
        window.rootViewController = paramHost
        paramHost.view.frame = CGRect(x: 0, y: 0, width: 260, height: 260)
        paramHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.04))

        // 4. 读屏（VoiceOver）操作验证：点曲线的“下一个控制点 / 上一个控制点 / 添加控制点（最大空当不跳变） / 删除控制点”，
        //    以及参数曲线底边三个分割小三角的独立可调无障碍元素
        guard let splitShadowAX = findAXElement("curve.parametric.split.shadow", in: paramHost.view),
              let splitMidAX = findAXElement("curve.parametric.split.midtone", in: paramHost.view),
              let splitHighAX = findAXElement("curve.parametric.split.highlight", in: paramHost.view) else {
            check(false, "VoiceOver finds all 3 parametric split triangle accessibility elements")
            return
        }
        check(splitShadowAX.accessibilityTraits.contains(.adjustable) &&
              splitMidAX.accessibilityTraits.contains(.adjustable) &&
              splitHighAX.accessibilityTraits.contains(.adjustable),
              "All 3 parametric split triangles expose .adjustable VoiceOver trait")
        let splitBeforeAX = hostedCurve.parametric.splitShadow
        splitShadowAX.accessibilityIncrement()
        RunLoop.main.run(until: Date().addingTimeInterval(0.03))
        check(abs(hostedCurve.parametric.splitShadow - (splitBeforeAX + 0.01)) < 1e-9,
              "VoiceOver accessibilityIncrement adjusts shadow split triangle by +1%")

        var voSettings = ToneCurveSettings()
        var voLegacy = 0.0
        let voHost = UIHostingController(rootView: IOSToneCurveControls(
            settings: Binding(get: { voSettings }, set: { voSettings = $0 }),
            legacy: Binding(get: { voLegacy }, set: { voLegacy = $0 }),
            onEditingChanged: { _ in },
            onCancelled: {}
        ).frame(width: 375).ignoresSafeArea())
        window.rootViewController = voHost
        voHost.view.frame = CGRect(x: 0, y: 0, width: 375, height: 500)
        voHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))

        // 初始直线无选中点时，“输入 / 输出”数值框置灰显示 —
        let xReadoutBefore = findAXElement("curve.value.x.value", in: voHost.view)
        check(xReadoutBefore?.accessibilityValue == "—",
              "Unselected straight line dims Input readout to — (got \(String(describing: xReadoutBefore?.accessibilityValue)))")

        guard let canvasAX = findAXElement("curve.canvas", in: voHost.view) else {
            check(false, "VoiceOver finds curve.canvas in IOSToneCurveControls")
            return
        }
        let actionNames = Set((canvasAX.accessibilityCustomActions ?? []).map(\.name))
        check(actionNames.contains(L10n.text("下一个控制点")) &&
              actionNames.contains(L10n.text("上一个控制点")) &&
              actionNames.contains(L10n.text("添加控制点")) &&
              !actionNames.contains(L10n.text("删除控制点")),
              "VoiceOver exposes Next/Previous/Add point actions and hides Delete when no interior point is selected")

        if let addAction = canvasAX.accessibilityCustomActions?.first(where: { $0.name == L10n.text("添加控制点") }) {
            invokeAXCustomAction(addAction)
        }
        voHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))
        check(voSettings.mode == .custom && voSettings.points.count == 3 &&
              abs(voSettings.points[1].x - 0.5) < 1e-12 && abs(voSettings.points[1].y - 0.5) < 1e-12,
              "VoiceOver Add Control Point inserts at largest gap midpoint on curve without jumping")

        if let xEditable = findAXElement("curve.value.x.value", in: voHost.view) {
            check(xEditable.accessibilityValue == "128" && xEditable.accessibilityTraits.contains(.adjustable),
                  "Selected point activates editable 0–255 Input value box (\(String(describing: xEditable.accessibilityValue)))")
            xEditable.accessibilityIncrement()
            RunLoop.main.run(until: Date().addingTimeInterval(0.03))
            check(Int((voSettings.points[1].x * 255.0).rounded()) == 129,
                  "VoiceOver increment on Input box steps point X by +1 in 0–255")
        }

        if let updatedCanvasAX = findAXElement("curve.canvas", in: voHost.view),
           let delAction = updatedCanvasAX.accessibilityCustomActions?.first(where: { $0.name == L10n.text("删除控制点") }) {
            invokeAXCustomAction(delAction)
        }
        voHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(voSettings.mode == .legacy && voSettings.points.isEmpty,
              "VoiceOver Delete Control Point removes interior point and collapses identity back to default legacy")

        // 5. 德文 + 320pt 窄屏 + 大字号：不截断、不溢出宽度，白点曲线预设与“仅作用于明度”自动折成两行
        UserDefaults.standard.set("de", forKey: L10n.preferenceKey)
        var deSettings = ToneCurveSettings().replacing(.rgb, with: ToneCurvePointPreset.mediumContrastShape)
        let deHost = UIHostingController(
            rootView: IOSToneCurveControls(
                settings: Binding(get: { deSettings }, set: { deSettings = $0 }),
                legacy: .constant(0),
                onEditingChanged: { _ in },
                onCancelled: {}
            )
            .environment(\.locale, Locale(identifier: "de"))
            .environment(\.dynamicTypeSize, .xxxLarge)
            .environment(\.editorPanelAvailableWidth, 320)
            .frame(width: 320)
            .ignoresSafeArea()
        )
        window.frame = CGRect(x: 0, y: 0, width: 320, height: 800)
        window.rootViewController = deHost
        deHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 700)
        deHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))
        let deFit = deHost.sizeThatFits(in: CGSize(width: 320, height: 2000))
        check(deFit.width <= 321 && deFit.height > 360,
              "German 320pt XXXL Dynamic Type lays out cleanly within 320pt width (\(deFit))")
        let presetAX = findAXElement("curve.preset", in: deHost.view)
        check(presetAX?.accessibilityValue == L10n.text("中对比度") && L10n.text("中对比度") == "Mittlerer Kontrast",
              "German preset dropdown reads 'Mittlerer Kontrast'")
        UserDefaults.standard.removeObject(forKey: L10n.preferenceKey)

        // 6. 局部蒙版共用的 IOSLocalMaskToneCurveEditor：正方形尺寸、无顶栏通道图标、0–255 输入输出与读屏插点/删点一致
        var maskShape = ToneCurveShape()
        let maskHost = UIHostingController(
            rootView: IOSLocalMaskToneCurveEditor(
                layerID: "mask-layer-1",
                shape: maskShape,
                onEditingChanged: { _ in },
                onUpdateShape: { maskShape = $0 }
            )
            .environment(\.editorPanelAvailableWidth, 375)
            .frame(width: 375)
            .ignoresSafeArea()
        )
        window.frame = CGRect(x: 0, y: 0, width: 375, height: 500)
        window.rootViewController = maskHost
        maskHost.view.frame = CGRect(x: 0, y: 0, width: 375, height: 440)
        maskHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.06))

        let maskPtViews = findPointInputViews(maskHost.view)
        check(maskPtViews.count == 1 && abs(maskPtViews[0].bounds.width - 340) < 0.5 &&
              abs(maskPtViews[0].bounds.height - 340) < 0.5,
              "IOSLocalMaskToneCurveEditor renders 340x340 square point curve at 375pt panel width")
        check(findAXElement("curve.channel.rgb", in: maskHost.view) == nil &&
              findAXElement("curve.tab.parametric", in: maskHost.view) == nil,
              "IOSLocalMaskToneCurveEditor omits top channel/parametric header icons")
        check(findAXElement("curve.value.x.value", in: maskHost.view)?.accessibilityValue == "—",
              "IOSLocalMaskToneCurveEditor dims Input readout to — when unselected")
        if let maskCanvasAX = findAXElement("curve.canvas", in: maskHost.view),
           let addMaskPt = maskCanvasAX.accessibilityCustomActions?.first(where: { $0.name == L10n.text("添加控制点") }) {
            invokeAXCustomAction(addMaskPt)
        }
        // Re-render host with updated maskShape value
        window.rootViewController = UIHostingController(
            rootView: IOSLocalMaskToneCurveEditor(
                layerID: "mask-layer-1",
                shape: maskShape,
                onEditingChanged: { _ in },
                onUpdateShape: { maskShape = $0 }
            )
            .environment(\.editorPanelAvailableWidth, 375)
            .frame(width: 375)
            .ignoresSafeArea()
        )
        window.rootViewController?.view.frame = CGRect(x: 0, y: 0, width: 375, height: 440)
        window.rootViewController?.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(maskShape.mode == .custom && maskShape.points.count == 3 &&
              abs(maskShape.points[1].x - 0.5) < 1e-12 && abs(maskShape.points[1].y - 0.5) < 1e-12,
              "IOSLocalMaskToneCurveEditor VoiceOver Add Control Point updates layer toneCurve without jumping")
    }
}
