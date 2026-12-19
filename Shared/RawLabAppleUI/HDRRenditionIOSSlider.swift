#if !os(macOS) && canImport(UIKit)
import SwiftUI
import UIKit
import UIKit.UIGestureRecognizerSubclass

struct HDRRenditionSlider: UIViewRepresentable {
    @Binding var value: Double
    let range: ClosedRange<Double>
    let step: Double
    let allowsDoubleTap: Bool
    let accessibilityTitle: String
    let accessibilityValueText: String
    let accessibilityHintText: String
    let accessibilityIdentifierText: String
    let resetLabel: String
    let onEditingChanged: (Bool) -> Void
    let onCancelled: () -> Void
    let onDoubleTapReset: () -> Void

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeUIView(context: Context) -> HDRRenditionUIKitSlider {
        let slider = HDRRenditionUIKitSlider()
        slider.isContinuous = true
        slider.onBeforeNewInteraction = { [weak coordinator = context.coordinator] in
            coordinator?.flushPendingInertia()
        }
        slider.addTarget(context.coordinator, action: #selector(Coordinator.valueChanged(_:)), for: .valueChanged)
        slider.addTarget(context.coordinator, action: #selector(Coordinator.touchFinished(_:)), for: [.touchUpInside, .touchUpOutside, .touchCancel])
        return slider
    }

    func updateUIView(_ slider: HDRRenditionUIKitSlider, context: Context) {
        context.coordinator.parent = self
        slider.range = range
        slider.step = step
        slider.allowsDoubleTap = allowsDoubleTap
        slider.minimumValue = Float(range.lowerBound)
        slider.maximumValue = Float(range.upperBound)
        slider.onEditingChanged = { active in context.coordinator.parent.onEditingChanged(active) }
        slider.onCancelled = { context.coordinator.parent.onCancelled() }
        slider.onDoubleTapReset = { context.coordinator.parent.onDoubleTapReset() }
        slider.onStepDirection = { direction in context.coordinator.stepBy(direction, slider: slider) }
        if !slider.isTrackingInteraction {
            slider.value = Float(value)
        }
        slider.accessibilityLabel = accessibilityTitle
        slider.accessibilityValue = accessibilityValueText
        slider.accessibilityHint = accessibilityHintText.isEmpty ? nil : accessibilityHintText
        slider.accessibilityIdentifier = accessibilityIdentifierText
        slider.accessibilityCustomActions = [
            UIAccessibilityCustomAction(name: resetLabel) { _ in
                context.coordinator.flushPendingInertia()
                slider.lastDragEndUptime = nil
                context.coordinator.parent.onDoubleTapReset()
                return true
            }
        ]
    }

    final class Coordinator: NSObject {
        var parent: HDRRenditionSlider
        private var isCoalescingInertia = false
        private var inertiaCloseWorkItem: DispatchWorkItem?
        init(_ parent: HDRRenditionSlider) { self.parent = parent }

        func flushPendingInertia() {
            guard isCoalescingInertia else { return }
            inertiaCloseWorkItem?.cancel()
            inertiaCloseWorkItem = nil
            isCoalescingInertia = false
            parent.onEditingChanged(false)
        }

        private func scheduleInertiaClose() {
            inertiaCloseWorkItem?.cancel()
            let item = DispatchWorkItem { [weak self] in
                guard let self, self.isCoalescingInertia else { return }
                self.isCoalescingInertia = false
                self.inertiaCloseWorkItem = nil
                self.parent.onEditingChanged(false)
            }
            inertiaCloseWorkItem = item
            DispatchQueue.main.asyncAfter(deadline: .now() + HDRRenditionUIKitSlider.inertiaSettleDelay, execute: item)
        }

        func stepBy(_ direction: Int, slider: HDRRenditionUIKitSlider) {
            flushPendingInertia()
            slider.lastDragEndUptime = nil
            let next = HDRRenditionSliderMath.snap(parent.value + Double(direction) * parent.step, to: parent.range, step: parent.step)
            slider.value = Float(next)
            guard next != parent.value else { return }
            parent.onEditingChanged(true)
            parent.value = next
            parent.onEditingChanged(false)
        }

        @objc func valueChanged(_ slider: HDRRenditionUIKitSlider) {
            guard !slider.suppressingFinishCallback else { return }
            if !slider.hasActivePointerInteraction {
                let snapped = HDRRenditionSliderMath.snap(Double(slider.value), to: parent.range, step: parent.step)
                slider.value = Float(snapped)
                let inInertiaWindow = isCoalescingInertia ||
                    slider.lastDragEndUptime.map {
                        ProcessInfo.processInfo.systemUptime - $0 <= HDRRenditionUIKitSlider.inertiaWindow
                    } == true
                if inInertiaWindow {
                    guard snapped != parent.value || isCoalescingInertia else { return }
                    if !isCoalescingInertia {
                        isCoalescingInertia = true
                        parent.onEditingChanged(true)
                    }
                    if parent.value != snapped {
                        parent.value = snapped
                    }
                    scheduleInertiaClose()
                    return
                }
                guard snapped != parent.value else { return }
                parent.onEditingChanged(true)
                parent.value = snapped
                parent.onEditingChanged(false)
                return
            }
            if slider.allowsDoubleTap && !slider.isActivelyDragging {
                return
            }
            if !slider.isSynthesizingManualDrag,
               abs(Double(slider.value) - Double(slider.dragStartValue)) > 1e-6 {
                slider.hasInternalValueChangeMovedSlider = true
            }
            commitCurrentSliderValue(slider)
        }

        func commitCurrentSliderValue(_ slider: HDRRenditionUIKitSlider) {
            slider.beginEditingIfNeeded()
            slider.committedDragOnCurrentTouch = true
            let snapped = HDRRenditionSliderMath.snap(Double(slider.value), to: parent.range, step: parent.step)
            if parent.value != snapped {
                parent.value = snapped
            }
        }

        @objc func touchFinished(_ slider: HDRRenditionUIKitSlider) {
            guard !slider.suppressingFinishCallback, !slider.isTracking, !slider.hasActiveDragGesture else { return }
            if slider.isActivelyDragging {
                let snapped = HDRRenditionSliderMath.snap(Double(slider.value), to: parent.range, step: parent.step)
                if parent.value != snapped {
                    parent.value = snapped
                }
                slider.committedDragOnCurrentTouch = true
            } else {
                slider.value = Float(parent.value)
            }
            slider.finishTrackingInteraction()
        }
    }
}

private final class HDRRenditionDoubleTapDelegate: NSObject, UIGestureRecognizerDelegate {
    weak var slider: UISlider?

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
        guard let slider else { return false }
        return otherGestureRecognizer.view === slider || (otherGestureRecognizer.view?.isDescendant(of: slider) ?? false)
    }
}

/// `UITapGestureRecognizer` subclass whose second tap enforces the same movement tolerance (~10pt) as
/// `HDRRenditionUIKitSlider`'s drag threshold. Tap 1 still allows stationary / micro-slide tap detection,
/// while tap 2 fails immediately once finger displacement reaches `secondTapMovementTolerance`.
private final class HDRRenditionDoubleTapGestureRecognizer: UITapGestureRecognizer {
    var secondTapMovementTolerance: CGFloat = 10
    private var completedTapCount = 0
    private var activeTouchDownPoint: CGPoint?

