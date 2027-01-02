import RawLabKit
import SwiftUI

/// 顶部曲线切换栏图标类型（供 Mac 及后续 iOS 曲线面板共用）。
enum ToneCurveHeaderIconKind: Equatable {
    case parametric
    case pointRGB
    case channelRed
    case channelGreen
    case channelBlue
}

/// 绘制曲线顶部切换栏的矢量小图标（深色样式，红绿蓝用实心小圆点区分）。
struct ToneCurveHeaderIconGlyph: View, Equatable {
    let kind: ToneCurveHeaderIconKind
    var isSelected: Bool = false

    var body: some View {
        switch kind {
        case .parametric:
            Canvas { context, size in
                let w = size.width, h = size.height
                let pad: CGFloat = 2.0
                let rect = CGRect(x: pad, y: pad, width: w - pad * 2, height: h - pad * 2)
                var shade = Path()
                shade.move(to: CGPoint(x: rect.minX, y: rect.maxY))
                shade.addCurve(
                    to: CGPoint(x: rect.maxX, y: rect.minY),
                    control1: CGPoint(x: rect.minX + rect.width * 0.42, y: rect.maxY + rect.height * 0.16),
                    control2: CGPoint(x: rect.minX + rect.width * 0.58, y: rect.minY - rect.height * 0.16)
                )
                shade.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
                shade.closeSubpath()
                context.fill(shade, with: .color((isSelected ? Color.yellow : Color.white).opacity(0.24)))

                var diag = Path()
                diag.move(to: CGPoint(x: rect.minX, y: rect.maxY))
                diag.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
                context.stroke(diag, with: .color(.white.opacity(0.32)), lineWidth: 1)

                var sCurve = Path()
                sCurve.move(to: CGPoint(x: rect.minX, y: rect.maxY))
                sCurve.addCurve(
                    to: CGPoint(x: rect.maxX, y: rect.minY),
                    control1: CGPoint(x: rect.minX + rect.width * 0.45, y: rect.maxY + rect.height * 0.12),
                    control2: CGPoint(x: rect.minX + rect.width * 0.55, y: rect.minY - rect.height * 0.12)
                )
                context.stroke(
                    sCurve,
                    with: .color(isSelected ? .white : Color(white: 0.86)),
                    style: StrokeStyle(lineWidth: 1.5, lineCap: .round)
                )
            }
            .frame(width: 15, height: 15)
        case .pointRGB:
            Canvas { context, size in
                let w = size.width, h = size.height
                let pad: CGFloat = 2.0
                let rect = CGRect(x: pad, y: pad, width: w - pad * 2, height: h - pad * 2)
                var curve = Path()
                curve.move(to: CGPoint(x: rect.minX, y: rect.maxY))
                curve.addQuadCurve(
                    to: CGPoint(x: rect.maxX, y: rect.minY),
                    control: CGPoint(x: rect.minX + rect.width * 0.34, y: rect.minY + rect.height * 0.28)
                )
                context.stroke(
                    curve,
                    with: .color(isSelected ? .white : Color(white: 0.86)),
                    style: StrokeStyle(lineWidth: 1.5, lineCap: .round)
                )
                let pt = CGPoint(x: rect.minX + rect.width * 0.44, y: rect.minY + rect.height * 0.39)
                let dot = Path(ellipseIn: CGRect(x: pt.x - 2.4, y: pt.y - 2.4, width: 4.8, height: 4.8))
                context.fill(dot, with: .color(.white))
                context.stroke(dot, with: .color(.black.opacity(0.8)), lineWidth: 0.8)
            }
            .frame(width: 15, height: 15)
        case .channelRed:
            Circle()
                .fill(Color(red: 0.92, green: 0.32, blue: 0.30))
                .frame(width: 10, height: 10)
        case .channelGreen:
            Circle()
                .fill(Color(red: 0.32, green: 0.80, blue: 0.40))
                .frame(width: 10, height: 10)
        case .channelBlue:
            Circle()
                .fill(Color(red: 0.34, green: 0.58, blue: 0.96))
                .frame(width: 10, height: 10)
        }
    }
}

