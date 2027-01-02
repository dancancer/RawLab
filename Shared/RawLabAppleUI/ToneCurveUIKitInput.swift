#if canImport(UIKit)
import RawLabKit
import SwiftUI
import UIKit

/// 记录按下起点与修饰键状态的单指拖拽手势（阻止外层滚动视图抢走曲线拖拽）。
final class ToneCurvePanGestureRecognizer: UIPanGestureRecognizer {
    private(set) var initialLocation: CGPoint?
    private(set) var initialModifierFlags: UIKeyModifierFlags = []

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        if initialLocation == nil, let touch = touches.first {
            initialLocation = touch.location(in: view)
            initialModifierFlags = event.modifierFlags
        }
        super.touchesBegan(touches, with: event)
    }

    override func reset() {
        super.reset()
        initialLocation = nil
        initialModifierFlags = []
    }
}

/// 点曲线与参数曲线共用的 UIKit 交互基类：统一处理坐标归一、滚动防抢、长按/右键菜单快照与外接键盘修饰键。
class ToneCurveUIKitBaseInputView: UIView, UIGestureRecognizerDelegate, UIContextMenuInteractionDelegate {
    static let touchHitRadius: CGFloat = 20

    private let keyboardlessInput = UIView(frame: .zero)
    var activeKeyModifiers: UIKeyModifierFlags = []
    var isPointerHovering = false
    var isMenuOpen = false
    private weak var contextPreviewSnapshot: UIView?