    override func reset() {
        completedTapCount = 0
        activeTouchDownPoint = nil
        super.reset()
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        super.touchesBegan(touches, with: event)
        guard state != .failed, state != .cancelled, let touch = touches.first else { return }
        activeTouchDownPoint = touch.location(in: view)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        if exceedsSecondTapTolerance(touches) {
            state = .failed
            return
        }
        super.touchesMoved(touches, with: event)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        if exceedsSecondTapTolerance(touches) {
            state = .failed
            return
        }
        activeTouchDownPoint = nil
        super.touchesEnded(touches, with: event)
        if state != .failed && state != .cancelled && state != .recognized {
            completedTapCount += 1
        }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        activeTouchDownPoint = nil
        super.touchesCancelled(touches, with: event)
    }

    private func exceedsSecondTapTolerance(_ touches: Set<UITouch>) -> Bool {
        guard completedTapCount >= 1,
              let start = activeTouchDownPoint,
              let touch = touches.first else { return false }
        let current = touch.location(in: view)
        return hypot(current.x - start.x, current.y - start.y) >= secondTapMovementTolerance
    }
}

/// Custom `UISlider` subclass that prioritizes double-tap reset, suppresses stationary/micro-wobble tap-1 jitter, and closes non-touch `.valueChanged` / VoiceOver `.adjustable` edits cleanly.
final class HDRRenditionUIKitSlider: UISlider {
    private static let dragThreshold: CGFloat = 10
    static let inertiaWindow: TimeInterval = 0.25
    static let inertiaSettleDelay: TimeInterval = 0.15

