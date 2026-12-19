#if os(macOS)
import AppKit
import SwiftUI

struct HDRRenditionSlider: NSViewRepresentable {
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

    func makeNSView(context: Context) -> HDRRenditionAppKitSlider {
        let slider = HDRRenditionAppKitSlider()
        slider.isContinuous = true
        slider.controlSize = .small
        slider.target = context.coordinator
        slider.action = #selector(Coordinator.valueChanged(_:))
        return slider
    }

    func updateNSView(_ slider: HDRRenditionAppKitSlider, context: Context) {
        context.coordinator.parent = self
        slider.range = range
        slider.step = step
        slider.allowsDoubleTap = allowsDoubleTap
        slider.minValue = range.lowerBound
        slider.maxValue = range.upperBound
        slider.onEditingChanged = { active in context.coordinator.parent.onEditingChanged(active) }
        slider.onCommitValue = { next in context.coordinator.commit(next) }
        slider.onCancelled = { context.coordinator.parent.onCancelled() }
        slider.onDoubleTapReset = { context.coordinator.parent.onDoubleTapReset() }
        slider.onStepDirection = { direction, fine in context.coordinator.stepBy(direction, fine: fine) }
        if !slider.isTrackingInteraction {
            slider.doubleValue = value
        }
        slider.setAccessibilityLabel(accessibilityTitle)
        slider.setAccessibilityValueDescription(accessibilityValueText)
        slider.setAccessibilityHelp(accessibilityHintText.isEmpty ? nil : accessibilityHintText)
        slider.setAccessibilityIdentifier(accessibilityIdentifierText)
        slider.setAccessibilityCustomActions([
            NSAccessibilityCustomAction(name: resetLabel) {
                context.coordinator.parent.onDoubleTapReset()
                return true
            }
        ])
    }

    final class Coordinator: NSObject {
        var parent: HDRRenditionSlider
        init(_ parent: HDRRenditionSlider) { self.parent = parent }

        func commit(_ raw: Double) {
            let snapped = HDRRenditionSliderMath.snap(raw, to: parent.range, step: parent.step)
            if parent.value != snapped {
                parent.value = snapped
            }
        }

        func stepBy(_ direction: Int, fine: Bool) {
            let delta = fine ? parent.step : parent.step * 2
            let next = HDRRenditionSliderMath.snap(parent.value + Double(direction) * delta, to: parent.range, step: parent.step)
            guard next != parent.value else { return }
            parent.onEditingChanged(true)
            parent.value = next
            parent.onEditingChanged(false)
        }

        @objc func valueChanged(_ sender: NSSlider) {
            let next = HDRRenditionSliderMath.snap(sender.doubleValue, to: parent.range, step: parent.step)
            guard next != parent.value else { return }
            parent.onEditingChanged(true)
            parent.value = next
            parent.onEditingChanged(false)
        }
    }
}

/// Custom `NSSlider` subclass that swallows single-click track jumps on double-click and delegates resets directly.
final class HDRRenditionAppKitSlider: NSSlider {
    private static let dragThreshold: CGFloat = 5

    var range: ClosedRange<Double> = 0...1
    var step: Double = 0.1
    var allowsDoubleTap = true
    var onEditingChanged: (Bool) -> Void = { _ in }
    var onCommitValue: (Double) -> Void = { _ in }
    var onCancelled: () -> Void = {}
    var onDoubleTapReset: () -> Void = {}
    var onStepDirection: (Int, Bool) -> Void = { _, _ in }

    private var pendingClickWork: DispatchWorkItem?
    private var lastClickPoint: NSPoint?
    private var trackingPointer = false
    private var draggedDuringClick = false
    private var editingActive = false
    private var downPoint: NSPoint = .zero

    var isTrackingInteraction: Bool { trackingPointer }

    deinit {
        pendingClickWork?.cancel()
    }

    override func viewWillMove(toWindow newWindow: NSWindow?) {
        super.viewWillMove(toWindow: newWindow)
        if newWindow == nil { cancelPendingInteraction() }
    }

    private func cancelPendingInteraction() {
        pendingClickWork?.cancel()
        pendingClickWork = nil
        lastClickPoint = nil
        trackingPointer = false
        draggedDuringClick = false
        finishEditingIfNeeded()
    }

    private func finishEditingIfNeeded() {
        if editingActive {
            editingActive = false
            onEditingChanged(false)
        }
    }

    private func valueForPoint(_ viewPoint: NSPoint) -> Double {
        let inset = min(knobThickness / 2, bounds.width / 4)
        let usable = max(1, bounds.width - 2 * inset)
        let fraction = (viewPoint.x - inset) / usable
        return HDRRenditionSliderMath.value(at: fraction, in: range, step: step)
    }

    override func mouseDown(with event: NSEvent) {
        guard isEnabled else { return }
        let pt = convert(event.locationInWindow, from: nil)

        if !allowsDoubleTap {
            pendingClickWork?.cancel()
            pendingClickWork = nil
            lastClickPoint = nil
            trackingPointer = true
            draggedDuringClick = true
            editingActive = true
            onEditingChanged(true)
            let next = valueForPoint(pt)
            doubleValue = next
            onCommitValue(next)
            return
        }

        let isPairedSecondClick = pendingClickWork != nil
            && lastClickPoint.map { hypot(pt.x - $0.x, pt.y - $0.y) < Self.dragThreshold } == true
        if isPairedSecondClick {
            cancelPendingInteraction()
            onDoubleTapReset()
            return
        }

        pendingClickWork?.cancel()
        pendingClickWork = nil
        lastClickPoint = nil
        trackingPointer = true
        draggedDuringClick = false
        downPoint = pt
    }

    override func mouseDragged(with event: NSEvent) {
        guard isEnabled, trackingPointer else { return }
        let pt = convert(event.locationInWindow, from: nil)
        if !draggedDuringClick {
            guard hypot(pt.x - downPoint.x, pt.y - downPoint.y) >= Self.dragThreshold else { return }
            draggedDuringClick = true
            editingActive = true
            onEditingChanged(true)
        }
        let next = valueForPoint(pt)
        doubleValue = next
        onCommitValue(next)
    }

    override func mouseUp(with event: NSEvent) {
        guard trackingPointer else { return }
        trackingPointer = false
        let pt = convert(event.locationInWindow, from: nil)

        if draggedDuringClick {
            draggedDuringClick = false
            let next = valueForPoint(pt)
            doubleValue = next
            onCommitValue(next)
            finishEditingIfNeeded()
            return
        }

        let target = valueForPoint(pt)
        lastClickPoint = pt
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.pendingClickWork = nil
            self.lastClickPoint = nil
            self.onEditingChanged(true)
            self.doubleValue = target
            self.onCommitValue(target)
            self.onEditingChanged(false)
        }
        pendingClickWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + NSEvent.doubleClickInterval, execute: work)
    }

    override func keyDown(with event: NSEvent) {
        guard isEnabled else { super.keyDown(with: event); return }
        if [123, 124, 125, 126].contains(event.keyCode) {
            onStepDirection([124, 126].contains(event.keyCode) ? 1 : -1, event.modifierFlags.contains(.shift))
        } else {
            super.keyDown(with: event)
        }
    }

    override func accessibilityPerformIncrement() -> Bool {
        guard isEnabled else { return false }
        onStepDirection(1, true)
        return true
    }

    override func accessibilityPerformDecrement() -> Bool {
        guard isEnabled else { return false }
        onStepDirection(-1, true)
        return true
    }
}
#endif