/// HDR 编辑模式下画布底部的曝光档位刻度（−8 EV / 0 EV 参考白 / +8 EV）。
struct ToneCurveHDRExposureAxis: View {
    var body: some View {
        HStack(alignment: .top, spacing: 6) {
            Text(verbatim: "−8 EV")
            VStack(spacing: 0) {
                Text(verbatim: "0 EV")
                Text(L10n.text("参考白"))
            }
            .multilineTextAlignment(.center)
            .frame(maxWidth: .infinity)
            Text(verbatim: "+8 EV")
        }
        .font(.caption2)
        .foregroundStyle(.secondary)
        .padding(.horizontal, ToneCurveCanvas.plotInset)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("curve.hdr.ev-axis")
    }
}

struct ToneCurvePointMenuActions {
    var canResetChannel: () -> Bool = { false }
    var onResetChannel: (() -> Void)? = nil
    var canResetAll: () -> Bool = { false }
    var onResetAll: (() -> Void)? = nil
}

struct ToneCurveParametricMenuActions {
    var canResetBands: () -> Bool = { false }
    var onResetBands: (() -> Void)? = nil
    var canResetSplits: () -> Bool = { false }
    var onResetSplits: (() -> Void)? = nil
    var canResetAll: () -> Bool = { false }
    var onResetAll: (() -> Void)? = nil
}

/// 红/绿/蓝分通道图的左上本色与右下补色淡淡提示层（红对青、绿对洋红、蓝对黄）。
struct ToneCurveChannelCornerTint: View, Equatable {
    let channel: ToneCurveChannel
    let inset: CGFloat

    private var colorPair: (topLeft: Color, bottomRight: Color)? {
        switch channel {
        case .rgb:
            return nil
        case .red:
            return (Color(red: 0.92, green: 0.28, blue: 0.26), Color(red: 0.20, green: 0.78, blue: 0.84))
        case .green:
            return (Color(red: 0.26, green: 0.82, blue: 0.36), Color(red: 0.86, green: 0.28, blue: 0.78))
        case .blue:
            return (Color(red: 0.28, green: 0.52, blue: 0.96), Color(red: 0.92, green: 0.80, blue: 0.22))
        }
    }