    override var canBecomeFirstResponder: Bool { true }
    override var inputView: UIView? { keyboardlessInput }

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .clear
        isMultipleTouchEnabled = false
        addInteraction(UIContextMenuInteraction(delegate: self))
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(appWillResignActive),
            name: UIApplication.willResignActiveNotification,
            object: nil
        )
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    deinit { NotificationCenter.default.removeObserver(self) }

    func installStandardGestures(panAction: Selector, tapAction: Selector, hoverAction: Selector) {
        let pan = ToneCurvePanGestureRecognizer(target: self, action: panAction)
        pan.maximumNumberOfTouches = 1
        pan.delegate = self
        addGestureRecognizer(pan)

        let tap = UITapGestureRecognizer(target: self, action: tapAction)
        tap.numberOfTapsRequired = 1
        tap.delegate = self
        addGestureRecognizer(tap)

        let hover = UIHoverGestureRecognizer(target: self, action: hoverAction)
        addGestureRecognizer(hover)
    }

    func normalizedPoint(_ location: CGPoint) -> (Double, Double) {
        let inset = ToneCurveCanvas.plotInset
        return (
            Double((location.x - inset) / max(1, bounds.width - inset * 2)),
            Double(1 - (location.y - inset) / max(1, bounds.height - inset * 2))
        )
    }

    var touchNormalizedTolerance: (Double, Double) {
        let inset = ToneCurveCanvas.plotInset
        return (
            Double(Self.touchHitRadius / max(1, bounds.width - inset * 2)),
            Double(Self.touchHitRadius / max(1, bounds.height - inset * 2))
        )
    }

    func isFineModifier(_ flags: UIKeyModifierFlags) -> Bool {
        flags.contains(.alternate) || flags.contains(.shift)
    }

    func cancelActiveSession(clearHover: Bool) {}
    func fineModifierDidChange(_ isFine: Bool) {}
    func buildContextMenu(at location: CGPoint) -> UIMenu? { nil }

    override var isHidden: Bool {
        didSet { if isHidden { cancelActiveSession(clearHover: true) } }
    }

    override func resignFirstResponder() -> Bool {
        cancelActiveSession(clearHover: false)
        activeKeyModifiers = []
        return super.resignFirstResponder()
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window == nil {
            activeKeyModifiers = []
            cancelActiveSession(clearHover: true)
        }
    }

    @objc private func appWillResignActive() {
        cancelActiveSession(clearHover: !isPointerHovering)
    }

    // MARK: - UIGestureRecognizerDelegate

    override func gestureRecognizerShouldBegin(_ gestureRecognizer: UIGestureRecognizer) -> Bool {
        if isMenuOpen { return false }
        if gestureRecognizer is UITapGestureRecognizer || gestureRecognizer is ToneCurvePanGestureRecognizer {
            if gestureRecognizer.modifierFlags.contains(.control) { return false }
        }
        return true
    }

    func gestureRecognizer(
        _ gestureRecognizer: UIGestureRecognizer,
        shouldBeRequiredToFailBy otherGestureRecognizer: UIGestureRecognizer
    ) -> Bool {
        gestureRecognizer is ToneCurvePanGestureRecognizer &&
            otherGestureRecognizer is UIPanGestureRecognizer &&
            otherGestureRecognizer.view is UIScrollView
    }

    // MARK: - UIContextMenuInteractionDelegate

    func contextMenuInteraction(
        _ interaction: UIContextMenuInteraction,
        configurationForMenuAtLocation location: CGPoint
    ) -> UIContextMenuConfiguration? {
        guard let menu = buildContextMenu(at: location) else { return nil }
        isMenuOpen = true
        return UIContextMenuConfiguration(identifier: nil, previewProvider: nil) { _ in menu }
    }

    func contextMenuInteraction(
        _ interaction: UIContextMenuInteraction,
        previewForHighlightingMenuWithConfiguration configuration: UIContextMenuConfiguration
    ) -> UITargetedPreview? {
        contextPreviewSnapshot?.removeFromSuperview()
        guard let superview, window != nil, bounds.width > 1, bounds.height > 1,
              let snapshot = superview.resizableSnapshotView(
                  from: convert(bounds, to: superview),
                  afterScreenUpdates: false,
                  withCapInsets: .zero
              ) else { return nil }
        snapshot.frame = bounds
        snapshot.isUserInteractionEnabled = false
        addSubview(snapshot)
        contextPreviewSnapshot = snapshot
        let params = UIPreviewParameters()
        params.backgroundColor = .clear
        params.visiblePath = UIBezierPath(roundedRect: bounds, cornerRadius: 6)
        return UITargetedPreview(view: snapshot, parameters: params)
    }

    func contextMenuInteraction(
        _ interaction: UIContextMenuInteraction,
        willEndFor configuration: UIContextMenuConfiguration,
        animator: (any UIContextMenuInteractionAnimating)?
    ) {
        isMenuOpen = false
        let snap = contextPreviewSnapshot
        contextPreviewSnapshot = nil
        if let animator {
            animator.addCompletion { snap?.removeFromSuperview() }
        } else {
            snap?.removeFromSuperview()
        }
    }

    // MARK: - Hardware Modifier Key Tracking

    func setHardwareModifiers(_ flags: UIKeyModifierFlags) {
        activeKeyModifiers = flags
        fineModifierDidChange(isFineModifier(flags))
    }

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        var next = event?.modifierFlags ?? activeKeyModifiers
        for press in presses {
            if let code = press.key?.keyCode {
                if code == .keyboardLeftAlt || code == .keyboardRightAlt { next.insert(.alternate) }
                if code == .keyboardLeftShift || code == .keyboardRightShift { next.insert(.shift) }
            }
        }
        setHardwareModifiers(next)
        super.pressesBegan(presses, with: event)
    }

    override func pressesChanged(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        if let flags = event?.modifierFlags { setHardwareModifiers(flags) }
        super.pressesChanged(presses, with: event)
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        var next = event?.modifierFlags ?? activeKeyModifiers
        for press in presses {
            if let code = press.key?.keyCode {
                if code == .keyboardLeftAlt || code == .keyboardRightAlt { next.remove(.alternate) }
                if code == .keyboardLeftShift || code == .keyboardRightShift { next.remove(.shift) }
            }
        }
        setHardwareModifiers(next)
        super.pressesEnded(presses, with: event)
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        setHardwareModifiers([])
        super.pressesCancelled(presses, with: event)
    }
}

struct ToneCurveInput: UIViewRepresentable {
    let configuration: ToneCurveInputConfiguration
    var menuActions = ToneCurvePointMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }

    func makeUIView(context: Context) -> ToneCurveInputView { ToneCurveInputView() }
    func updateUIView(_ view: ToneCurveInputView, context: Context) {
        view.session.configure(configuration)
        view.menuActions = menuActions
        view.onHoverX = onHoverX
    }
    static func dismantleUIView(_ view: ToneCurveInputView, coordinator: ()) {
        view.onHoverX(nil)
        view.session.cancel(deferred: true)
    }
}

