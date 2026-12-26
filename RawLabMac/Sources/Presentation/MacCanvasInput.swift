import RawLabKit
import AppKit
import SwiftUI

final class MacContextMenuActionItem: NSMenuItem {
    private let handler: () -> Void

    init(title: String, state: NSControl.StateValue = .off, enabled: Bool = true, keyEquivalent: String = "", modifiers: NSEvent.ModifierFlags = [], handler: @escaping () -> Void) {
        self.handler = handler
        super.init(title: title, action: enabled ? #selector(invokeAction) : nil, keyEquivalent: keyEquivalent)
        self.keyEquivalentModifierMask = modifiers
        self.state = state
        self.target = enabled ? self : nil
        self.isEnabled = enabled
    }

    required init(coder: NSCoder) {
        fatalError("init(coder:) is not supported")
    }

    @objc private func invokeAction() {
        handler()
    }
}

protocol MacPhotoCanvasResponder: AnyObject {
    /// 照片在这个视图里的位置。
    var photoRect: CGRect { get }
}

/// 两个画布视图共用的移动照片：按住空格用左键拖，或者直接用鼠标中键拖。只听开始拖的那个键。
class MacPanCanvasView: NSView, MacPhotoCanvasResponder {
    private static let middleButton = 2
    private var pan: (origin: CGPoint, button: Int)?
    var isPanning: Bool { pan != nil }
    var isMiddlePanning: Bool { pan?.button == Self.middleButton }

    // 下面几个由子类给出。
    var photoRect: CGRect { .zero }
    var isLeftDragging: Bool { false }
    func panMoved(by translation: CGSize, isDrag: Bool) {}
    func panEnded() {}
    func middlePanChanged(at point: CGPoint) {}

    func beginPan(with event: NSEvent) {
        pan = (convert(event.locationInWindow, from: nil), event.buttonNumber)
        window?.invalidateCursorRects(for: self)
    }

    /// 正在移动照片时返回 true，别的键的事件也到此为止。
    func continuePan(with event: NSEvent) -> Bool {
        guard let pan else { return false }
        guard event.buttonNumber == pan.button else { return true }
        let point = convert(event.locationInWindow, from: nil)
        let translation = CGSize(width: point.x - pan.origin.x, height: point.y - pan.origin.y)
        panMoved(by: translation, isDrag: hypot(translation.width, translation.height) >= 1.5)
        return true
    }

    func endPan(with event: NSEvent) -> Bool {
        guard let pan else { return false }
        guard event.buttonNumber == pan.button else { return true }
        cancelPan()
        panEnded()
        return true
    }

    func cancelPan() {
        pan = nil
        window?.invalidateCursorRects(for: self)
    }

    override func otherMouseDown(with event: NSEvent) {
        guard event.buttonNumber == Self.middleButton else { return super.otherMouseDown(with: event) }
        guard !isPanning, !isLeftDragging else { return }
        beginPan(with: event)
        middlePanChanged(at: convert(event.locationInWindow, from: nil))
    }

    override func otherMouseDragged(with event: NSEvent) {
        if !continuePan(with: event) { super.otherMouseDragged(with: event) }
    }

    override func otherMouseUp(with event: NSEvent) {
        let wasMiddlePanning = isMiddlePanning
        guard endPan(with: event) else { return super.otherMouseUp(with: event) }
        if wasMiddlePanning, !isPanning { middlePanChanged(at: convert(event.locationInWindow, from: nil)) }
    }