    var body: some View {
        Canvas { context, size in
            guard let pair = colorPair else { return }
            let rect = CGRect(origin: .zero, size: size).insetBy(dx: inset, dy: inset)
            guard rect.width > 0, rect.height > 0 else { return }
            var upperTri = Path()
            upperTri.move(to: CGPoint(x: rect.minX, y: rect.minY))
            upperTri.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
            upperTri.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            upperTri.closeSubpath()
            context.fill(
                upperTri,
                with: .linearGradient(
                    Gradient(colors: [pair.topLeft.opacity(0.16), .clear]),
                    startPoint: CGPoint(x: rect.minX, y: rect.minY),
                    endPoint: CGPoint(x: rect.midX, y: rect.midY)
                )
            )
            var lowerTri = Path()
            lowerTri.move(to: CGPoint(x: rect.maxX, y: rect.maxY))
            lowerTri.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            lowerTri.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
            lowerTri.closeSubpath()
            context.fill(
                lowerTri,
                with: .linearGradient(
                    Gradient(colors: [pair.bottomRight.opacity(0.16), .clear]),
                    startPoint: CGPoint(x: rect.maxX, y: rect.maxY),
                    endPoint: CGPoint(x: rect.midX, y: rect.midY)
                )
            )
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

#if canImport(UIKit)
import UIKit

struct ToneCurveInput: UIViewRepresentable {
    let configuration: ToneCurveInputConfiguration
    var menuActions = ToneCurvePointMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    func makeUIView(context: Context) -> ToneCurveInputView { ToneCurveInputView() }
    func updateUIView(_ view: ToneCurveInputView, context: Context) { view.session.configure(configuration) }
    static func dismantleUIView(_ view: ToneCurveInputView, coordinator: ()) { view.session.cancel(deferred: true) }
}

private final class ToneCurvePanGestureRecognizer: UIPanGestureRecognizer {
    private(set) var initialLocation: CGPoint?
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        if initialLocation == nil, let touch = touches.first { initialLocation = touch.location(in: view) }
        super.touchesBegan(touches, with: event)
    }
    override func reset() { super.reset(); initialLocation = nil }
}

final class ToneCurveInputView: UIView {
    let session = ToneCurveInputSession()
    private let keyboardlessInput = UIView(frame: .zero)
    override var canBecomeFirstResponder: Bool { true }
    override var inputView: UIView? { keyboardlessInput }
    override var isHidden: Bool { didSet { if isHidden { session.cancel() } } }
    override func resignFirstResponder() -> Bool { session.cancel(); return super.resignFirstResponder() }
    override func didMoveToWindow() { super.didMoveToWindow(); if window == nil { session.cancel() } }
    override var keyCommands: [UIKeyCommand]? {
        [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(cancelled))]
    }
    override init(frame: CGRect) {
        super.init(frame: frame); backgroundColor = .clear
        let pan = ToneCurvePanGestureRecognizer(target: self, action: #selector(dragged(_:))); pan.maximumNumberOfTouches = 1
        addGestureRecognizer(pan); addGestureRecognizer(UITapGestureRecognizer(target: self, action: #selector(tapped(_:))))
        NotificationCenter.default.addObserver(self, selector: #selector(cancelled), name: UIApplication.willResignActiveNotification, object: nil)
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    deinit { NotificationCenter.default.removeObserver(self) }
    private func point(_ location: CGPoint) -> (Double, Double) {
        let inset = ToneCurveCanvas.plotInset
        return (
            Double((location.x - inset) / max(1, bounds.width - inset * 2)),
            Double(1 - (location.y - inset) / max(1, bounds.height - inset * 2))
        )
    }
    private func begin(_ p: (Double, Double)) -> Bool {
        let inset = ToneCurveCanvas.plotInset
        return session.begin(
            x: p.0,
            y: p.1,
            toleranceX: Double(20 / max(1, bounds.width - inset * 2)),
            toleranceY: Double(20 / max(1, bounds.height - inset * 2))
        )
    }
    @objc private func tapped(_ recognizer: UITapGestureRecognizer) {
        if begin(point(recognizer.location(in: self))) { becomeFirstResponder(); session.end() }
    }
    @objc private func dragged(_ recognizer: ToneCurvePanGestureRecognizer) {
        let p = point(recognizer.location(in: self))
        switch recognizer.state {
        case .began:
            guard let origin = recognizer.initialLocation else { return }
            if begin(point(origin)) {
                becomeFirstResponder(); session.move(x: p.0, y: p.1)
            }
        case .changed: session.move(x: p.0, y: p.1)
        case .ended: session.move(x: p.0, y: p.1); session.end()
        case .cancelled, .failed: session.cancel()
        default: break
        }
    }
    @objc private func cancelled() { session.cancel() }
}
#else
import AppKit

struct ToneCurveInput: NSViewRepresentable {
    let configuration: ToneCurveInputConfiguration
    var menuActions = ToneCurvePointMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }

    func makeNSView(context: Context) -> ToneCurveInputView { ToneCurveInputView() }
    func updateNSView(_ view: ToneCurveInputView, context: Context) {
        view.session.configure(configuration)
        view.menuActions = menuActions
        view.onHoverX = onHoverX
    }
    static func dismantleNSView(_ view: ToneCurveInputView, coordinator: ()) {
        view.onHoverX(nil)
        view.session.cancel(deferred: true)
    }
}

final class ToneCurveInputView: NSView {
    let session = ToneCurveInputSession()
    var menuActions = ToneCurvePointMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    private var trackingArea: NSTrackingArea?
    private var pendingDeleteIndex: Int?

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override var mouseDownCanMoveWindow: Bool { false }
    override func resignFirstResponder() -> Bool { session.cancel(); return super.resignFirstResponder() }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window == nil {
            onHoverX(nil)
            session.cancel()
        }
    }
    override init(frame: NSRect) {
        super.init(frame: frame)
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(deactivated(_:)),
            name: NSWindow.didResignKeyNotification,
            object: nil
        )
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    deinit { NotificationCenter.default.removeObserver(self) }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let trackingArea { removeTrackingArea(trackingArea) }
        let area = NSTrackingArea(
            rect: bounds,
            options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
            owner: self
        )
        addTrackingArea(area)
        trackingArea = area
    }

    func normalizedPoint(_ event: NSEvent) -> (Double, Double) {
        let location = convert(event.locationInWindow, from: nil)
        let inset = ToneCurveCanvas.plotInset
        return (
            Double((location.x - inset) / max(1, bounds.width - inset * 2)),
            Double(1 - (location.y - inset) / max(1, bounds.height - inset * 2))
        )
    }

    var hitTolerance: (Double, Double) {
        let inset = ToneCurveCanvas.plotInset
        return (
            Double(12 / max(1, bounds.width - inset * 2)),
            Double(12 / max(1, bounds.height - inset * 2))
        )
    }

    private func isFineModifier(_ flags: NSEvent.ModifierFlags) -> Bool {
        flags.contains(.option) || flags.contains(.shift)
    }

    override func mouseMoved(with event: NSEvent) {
        let p = normalizedPoint(event)
        if p.0 >= 0 && p.0 <= 1 && p.1 >= 0 && p.1 <= 1 {
            onHoverX(p.0)
        } else {
            onHoverX(nil)
        }
    }

    override func mouseExited(with event: NSEvent) {
        if !session.isActive { onHoverX(nil) }
    }

    override func mouseDown(with event: NSEvent) {
        if event.modifierFlags.contains(.control) {
            session.cancel()
            super.mouseDown(with: event)
            return
        }
        let fine = isFineModifier(event.modifierFlags)
        let p = normalizedPoint(event), tol = hitTolerance
        if session.begin(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1, fine: fine) {
            window?.makeFirstResponder(self)
        }
    }

    override func rightMouseDown(with event: NSEvent) {
        session.cancel()
        super.rightMouseDown(with: event)
    }

    override func mouseDragged(with event: NSEvent) {
        let p = normalizedPoint(event)
        onHoverX(min(1.0, max(0.0, p.0)))
        session.move(x: p.0, y: p.1, fine: isFineModifier(event.modifierFlags))
    }

    override func mouseUp(with event: NSEvent) {
        let p = normalizedPoint(event)
        session.move(x: p.0, y: p.1, fine: isFineModifier(event.modifierFlags))
        session.end()
    }

    override func flagsChanged(with event: NSEvent) {
        if session.isActive {
            session.setFine(isFineModifier(event.modifierFlags))
        }
    }

    override func keyDown(with event: NSEvent) {
        if event.keyCode == 53 {
            if session.isActive { session.cancel() } else { super.keyDown(with: event) }
            return
        }
        if event.keyCode == 51 || event.keyCode == 117 {
            session.key(remove: true)
            window?.makeFirstResponder(self)
            return
        }
        if [123, 124, 125, 126].contains(event.keyCode) {
            session.key(
                horizontal: event.keyCode == 123 ? -1 : event.keyCode == 124 ? 1 : 0,
                vertical: event.keyCode == 125 ? -1 : event.keyCode == 126 ? 1 : 0,
                coarse: event.modifierFlags.contains(.shift)
            )
            window?.makeFirstResponder(self)
        } else {
            super.keyDown(with: event)
        }
    }

    override func menu(for event: NSEvent) -> NSMenu? {
        session.cancel()
        let p = normalizedPoint(event), tol = hitTolerance
        let hitInterior = session.hitInteriorPointIndex(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1)
        if let hitIdx = session.hitPointIndex(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1) {
            session.configuration?.select(hitIdx)
        }
        pendingDeleteIndex = hitInterior

        let menu = NSMenu(title: L10n.text("曲线"))
        menu.autoenablesItems = false

        let deleteItem = NSMenuItem(
            title: L10n.text("删除控制点"),
            action: #selector(deleteContextPoint),
            keyEquivalent: ""
        )
        deleteItem.target = self
        deleteItem.isEnabled = hitInterior != nil && (session.configuration?.enabled ?? false)
        menu.addItem(deleteItem)

        if menuActions.onResetChannel != nil {
            let resetOne = NSMenuItem(
                title: L10n.text("重置这条曲线"),
                action: #selector(resetChannelFromMenu),
                keyEquivalent: ""
            )
            resetOne.target = self
            resetOne.isEnabled = menuActions.canResetChannel() && (session.configuration?.enabled ?? false)
            menu.addItem(resetOne)
        }

        if menuActions.onResetAll != nil {
            let resetAll = NSMenuItem(
                title: L10n.text("重置全部曲线"),
                action: #selector(resetAllFromMenu),
                keyEquivalent: ""
            )
            resetAll.target = self
            resetAll.isEnabled = menuActions.canResetAll() && (session.configuration?.enabled ?? false)
            menu.addItem(resetAll)
        }

        return menu
    }

    @objc private func deleteContextPoint() {
        guard let idx = pendingDeleteIndex else { return }
        pendingDeleteIndex = nil
        if session.removePoint(index: idx) {
            window?.makeFirstResponder(self)
        }
    }

    @objc private func resetChannelFromMenu() { menuActions.onResetChannel?() }
    @objc private func resetAllFromMenu() { menuActions.onResetAll?() }

    @objc private func deactivated(_ notification: Notification) {
        if let source = notification.object as? NSWindow, source === window {
            onHoverX(nil)
            session.cancel()
        }
    }
}

struct ToneCurveParametricInput: NSViewRepresentable {
    let configuration: ToneCurveParametricInputConfiguration
    var menuActions = ToneCurveParametricMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    var onHoverBand: (ToneCurveParametricBand?) -> Void = { _ in }

    func makeNSView(context: Context) -> ToneCurveParametricInputView { ToneCurveParametricInputView() }
    func updateNSView(_ view: ToneCurveParametricInputView, context: Context) {
        view.session.configure(configuration)
        view.menuActions = menuActions
        view.onHoverX = onHoverX
        view.onHoverBand = onHoverBand
    }
    static func dismantleNSView(_ view: ToneCurveParametricInputView, coordinator: ()) {
        view.onHoverX(nil)
        view.onHoverBand(nil)
        view.session.cancel(deferred: true)
    }
}

final class ToneCurveParametricInputView: NSView {
    let session = ToneCurveParametricSession()
    var menuActions = ToneCurveParametricMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    var onHoverBand: (ToneCurveParametricBand?) -> Void = { _ in }
    private var trackingArea: NSTrackingArea?

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override var mouseDownCanMoveWindow: Bool { false }
    override func resignFirstResponder() -> Bool { session.cancel(); return super.resignFirstResponder() }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        if window == nil {
            onHoverX(nil)
            onHoverBand(nil)
            session.cancel()
        }
    }
    override init(frame: NSRect) {
        super.init(frame: frame)
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(deactivated(_:)),
            name: NSWindow.didResignKeyNotification,
            object: nil
        )
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    deinit { NotificationCenter.default.removeObserver(self) }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let trackingArea { removeTrackingArea(trackingArea) }
        let area = NSTrackingArea(
            rect: bounds,
            options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
            owner: self
        )
        addTrackingArea(area)
        trackingArea = area
    }

    func normalizedPoint(_ event: NSEvent) -> (Double, Double) {
        let location = convert(event.locationInWindow, from: nil)
        let inset = ToneCurveCanvas.plotInset
        return (
            Double((location.x - inset) / max(1, bounds.width - inset * 2)),
            Double(1 - (location.y - inset) / max(1, bounds.height - inset * 2))
        )
    }

    var splitHitGeometry: (toleranceX: Double, maxY: Double) {
        let inset = ToneCurveCanvas.plotInset
        return (
            Double(12 / max(1, bounds.width - inset * 2)),
            Double(12 / max(1, bounds.height - inset * 2))
        )
    }

    private func isFineModifier(_ flags: NSEvent.ModifierFlags) -> Bool {
        flags.contains(.option) || flags.contains(.shift)
    }

    override func mouseMoved(with event: NSEvent) {
        guard !session.isActive, let config = session.configuration else { return }
        let p = normalizedPoint(event)
        let hit = splitHitGeometry
        if session.hitSplit(x: p.0, y: p.1, toleranceX: hit.toleranceX, splitHitMaxY: hit.maxY) != nil {
            onHoverX(min(1.0, max(0.0, p.0)))
            onHoverBand(nil)
            return
        }
        if p.0 >= 0 && p.0 <= 1 && p.1 >= 0 && p.1 <= 1 {
            onHoverX(p.0)
            onHoverBand(config.read().band(at: p.0))
        } else {
            onHoverX(nil)
            onHoverBand(nil)
        }
    }

    override func mouseExited(with event: NSEvent) {
        if !session.isActive {
            onHoverX(nil)
            onHoverBand(nil)
        }
    }

    override func mouseDown(with event: NSEvent) {
        if event.modifierFlags.contains(.control) {
            session.cancel()
            super.mouseDown(with: event)
            return
        }
        let p = normalizedPoint(event)
        let hit = splitHitGeometry
        let fine = isFineModifier(event.modifierFlags)
        let started = session.begin(
            x: p.0,
            y: p.1,
            toleranceX: hit.toleranceX,
            splitHitMaxY: hit.maxY,
            fine: fine
        )
        window?.makeFirstResponder(self)
        if !started {
            mouseMoved(with: event)
        }
    }

    override func rightMouseDown(with event: NSEvent) {
        session.cancel()
        super.rightMouseDown(with: event)
    }

    override func mouseDragged(with event: NSEvent) {
        let p = normalizedPoint(event)
        onHoverX(min(1.0, max(0.0, p.0)))
        session.move(x: p.0, y: p.1, fine: isFineModifier(event.modifierFlags))
    }

    override func mouseUp(with event: NSEvent) {
        let p = normalizedPoint(event)
        session.move(x: p.0, y: p.1, fine: isFineModifier(event.modifierFlags))
        session.end()
        mouseMoved(with: event)
    }

    override func flagsChanged(with event: NSEvent) {
        if session.isActive {
            session.setFine(isFineModifier(event.modifierFlags))
        }
    }

    override func keyDown(with event: NSEvent) {
        if event.keyCode == 53 {
            if session.isActive { session.cancel() } else { super.keyDown(with: event) }
            return
        }
        if event.keyCode == 123 || event.keyCode == 124 {
            let dir = event.keyCode == 123 ? -1.0 : 1.0
            if session.key(horizontal: dir, coarse: event.modifierFlags.contains(.shift)) {
                window?.makeFirstResponder(self)
                return
            }
        }
        super.keyDown(with: event)
    }

    override func menu(for event: NSEvent) -> NSMenu? {
        session.cancel()
        let enabled = session.configuration?.enabled ?? false
        let menu = NSMenu(title: L10n.text("参数曲线"))
        menu.autoenablesItems = false

        if menuActions.onResetBands != nil {
            let item = NSMenuItem(
                title: L10n.text("重置四段"),
                action: #selector(resetBandsFromMenu),
                keyEquivalent: ""
            )
            item.target = self
            item.isEnabled = enabled && menuActions.canResetBands()
            menu.addItem(item)
        }
        if menuActions.onResetSplits != nil {
            let item = NSMenuItem(
                title: L10n.text("重置分割点"),
                action: #selector(resetSplitsFromMenu),
                keyEquivalent: ""
            )
            item.target = self
            item.isEnabled = enabled && menuActions.canResetSplits()
            menu.addItem(item)
        }
        if menuActions.onResetAll != nil {
            let item = NSMenuItem(
                title: L10n.text("全部重置"),
                action: #selector(resetAllFromMenu),
                keyEquivalent: ""
            )
            item.target = self
            item.isEnabled = enabled && menuActions.canResetAll()
            menu.addItem(item)
        }
        return menu
    }

    @objc private func resetBandsFromMenu() { menuActions.onResetBands?() }
    @objc private func resetSplitsFromMenu() { menuActions.onResetSplits?() }
    @objc private func resetAllFromMenu() { menuActions.onResetAll?() }

    @objc private func deactivated(_ notification: Notification) {
        if let source = notification.object as? NSWindow, source === window {
            onHoverX(nil)
            onHoverBand(nil)
            session.cancel()
        }
    }
}
#endif