    var range: ClosedRange<Double> = 0...1
    var step: Double = 0.1
    var allowsDoubleTap = true {
        didSet { syncGestureConfiguration() }
    }
    var onEditingChanged: (Bool) -> Void = { _ in }
    var onCancelled: () -> Void = {}
    var onDoubleTapReset: () -> Void = {}
    var onStepDirection: (Int) -> Void = { _ in }
    var onBeforeNewInteraction: () -> Void = {}

    private let doubleTapDelegate = HDRRenditionDoubleTapDelegate()
    private lazy var doubleTapRecognizer: HDRRenditionDoubleTapGestureRecognizer = {
        let recognizer = HDRRenditionDoubleTapGestureRecognizer(target: self, action: #selector(handleDoubleTap))
        recognizer.numberOfTapsRequired = 2
        recognizer.secondTapMovementTolerance = Self.dragThreshold
        doubleTapDelegate.slider = self
        recognizer.delegate = doubleTapDelegate
        return recognizer
    }()

    private var downPoint: CGPoint?
    private(set) var dragStartValue: Float = 0
    private var hasActiveTouch = false
    private var didMoveBeyondThreshold = false
    private var editingActive = false
    var lastDragEndUptime: TimeInterval?
    var committedDragOnCurrentTouch = false
    var suppressingFinishCallback = false
    var hasInternalValueChangeMovedSlider = false
    var isSynthesizingManualDrag = false

    var isTrackingInteraction: Bool { editingActive }

    var hasActiveDragGesture: Bool {
        gestureRecognizers?.contains { recognizer in
            guard recognizer !== doubleTapRecognizer else { return false }
            return recognizer.state == .began || recognizer.state == .changed
        } ?? false
    }

    var hasActivePointerInteraction: Bool {
        isTracking || hasActiveTouch || downPoint != nil || hasActiveDragGesture
    }

    var isActivelyDragging: Bool {
        if didMoveBeyondThreshold { return true }
        return gestureRecognizers?.contains { recognizer in
            guard let pan = recognizer as? UIPanGestureRecognizer,
                  pan.state == .began || pan.state == .changed else { return false }
            let delta = pan.translation(in: self)
            return hypot(delta.x, delta.y) >= Self.dragThreshold
        } ?? false
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        addGestureRecognizer(doubleTapRecognizer)
        syncGestureConfiguration()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        addGestureRecognizer(doubleTapRecognizer)
        syncGestureConfiguration()
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        syncGestureConfiguration()
        if window == nil {
            onBeforeNewInteraction()
            lastDragEndUptime = nil
            resetTouchState()
        }
    }

    private func syncGestureConfiguration() {
        doubleTapRecognizer.isEnabled = allowsDoubleTap
    }

    private func resetTouchState() {
        downPoint = nil
        hasActiveTouch = false
        didMoveBeyondThreshold = false
        committedDragOnCurrentTouch = false
        hasInternalValueChangeMovedSlider = false
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        hasActiveTouch = true
        committedDragOnCurrentTouch = !allowsDoubleTap
        dragStartValue = value
        if let touch = touches.first {
            downPoint = touch.location(in: self)
        }
        didMoveBeyondThreshold = !allowsDoubleTap
        if !allowsDoubleTap {
            beginEditingIfNeeded()
        }
        super.touchesBegan(touches, with: event)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if let touch = touches.first {
            markDraggedIfMoved(touch)
        }
        super.touchesMoved(touches, with: event)
        if didMoveBeyondThreshold,
           !hasInternalValueChangeMovedSlider,
           let start = downPoint,
           let touch = touches.first {
            let track = trackRect(forBounds: bounds)
            let thumb = thumbRect(forBounds: bounds, trackRect: track, value: minimumValue)
            let travelWidth = max(track.width - thumb.width, 1)
            let deltaFraction = (touch.location(in: self).x - start.x) / travelWidth
            let raw = Double(dragStartValue) + Double(deltaFraction) * (range.upperBound - range.lowerBound)
            let nextValue = Float(HDRRenditionSliderMath.snap(raw, to: range, step: step))
            if value != nextValue {
                value = nextValue
                isSynthesizingManualDrag = true
                sendActions(for: .valueChanged)
                isSynthesizingManualDrag = false
            }
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesEnded(touches, with: event)
        finishTrackingInteraction()
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesCancelled(touches, with: event)
        if !hasActiveDragGesture {
            finishTrackingInteraction()
        }
    }

    override func continueTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
        markDraggedIfMoved(touch)
        return super.continueTracking(touch, with: event)
    }

    private func markDraggedIfMoved(_ touch: UITouch) {
        guard let start = downPoint, !didMoveBeyondThreshold else { return }
        let current = touch.location(in: self)
        if hypot(current.x - start.x, current.y - start.y) >= Self.dragThreshold {
            didMoveBeyondThreshold = true
            beginEditingIfNeeded()
        }
    }

    override func endTracking(_ touch: UITouch?, with event: UIEvent?) {
        super.endTracking(touch, with: event)
        finishTrackingInteraction()
    }

    override func cancelTracking(with event: UIEvent?) {
        super.cancelTracking(with: event)
        if !suppressingFinishCallback {
            finishTrackingInteraction()
        }
    }

    override func accessibilityIncrement() {
        guard isEnabled else { return }
        onStepDirection(1)
    }

    override func accessibilityDecrement() {
        guard isEnabled else { return }
        onStepDirection(-1)
    }

    func beginEditingIfNeeded() {
        guard !editingActive else { return }
        onBeforeNewInteraction()
        lastDragEndUptime = nil
        editingActive = true
        onEditingChanged(true)
    }

    func finishTrackingInteraction() {
        // UIKit 可能在底层 tracking 结束前先派发 touchesEnded 或 touchCancel。
        guard !isTracking, !hasActiveDragGesture else { return }
        let finishedDrag = didMoveBeyondThreshold || committedDragOnCurrentTouch
        resetTouchState()
        if finishedDrag {
            lastDragEndUptime = ProcessInfo.processInfo.systemUptime
            if allowsDoubleTap {
                // 拖拽结束即清除点击配对，下一次完整双击从新的第一击开始。
                doubleTapRecognizer.isEnabled = false
                syncGestureConfiguration()
            }
        }
        if editingActive {
            editingActive = false
            onEditingChanged(false)
        }
    }

    @objc private func handleDoubleTap(_ recognizer: UITapGestureRecognizer) {
        guard isEnabled, allowsDoubleTap, recognizer.state == .ended else { return }
        onBeforeNewInteraction()
        lastDragEndUptime = nil
        let wasEditing = editingActive
        suppressingFinishCallback = true
        super.cancelTracking(with: nil)
        resetTouchState()
        suppressingFinishCallback = false
        if wasEditing {
            editingActive = false
            onCancelled()
        }
        onDoubleTapReset()
    }

    override func gestureRecognizerShouldBegin(_ gestureRecognizer: UIGestureRecognizer) -> Bool {
        if gestureRecognizer === doubleTapRecognizer {
            return isEnabled && allowsDoubleTap
        }
        return super.gestureRecognizerShouldBegin(gestureRecognizer)
    }
}
#endif