    /// 滚轮缩放，触控板双指移动。没用上这个事件时返回 false。
    func handleScroll(_ event: NSEvent, onMagnify: ((CGFloat, CGPoint) -> Void)?, onScrollPan: ((CGSize) -> Void)?) -> Bool {
        let zoomModifier = event.modifierFlags.contains(.option) || event.modifierFlags.contains(.command)
        if !event.hasPreciseScrollingDeltas || zoomModifier, let onMagnify {
            guard event.scrollingDeltaY.isFinite, abs(event.scrollingDeltaY) > 0.001 else { return false }
            let steps = event.hasPreciseScrollingDeltas
                ? max(-4.0, min(4.0, event.scrollingDeltaY / 30.0))
                : (event.scrollingDeltaY > 0 ? 1.0 : -1.0)
            onMagnify(pow(1.18, steps), convert(event.locationInWindow, from: nil))
            return true
        }
        guard event.hasPreciseScrollingDeltas, let onScrollPan,
              event.scrollingDeltaX.isFinite, event.scrollingDeltaY.isFinite,
              abs(event.scrollingDeltaX) > 0.001 || abs(event.scrollingDeltaY) > 0.001 else { return false }
        onScrollPan(CGSize(width: event.scrollingDeltaX, height: event.scrollingDeltaY))
        return true
    }
}

struct MacCanvasInput: NSViewRepresentable {
    var imageRect: CGRect
    var excludedRects: [CGRect] = []
    var target: HSLTargetCanvasInput? = nil
    var pinMode: Bool = false
    var isZoomed: Bool = false
    var spacePanActive: Bool = false
    var canHold: Bool
    var onHold: (Bool) -> Void
    var onPan: (CGSize) -> Void
    var onPanEnd: () -> Void
    var onSingleClickPoint: ((CGPoint?) -> Void)? = nil
    var onDoubleClick: () -> Void = {}
    var onDoubleClickPoint: ((CGPoint?) -> Void)? = nil
    var onSpacePanActivity: (() -> Void)? = nil
    var onMagnify: ((CGFloat, CGPoint) -> Void)? = nil
    var onScrollPan: ((CGSize) -> Void)? = nil
    var onHover: ((CGPoint?) -> Void)? = nil
    var onPin: ((CGPoint) -> Void)? = nil
    var contextMenuProvider: ((CGPoint?) -> NSMenu?)? = nil
    func makeNSView(context: Context) -> InputView { InputView() }
    func updateNSView(_ view: InputView, context: Context) {
        view.configure(self)
    }
    static func dismantleNSView(_ view: InputView, coordinator: ()) { view.cancelInput() }
    final class InputView: MacPanCanvasView {
        var owner: MacCanvasInput?
        private var observers: [NSObjectProtocol] = []
        private var trackingArea: NSTrackingArea?
        private var targetOrigin: CGPoint?
        private var targetFine = false
        private var pendingPinPoint: CGPoint?
        private var pendingPinViewLocation: CGPoint?
        private var pendingClickPoint: CGPoint?
        private var pendingClickViewLocation: CGPoint?
        private var pannedSinceMouseDown = false
        private var heldBeforeDuringPress = false
        private var isRecognizerPanning = false
        private weak var pressRecognizer: NSPressGestureRecognizer?
        private weak var panRecognizer: NSPanGestureRecognizer?
        func configure(_ next: MacCanvasInput) {
            let needsCursorReset = owner?.imageRect != next.imageRect ||
                (owner?.target != nil) != (next.target != nil) ||
                owner?.pinMode != next.pinMode ||
                owner?.isZoomed != next.isZoomed ||
                owner?.spacePanActive != next.spacePanActive
            if owner?.target?.scope != next.target?.scope { cancelInput() }
            if owner?.spacePanActive == true && !next.spacePanActive && isPanning && !isMiddlePanning {
                cancelPan()
                next.onPanEnd()
            }
            owner = next
            updateRecognizerStates()
            if needsCursorReset {
                window?.invalidateCursorRects(for: self)
            }
        }
        override var photoRect: CGRect { owner?.imageRect ?? .zero }
        override var isLeftDragging: Bool {
            targetOrigin != nil || gestureRecognizers.contains { $0.state == .began || $0.state == .changed }
        }
        override func panMoved(by translation: CGSize, isDrag: Bool) {
            if isDrag {
                pannedSinceMouseDown = true
                owner?.onSpacePanActivity?()
            }
            owner?.onPan(translation)
        }
        override func panEnded() { owner?.onPanEnd() }
        override func middlePanChanged(at point: CGPoint) {
            // 左键已经按下、还没拖动时，这一下也不再算点击。
            pendingPinPoint = nil
            pendingPinViewLocation = nil
            pendingClickPoint = nil
            pendingClickViewLocation = nil
            updateRecognizerStates()
        }
        private func updateRecognizerStates() {
            let spaceMode = owner?.spacePanActive == true || isMiddlePanning
            for recognizer in gestureRecognizers {
                if recognizer === pressRecognizer {
                    recognizer.isEnabled = !spaceMode && owner?.target == nil && owner?.pinMode != true
                } else if recognizer === panRecognizer {
                    recognizer.isEnabled = !spaceMode && owner?.target == nil && owner?.isZoomed == true
                } else {
                    recognizer.isEnabled = !spaceMode && owner?.target == nil
                }
            }
        }
        override func resetCursorRects() {
            super.resetCursorRects()
            guard let owner, owner.imageRect.width > 0, owner.imageRect.height > 0 else { return }
            let clipped = owner.imageRect.intersection(bounds)
            guard !clipped.isEmpty else { return }
            if owner.spacePanActive || isPanning {
                addCursorRect(clipped, cursor: isPanning ? .closedHand : .openHand)
            } else if owner.target != nil || owner.pinMode {
                addCursorRect(clipped, cursor: .crosshair)
            } else if owner.isZoomed {
                addCursorRect(clipped, cursor: isRecognizerPanning ? .closedHand : .openHand)
            }
        }
        override func resignFirstResponder() -> Bool { cancelInput(); return super.resignFirstResponder() }