/// iOS / iPadOS 点曲线输入视图：20pt 触控命中、原地插点相对拖动、长按/右键菜单、外接键盘与触控板悬停。
final class ToneCurveInputView: ToneCurveUIKitBaseInputView {
    let session = ToneCurveInputSession()
    var menuActions = ToneCurvePointMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }

    var hitTolerance: (Double, Double) { touchNormalizedTolerance }

    override init(frame: CGRect) {
        super.init(frame: frame)
        installStandardGestures(
            panAction: #selector(dragged(_:)),
            tapAction: #selector(tapped(_:)),
            hoverAction: #selector(hovered(_:))
        )
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func cancelActiveSession(clearHover: Bool) {
        session.cancel()
        if clearHover { onHoverX(nil) }
    }

    override func fineModifierDidChange(_ isFine: Bool) {
        if session.isActive { session.setFine(isFine) }
    }

    private func beginAt(_ p: (Double, Double), fine: Bool) -> Bool {
        let tol = hitTolerance
        return session.begin(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1, fine: fine)
    }

    @objc private func tapped(_ recognizer: UITapGestureRecognizer) {
        guard !isMenuOpen else { return }
        let p = normalizedPoint(recognizer.location(in: self))
        let fine = isFineModifier(recognizer.modifierFlags.union(activeKeyModifiers))
        let started = beginAt(p, fine: fine)
        _ = becomeFirstResponder()
        if started { session.end() }
    }

    @objc private func dragged(_ recognizer: ToneCurvePanGestureRecognizer) {
        let p = normalizedPoint(recognizer.location(in: self))
        let fine = isFineModifier(recognizer.modifierFlags.union(activeKeyModifiers))
        switch recognizer.state {
        case .began:
            guard !isMenuOpen, let origin = recognizer.initialLocation else { return }
            let startFine = isFineModifier(
                recognizer.initialModifierFlags.union(recognizer.modifierFlags).union(activeKeyModifiers)
            )
            if beginAt(normalizedPoint(origin), fine: startFine) {
                _ = becomeFirstResponder()
                onHoverX(min(1.0, max(0.0, p.0)))
                session.move(x: p.0, y: p.1, fine: fine)
            }
        case .changed:
            if session.isActive {
                onHoverX(min(1.0, max(0.0, p.0)))
                session.move(x: p.0, y: p.1, fine: fine)
            }
        case .ended:
            if session.isActive {
                session.move(x: p.0, y: p.1, fine: fine)
                session.end()
            }
            if !isPointerHovering { onHoverX(nil) }
        case .cancelled, .failed:
            session.cancel()
            if !isPointerHovering { onHoverX(nil) }
        default:
            break
        }
    }

    @objc private func hovered(_ recognizer: UIHoverGestureRecognizer) {
        switch recognizer.state {
        case .began, .changed:
            isPointerHovering = true
            guard !session.isActive else { return }
            let p = normalizedPoint(recognizer.location(in: self))
            onHoverX((p.0 >= 0 && p.0 <= 1 && p.1 >= 0 && p.1 <= 1) ? p.0 : nil)
        case .ended, .cancelled, .failed:
            isPointerHovering = false
            if !session.isActive { onHoverX(nil) }
        default:
            break
        }
    }

    override func buildContextMenu(at location: CGPoint) -> UIMenu? {
        session.cancel()
        let p = normalizedPoint(location), tol = hitTolerance
        let hitInterior = session.hitInteriorPointIndex(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1)
        if let hitIdx = session.hitPointIndex(x: p.0, y: p.1, toleranceX: tol.0, toleranceY: tol.1) {
            session.configuration?.select(hitIdx)
        }
        let enabled = session.configuration?.enabled ?? false
        var items: [UIMenuElement] = [
            UIAction(
                title: L10n.text("删除控制点"),
                image: UIImage(systemName: "trash"),
                attributes: (hitInterior != nil && enabled) ? [.destructive] : [.disabled]
            ) { [weak self] _ in
                guard let self, let idx = hitInterior else { return }
                if self.session.removePoint(index: idx) { _ = self.becomeFirstResponder() }
            }
        ]
        if menuActions.onResetChannel != nil {
            items.append(UIAction(
                title: L10n.text("重置这条曲线"),
                image: UIImage(systemName: "arrow.counterclockwise"),
                attributes: (menuActions.canResetChannel() && enabled) ? [] : [.disabled]
            ) { [weak self] _ in self?.menuActions.onResetChannel?() })
        }
        if menuActions.onResetAll != nil {
            items.append(UIAction(
                title: L10n.text("重置全部曲线"),
                image: UIImage(systemName: "arrow.counterclockwise.circle"),
                attributes: (menuActions.canResetAll() && enabled) ? [] : [.disabled]
            ) { [weak self] _ in self?.menuActions.onResetAll?() })
        }
        return UIMenu(title: "", children: items)
    }

    override var keyCommands: [UIKeyCommand]? {
        var cmds: [UIKeyCommand] = [
            UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(escapeKeyPressed))
        ]
        if session.configuration?.selected != nil {
            let bindings: [(String, UIKeyModifierFlags, Selector)] = [
                (UIKeyCommand.inputUpArrow, [], #selector(nudgeUp)),
                (UIKeyCommand.inputDownArrow, [], #selector(nudgeDown)),
                (UIKeyCommand.inputLeftArrow, [], #selector(nudgeLeft)),
                (UIKeyCommand.inputRightArrow, [], #selector(nudgeRight)),
                (UIKeyCommand.inputUpArrow, [.shift], #selector(nudgeUpCoarse)),
                (UIKeyCommand.inputDownArrow, [.shift], #selector(nudgeDownCoarse)),
                (UIKeyCommand.inputLeftArrow, [.shift], #selector(nudgeLeftCoarse)),
                (UIKeyCommand.inputRightArrow, [.shift], #selector(nudgeRightCoarse)),
                ("\u{8}", [], #selector(deleteKeyPressed)),
                (UIKeyCommand.inputDelete, [], #selector(deleteKeyPressed)),
            ]
            for (input, flags, action) in bindings {
                let cmd = UIKeyCommand(input: input, modifierFlags: flags, action: action)
                cmd.wantsPriorityOverSystemBehavior = true
                cmds.append(cmd)
            }
        }
        return cmds
    }

    @discardableResult
    func handleKeyPress(_ keyCode: UIKeyboardHIDUsage, modifierFlags: UIKeyModifierFlags = []) -> Bool {
        let coarse = modifierFlags.contains(.shift)
        switch keyCode {
        case .keyboardEscape:
            guard session.isActive else { return false }
            session.cancel()
            return true
        case .keyboardDeleteOrBackspace, .keyboardDeleteForward:
            session.key(remove: true); _ = becomeFirstResponder(); return true
        case .keyboardLeftArrow:
            session.key(horizontal: -1, vertical: 0, coarse: coarse); _ = becomeFirstResponder(); return true
        case .keyboardRightArrow:
            session.key(horizontal: 1, vertical: 0, coarse: coarse); _ = becomeFirstResponder(); return true
        case .keyboardDownArrow:
            session.key(horizontal: 0, vertical: -1, coarse: coarse); _ = becomeFirstResponder(); return true
        case .keyboardUpArrow:
            session.key(horizontal: 0, vertical: 1, coarse: coarse); _ = becomeFirstResponder(); return true
        default:
            return false
        }
    }

    @objc private func escapeKeyPressed() { _ = handleKeyPress(.keyboardEscape) }
    @objc private func deleteKeyPressed() { _ = handleKeyPress(.keyboardDeleteOrBackspace) }
    @objc private func nudgeUp() { _ = handleKeyPress(.keyboardUpArrow) }
    @objc private func nudgeDown() { _ = handleKeyPress(.keyboardDownArrow) }
    @objc private func nudgeLeft() { _ = handleKeyPress(.keyboardLeftArrow) }
    @objc private func nudgeRight() { _ = handleKeyPress(.keyboardRightArrow) }
    @objc private func nudgeUpCoarse() { _ = handleKeyPress(.keyboardUpArrow, modifierFlags: [.shift]) }
    @objc private func nudgeDownCoarse() { _ = handleKeyPress(.keyboardDownArrow, modifierFlags: [.shift]) }
    @objc private func nudgeLeftCoarse() { _ = handleKeyPress(.keyboardLeftArrow, modifierFlags: [.shift]) }
    @objc private func nudgeRightCoarse() { _ = handleKeyPress(.keyboardRightArrow, modifierFlags: [.shift]) }
}

struct ToneCurveParametricInput: UIViewRepresentable {
    let configuration: ToneCurveParametricInputConfiguration
    var menuActions = ToneCurveParametricMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    var onHoverBand: (ToneCurveParametricBand?) -> Void = { _ in }

    func makeUIView(context: Context) -> ToneCurveParametricInputView { ToneCurveParametricInputView() }
    func updateUIView(_ view: ToneCurveParametricInputView, context: Context) {
        view.session.configure(configuration)
        view.menuActions = menuActions
        view.onHoverX = onHoverX
        view.onHoverBand = onHoverBand
    }
    static func dismantleUIView(_ view: ToneCurveParametricInputView, coordinator: ()) {
        view.onHoverX(nil)
        view.onHoverBand(nil)
        view.session.cancel(deferred: true)
    }
}

/// iOS / iPadOS 参数曲线输入视图：画布上下拖调对应明暗段、20pt 命中底边分割三角左右拖与双击复位、长按/右键菜单。
final class ToneCurveParametricInputView: ToneCurveUIKitBaseInputView {
    let session = ToneCurveParametricSession()
    var menuActions = ToneCurveParametricMenuActions()
    var onHoverX: (Double?) -> Void = { _ in }
    var onHoverBand: (ToneCurveParametricBand?) -> Void = { _ in }

    var splitHitGeometry: (toleranceX: Double, maxY: Double) {
        let t = touchNormalizedTolerance
        return (t.0, t.1)
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        installStandardGestures(
            panAction: #selector(dragged(_:)),
            tapAction: #selector(tapped(_:)),
            hoverAction: #selector(hovered(_:))
        )
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func cancelActiveSession(clearHover: Bool) {
        session.cancel()
        if clearHover { onHoverX(nil); onHoverBand(nil) }
    }

    override func fineModifierDidChange(_ isFine: Bool) {
        if session.isActive { session.setFine(isFine) }
    }

    @objc private func tapped(_ recognizer: UITapGestureRecognizer) {
        guard !isMenuOpen else { return }
        let p = normalizedPoint(recognizer.location(in: self)), hit = splitHitGeometry
        if session.hitSplit(x: p.0, y: p.1, toleranceX: hit.toleranceX, splitHitMaxY: hit.maxY) != nil {
            let fine = isFineModifier(recognizer.modifierFlags.union(activeKeyModifiers))
            let started = session.begin(x: p.0, y: p.1, toleranceX: hit.toleranceX, splitHitMaxY: hit.maxY, fine: fine)
            _ = becomeFirstResponder()
            if started { session.end() }
        } else {
            session.configuration?.selectSplit(nil)
            _ = becomeFirstResponder()
        }
    }

    @objc private func dragged(_ recognizer: ToneCurvePanGestureRecognizer) {
        let p = normalizedPoint(recognizer.location(in: self))
        let fine = isFineModifier(recognizer.modifierFlags.union(activeKeyModifiers))
        let hit = splitHitGeometry
        switch recognizer.state {
        case .began:
            guard !isMenuOpen, let origin = recognizer.initialLocation else { return }
            let startP = normalizedPoint(origin)
            let startFine = isFineModifier(
                recognizer.initialModifierFlags.union(recognizer.modifierFlags).union(activeKeyModifiers)
            )
            if session.begin(x: startP.0, y: startP.1, toleranceX: hit.toleranceX, splitHitMaxY: hit.maxY, fine: startFine) {
                _ = becomeFirstResponder()
                onHoverX(min(1.0, max(0.0, p.0)))
                session.move(x: p.0, y: p.1, fine: fine)
            }
        case .changed:
            if session.isActive {
                onHoverX(min(1.0, max(0.0, p.0)))
                session.move(x: p.0, y: p.1, fine: fine)
            }
        case .ended:
            if session.isActive {
                session.move(x: p.0, y: p.1, fine: fine)
                session.end()
            }
            if !isPointerHovering { onHoverX(nil); onHoverBand(nil) }
        case .cancelled, .failed:
            session.cancel()
            if !isPointerHovering { onHoverX(nil); onHoverBand(nil) }
        default:
            break
        }
    }

    @objc private func hovered(_ recognizer: UIHoverGestureRecognizer) {
        switch recognizer.state {
        case .began, .changed:
            isPointerHovering = true
            guard !session.isActive, let config = session.configuration else { return }
            let p = normalizedPoint(recognizer.location(in: self)), hit = splitHitGeometry
            if session.hitSplit(x: p.0, y: p.1, toleranceX: hit.toleranceX, splitHitMaxY: hit.maxY) != nil {
                onHoverX(min(1.0, max(0.0, p.0))); onHoverBand(nil)
            } else if p.0 >= 0 && p.0 <= 1 && p.1 >= 0 && p.1 <= 1 {
                onHoverX(p.0); onHoverBand(config.read().band(at: p.0))
            } else {
                onHoverX(nil); onHoverBand(nil)
            }
        case .ended, .cancelled, .failed:
            isPointerHovering = false
            if !session.isActive { onHoverX(nil); onHoverBand(nil) }
        default:
            break
        }
    }

    override func buildContextMenu(at location: CGPoint) -> UIMenu? {
        session.cancel()
        let enabled = session.configuration?.enabled ?? false
        var items: [UIMenuElement] = []
        if menuActions.onResetBands != nil {
            items.append(UIAction(
                title: L10n.text("重置四段"),
                image: UIImage(systemName: "slider.horizontal.below.rectangle"),
                attributes: (enabled && menuActions.canResetBands()) ? [] : [.disabled]
            ) { [weak self] _ in self?.menuActions.onResetBands?() })
        }
        if menuActions.onResetSplits != nil {
            items.append(UIAction(
                title: L10n.text("重置分割点"),
                image: UIImage(systemName: "arrowtriangle.up"),
                attributes: (enabled && menuActions.canResetSplits()) ? [] : [.disabled]
            ) { [weak self] _ in self?.menuActions.onResetSplits?() })
        }
        if menuActions.onResetAll != nil {
            items.append(UIAction(
                title: L10n.text("全部重置"),
                image: UIImage(systemName: "arrow.counterclockwise.circle"),
                attributes: (enabled && menuActions.canResetAll()) ? [] : [.disabled]
            ) { [weak self] _ in self?.menuActions.onResetAll?() })
        }
        return items.isEmpty ? nil : UIMenu(title: "", children: items)
    }

    override var keyCommands: [UIKeyCommand]? {
        var cmds: [UIKeyCommand] = [
            UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(escapeKeyPressed))
        ]
        if session.configuration?.selectedSplit != nil {
            let bindings: [(String, UIKeyModifierFlags, Selector)] = [
                (UIKeyCommand.inputLeftArrow, [], #selector(nudgeSplitLeft)),
                (UIKeyCommand.inputRightArrow, [], #selector(nudgeSplitRight)),
                (UIKeyCommand.inputLeftArrow, [.shift], #selector(nudgeSplitLeftCoarse)),
                (UIKeyCommand.inputRightArrow, [.shift], #selector(nudgeSplitRightCoarse)),
            ]
            for (input, flags, action) in bindings {
                let cmd = UIKeyCommand(input: input, modifierFlags: flags, action: action)
                cmd.wantsPriorityOverSystemBehavior = true
                cmds.append(cmd)
            }
        }
        return cmds
    }

    @discardableResult
    func handleKeyPress(_ keyCode: UIKeyboardHIDUsage, modifierFlags: UIKeyModifierFlags = []) -> Bool {
        let coarse = modifierFlags.contains(.shift)
        switch keyCode {
        case .keyboardEscape:
            guard session.isActive else { return false }
            session.cancel(); return true
        case .keyboardLeftArrow:
            guard session.key(horizontal: -1, coarse: coarse) else { return false }
            _ = becomeFirstResponder(); return true
        case .keyboardRightArrow:
            guard session.key(horizontal: 1, coarse: coarse) else { return false }
            _ = becomeFirstResponder(); return true
        default:
            return false
        }
    }

    @objc private func escapeKeyPressed() { _ = handleKeyPress(.keyboardEscape) }
    @objc private func nudgeSplitLeft() { _ = handleKeyPress(.keyboardLeftArrow) }
    @objc private func nudgeSplitRight() { _ = handleKeyPress(.keyboardRightArrow) }
    @objc private func nudgeSplitLeftCoarse() { _ = handleKeyPress(.keyboardLeftArrow, modifierFlags: [.shift]) }
    @objc private func nudgeSplitRightCoarse() { _ = handleKeyPress(.keyboardRightArrow, modifierFlags: [.shift]) }
}
#endif