        override var isFlipped: Bool { true }
        override var acceptsFirstResponder: Bool { true }
        override init(frame: NSRect) {
            super.init(frame: frame)
            let press = NSPressGestureRecognizer(target: self, action: #selector(pressed(_:)))
            press.buttonMask = 1
            press.minimumPressDuration = 0.35
            addGestureRecognizer(press)
            self.pressRecognizer = press
            let pan = NSPanGestureRecognizer(target: self, action: #selector(panned(_:)))
            pan.buttonMask = 1
            addGestureRecognizer(pan)
            self.panRecognizer = pan
        }
        required init?(coder: NSCoder) { fatalError("init(coder:) is not supported") }
        override func updateTrackingAreas() {
            super.updateTrackingAreas()
            if let trackingArea {
                removeTrackingArea(trackingArea)
            }
            let area = NSTrackingArea(
                rect: bounds,
                options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
                owner: self,
                userInfo: nil
            )
            addTrackingArea(area)
            trackingArea = area
        }
        private func normalizedImagePoint(for event: NSEvent) -> CGPoint? {
            guard let owner, owner.imageRect.width > 0, owner.imageRect.height > 0 else { return nil }
            let point = convert(event.locationInWindow, from: nil)
            guard owner.imageRect.contains(point), bounds.contains(point),
                  !owner.excludedRects.contains(where: { $0.contains(point) }) else { return nil }
            return CGPoint(
                x: min(1.0, max(0.0, (point.x - owner.imageRect.minX) / owner.imageRect.width)),
                y: min(1.0, max(0.0, (point.y - owner.imageRect.minY) / owner.imageRect.height))
            )
        }
        override func menu(for event: NSEvent) -> NSMenu? {
            guard let provider = owner?.contextMenuProvider else { return super.menu(for: event) }
            let point = normalizedImagePoint(for: event)
            cancelInput()
            return provider(point)
        }
        override func mouseMoved(with event: NSEvent) {
            owner?.onHover?(normalizedImagePoint(for: event))
        }
        override func mouseExited(with event: NSEvent) {
            owner?.onHover?(nil)
        }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            observers.forEach(NotificationCenter.default.removeObserver); observers.removeAll()
            cancelInput()
            guard let window else { return }
            for name in [NSWindow.didResignKeyNotification, NSWindow.willCloseNotification] {
                observers.append(NotificationCenter.default.addObserver(forName: name, object: window, queue: .main) { [weak self] _ in self?.cancelInput() })
            }
            observers.append(NotificationCenter.default.addObserver(forName: NSApplication.willResignActiveNotification, object: nil, queue: .main) { [weak self] _ in self?.cancelInput() })
        }
        func cancelInput() {
            targetOrigin = nil
            pendingPinPoint = nil
            pendingPinViewLocation = nil
            pendingClickPoint = nil
            pendingClickViewLocation = nil
            cancelPan()
            pannedSinceMouseDown = false
            heldBeforeDuringPress = false
            isRecognizerPanning = false
            owner?.target?.cancel()
            owner?.onHold(false); owner?.onPanEnd(); owner?.onHover?(nil)
            for recognizer in gestureRecognizers {
                recognizer.isEnabled = false
            }
            updateRecognizerStates()
            window?.invalidateCursorRects(for: self)
        }
        override func cancelOperation(_ sender: Any?) { exitTarget() }
        private func exitTarget() {
            let exit = owner?.target?.exit
            cancelInput(); exit?()
        }
        override func keyDown(with event: NSEvent) {
            if event.keyCode == 53 { exitTarget(); return }
            if let target = owner?.target, [UInt16(123), 124, 125, 126].contains(event.keyCode) {
                if targetOrigin == nil {
                    let direction = event.keyCode == 124 || event.keyCode == 126 ? 1.0 : -1.0
                    target.key(direction * (event.modifierFlags.contains(.shift) ? 0.1 : 1))
                    window?.makeFirstResponder(self)
                }
                return
            }
            super.keyDown(with: event)
        }
        override func viewDidHide() { super.viewDidHide(); cancelInput() }
        deinit { observers.forEach(NotificationCenter.default.removeObserver) }
        @objc private func pressed(_ gesture: NSPressGestureRecognizer) {
            let point = gesture.location(in: self)
            let active = (gesture.state == .began || gesture.state == .changed) &&
                owner?.canHold == true && owner?.imageRect.contains(point) == true
            if active {
                heldBeforeDuringPress = true
                pendingClickPoint = nil
                pendingClickViewLocation = nil
            }
            owner?.onHold(gesture.state == .began && active)
            if gesture.state == .ended || gesture.state == .cancelled || gesture.state == .failed {
                owner?.onHold(false)
            }
        }
        override func mouseDown(with event: NSEvent) {
            if isPanning { return }
            owner?.onHold(false)
            pendingPinPoint = nil
            pendingPinViewLocation = nil
            pendingClickPoint = nil
            pendingClickViewLocation = nil
            pannedSinceMouseDown = false
            heldBeforeDuringPress = false
            if let owner, owner.spacePanActive {
                window?.makeFirstResponder(self)
                beginPan(with: event)
                return
            }
            if let owner, let target = owner.target {
                let point = convert(event.locationInWindow, from: nil)
                guard owner.imageRect.contains(point), bounds.contains(point),
                      !owner.excludedRects.contains(where: { $0.contains(point) }),
                      owner.imageRect.width > 0, owner.imageRect.height > 0 else { target.reject(); return }
                target.begin(CGPoint(x: (point.x-owner.imageRect.minX)/owner.imageRect.width,
                                     y: (point.y-owner.imageRect.minY)/owner.imageRect.height))
                targetOrigin = point; targetFine = event.modifierFlags.contains(.shift)
                window?.makeFirstResponder(self)
            } else if let owner, owner.pinMode || event.modifierFlags.contains(.option), let pinPoint = normalizedImagePoint(for: event) {
                window?.makeFirstResponder(self)
                pendingPinPoint = pinPoint
                pendingPinViewLocation = convert(event.locationInWindow, from: nil)
            } else {
                window?.makeFirstResponder(self)
                if owner?.onSingleClickPoint != nil {
                    if event.clickCount == 1, let clickPoint = normalizedImagePoint(for: event) {
                        pendingClickPoint = clickPoint
                        pendingClickViewLocation = convert(event.locationInWindow, from: nil)
                    }
                } else if event.clickCount == 2 {
                    if let onDoubleClickPoint = owner?.onDoubleClickPoint {
                        onDoubleClickPoint(normalizedImagePoint(for: event))
                    } else {
                        owner?.onDoubleClick()
                    }
                }
            }
        }
        @objc private func panned(_ gesture: NSPanGestureRecognizer) {
            if gesture.state == .began || gesture.state == .changed {
                if gesture.state == .began {
                    pannedSinceMouseDown = true
                    pendingPinPoint = nil
                    pendingPinViewLocation = nil
                    pendingClickPoint = nil
                    pendingClickViewLocation = nil
                    isRecognizerPanning = true
                    window?.invalidateCursorRects(for: self)
                }
                owner?.onHold(false)
                let translation = gesture.translation(in: self)
                owner?.onPan(CGSize(width: translation.x, height: translation.y))
            } else {
                if isRecognizerPanning {
                    isRecognizerPanning = false
                    window?.invalidateCursorRects(for: self)
                }
                owner?.onPanEnd()
            }
        }
        override func mouseDragged(with event: NSEvent) {
            if continuePan(with: event) { return }
            if let origin = targetOrigin {
                let point = convert(event.locationInWindow, from: nil)
                owner?.target?.change(Double(origin.y-point.y) * (targetFine ? 0.125 : 0.5))
            } else {
                if let start = pendingClickViewLocation {
                    let current = convert(event.locationInWindow, from: nil)
                    if hypot(current.x - start.x, current.y - start.y) >= 4 {
                        pendingClickPoint = nil
                        pendingClickViewLocation = nil
                    }
                }
                super.mouseDragged(with: event)
            }
        }
        override func magnify(with event: NSEvent) {
            cancelInput()
            if event.magnification.isFinite, let onMagnify = owner?.onMagnify {
                let multiplier = max(0.5, min(2.0, 1 + event.magnification))
                onMagnify(multiplier, convert(event.locationInWindow, from: nil))
            }
        }
        override func scrollWheel(with event: NSEvent) {
            if isMiddlePanning { return }  // 按着滚轮拖动时难免带动它
            cancelInput()
            if !handleScroll(event, onMagnify: owner?.onMagnify, onScrollPan: owner?.onScrollPan) { super.scrollWheel(with: event) }
        }
        override func mouseUp(with event: NSEvent) {
            if endPan(with: event) {
                if isPanning { return }
            } else if let origin = targetOrigin {
                let point = convert(event.locationInWindow, from: nil)
                owner?.target?.change(Double(origin.y-point.y) * (targetFine ? 0.125 : 0.5))
                targetOrigin = nil
                owner?.target?.end()
            } else if !pannedSinceMouseDown, let pinPoint = pendingPinPoint, let start = pendingPinViewLocation {
                let end = convert(event.locationInWindow, from: nil)
                if hypot(end.x - start.x, end.y - start.y) < 4 {
                    owner?.onPin?(pinPoint)
                }
            } else if !pannedSinceMouseDown, !heldBeforeDuringPress,
                      let clickPoint = pendingClickPoint, let start = pendingClickViewLocation {
                let end = convert(event.locationInWindow, from: nil)
                if hypot(end.x - start.x, end.y - start.y) < 4 {
                    owner?.onSingleClickPoint?(clickPoint)
                }
            }
            pendingPinPoint = nil
            pendingPinViewLocation = nil
            pendingClickPoint = nil
            pendingClickViewLocation = nil
            pannedSinceMouseDown = false
            heldBeforeDuringPress = false
            if isRecognizerPanning {
                isRecognizerPanning = false
                window?.invalidateCursorRects(for: self)
            }
            owner?.onHold(false); owner?.onPanEnd()
        }
    }
}

struct MacViewingKeyboard: NSViewRepresentable {
    var canHold: Bool
    var canSpacePan: Bool = false
    /// 键盘焦点在按钮之类的控件上、指针在照片上时，空格也用来移动照片。
    var takesSpaceFromControls: () -> Bool = { false }
    var onHold: (Bool) -> Void
    var onSpaceHoldChanged: ((_ held: Bool, _ cancelled: Bool) -> Void)? = nil
    var onInformation: () -> Void
    var onToggleGray50: (() -> Void)? = nil
    var onZoomIn: (() -> Bool)? = nil
    var onCommandKeyDown: ((NSEvent) -> Bool)? = nil
    var onEscape: () -> Bool
    var onKeyDown: ((NSEvent) -> Bool)? = nil

    static func isCommandEqualsZoomShortcut(modifiers: NSEvent.ModifierFlags, charactersIgnoringModifiers: String?) -> Bool {
        modifiers.intersection([.command, .option, .control, .shift]) == .command &&
            charactersIgnoringModifiers == "="
    }

    static func isEditingTextResponder(_ responder: NSResponder?) -> Bool {
        var current = responder
        while let r = current, !(r is NSWindow) {
            if r is NSTextView || r is NSTextField { return true }
            current = r.nextResponder
        }
        return false
    }

    static func isInteractiveControlResponder(_ responder: NSResponder?) -> Bool {
        guard let responder else { return false }
        if responder is NSWindow || responder is MacPhotoCanvasResponder {
            return false
        }
        var current: NSResponder? = responder
        while let r = current, !(r is NSWindow) {
            if r is NSTextView || r is NSControl || r is NSTableView {
                return true
            }
            if NSStringFromClass(type(of: r)).contains("KeyViewProxy") {
                return true
            }
            current = r.nextResponder
        }
        if let view = responder as? NSView {
            let className = NSStringFromClass(type(of: view))
            if !className.contains("NSHostingView") && !(view is KeyboardView) && view.acceptsFirstResponder {
                return true
            }
        }
        return false
    }

    /// 指针下面就是照片，没有隔着按钮或提示。
    static func isOverPhoto(_ pointInWindow: CGPoint, in window: NSWindow) -> Bool {
        guard let content = window.contentView,
              let view = content.hitTest(content.superview?.convert(pointInWindow, from: nil) ?? pointInWindow),
              let canvas = view as? MacPhotoCanvasResponder else { return false }
        return canvas.photoRect.contains(view.convert(pointInWindow, from: nil))
    }

    static func isMiddlePanning(in view: NSView?) -> Bool {
        guard let view else { return false }
        return (view as? MacPanCanvasView)?.isMiddlePanning == true || view.subviews.contains { isMiddlePanning(in: $0) }
    }

    static func hasActiveModalOrPopover(
        in window: NSWindow?,
        modalWindow: NSWindow? = NSApp?.modalWindow,
        keyWindow: NSWindow? = NSApp?.keyWindow
    ) -> Bool {
        guard let window else { return true }
        if window.attachedSheet != nil { return true }
        if modalWindow != nil { return true }
        if let keyWindow, keyWindow !== window { return true }
        if keyWindow is NSPanel { return true }
        if let children = window.childWindows,
           children.contains(where: { child in
               child.isVisible && (child is NSPanel || NSStringFromClass(type(of: child)).contains("Popover"))
           }) {
            return true
        }
        return false
    }

    func makeNSView(context: Context) -> KeyboardView { KeyboardView() }
    func updateNSView(_ view: KeyboardView, context: Context) { view.owner = self }
    static func dismantleNSView(_ view: KeyboardView, coordinator: ()) { view.stop() }
    final class KeyboardView: NSView {
        var owner: MacViewingKeyboard?
        private var monitor: Any?
        private var observers: [NSObjectProtocol] = []
        private var menuActive = false
        private var heldKeyCode: UInt16?
        private var spaceKeyDown = false

        func routeKeyEvent(
            _ event: NSEvent,
            in targetWindow: NSWindow?,
            isAppActive: Bool = NSApp.isActive,
            isTargetKeyWindow: Bool? = nil,
            modalWindow: NSWindow? = NSApp?.modalWindow,
            keyWindow: NSWindow? = NSApp?.keyWindow,
            firstResponderOverride: NSResponder? = nil,
            pointer: CGPoint? = nil
        ) -> NSEvent? {
            guard let owner else { return event }
            if event.type == .keyUp {
                if event.keyCode == heldKeyCode {
                    heldKeyCode = nil
                    owner.onHold(false)
                    return event
                }
                if event.keyCode == 49 && spaceKeyDown {
                    spaceKeyDown = false
                    // 中键正按着移动照片时，空格不算单独敲了一下。
                    owner.onSpaceHoldChanged?(false, MacViewingKeyboard.isMiddlePanning(in: targetWindow?.contentView))
                    return nil
                }
                return event
            }
            guard event.type == .keyDown else { return event }
            guard let targetWindow,
                  event.window === targetWindow,
                  isTargetKeyWindow ?? targetWindow.isKeyWindow,
                  isAppActive,
                  !menuActive,
                  !MacViewingKeyboard.hasActiveModalOrPopover(
                    in: targetWindow,
                    modalWindow: modalWindow,
                    keyWindow: keyWindow
                  ) else { return event }
            let responder = firstResponderOverride ?? targetWindow.firstResponder
            let editingText = MacViewingKeyboard.isEditingTextResponder(responder)
            guard !editingText else { return event }

            if MacViewingKeyboard.isCommandEqualsZoomShortcut(
                modifiers: event.modifierFlags,
                charactersIgnoringModifiers: event.charactersIgnoringModifiers
            ), let onZoomIn = owner.onZoomIn, onZoomIn() {
                return nil
            }
            if !event.modifierFlags.intersection(.command).isEmpty {
                if let onCommandKeyDown = owner.onCommandKeyDown, onCommandKeyDown(event) {
                    return nil
                }
                return event
            }
            guard event.modifierFlags.intersection([.command, .control]).isEmpty else { return event }
            if event.keyCode == 53, event.modifierFlags.intersection([.option, .shift]).isEmpty,
               !event.isARepeat, owner.onEscape() { return nil }

            let interactiveControl = MacViewingKeyboard.isInteractiveControlResponder(responder)
            if event.keyCode == 49, spaceKeyDown { return nil }
            if event.keyCode == 49,
               event.modifierFlags.intersection([.option, .shift]).isEmpty,
               owner.canSpacePan,
               !interactiveControl || (!event.isARepeat && owner.takesSpaceFromControls() &&
                   MacViewingKeyboard.isOverPhoto(pointer ?? targetWindow.mouseLocationOutsideOfEventStream, in: targetWindow)) {
                spaceKeyDown = true
                owner.onSpaceHoldChanged?(true, false)
                return nil
            }
            if interactiveControl && [UInt16(123), 124, 125, 126, 115, 119].contains(event.keyCode) {
                return event
            }
            if event.characters == "\\", owner.canHold { heldKeyCode = event.keyCode; owner.onHold(true); return nil }
            if event.modifierFlags.intersection(.option).isEmpty, event.charactersIgnoringModifiers?.lowercased() == "i", !event.isARepeat { owner.onInformation(); return nil }
            if event.modifierFlags.intersection([.option, .shift]) == .shift,
               event.charactersIgnoringModifiers?.lowercased() == "g",
               !event.isARepeat,
               let toggle = owner.onToggleGray50 {
                toggle()
                return nil
            }
            if let onKeyDown = owner.onKeyDown, onKeyDown(event) { return nil }
            return event
        }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow(); stop()
            guard window != nil else { return }
            monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp]) { [weak self] event in
                guard let self else { return event }
                return self.routeKeyEvent(event, in: self.window)
            }
            for name in [NSApplication.willResignActiveNotification, NSWindow.didResignKeyNotification] {
                observers.append(NotificationCenter.default.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                    self?.cancelHeldKeys()
                })
            }
            observers.append(NotificationCenter.default.addObserver(forName: NSMenu.didBeginTrackingNotification, object: nil, queue: .main) { [weak self] _ in
                self?.menuActive = true
                self?.cancelHeldKeys()
            })
            observers.append(NotificationCenter.default.addObserver(forName: NSMenu.didEndTrackingNotification, object: nil, queue: .main) { [weak self] _ in self?.menuActive = false })
        }
        private func cancelHeldKeys() {
            heldKeyCode = nil
            owner?.onHold(false)
            if spaceKeyDown {
                spaceKeyDown = false
                owner?.onSpaceHoldChanged?(false, true)
            }
        }
        func stop() {
            if let monitor { NSEvent.removeMonitor(monitor) }; monitor = nil
            observers.forEach(NotificationCenter.default.removeObserver); observers.removeAll()
            menuActive = false
            cancelHeldKeys()
        }
        deinit { stop() }
    }
}
