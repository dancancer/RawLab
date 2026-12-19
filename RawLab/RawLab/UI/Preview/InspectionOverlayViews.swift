import RawLabKit
import UIKit

final class PhotoSplitControl: UIControl {
    var position: CGFloat = 0.5 { didSet { accessibilityValue = "\(Int((position * 100).rounded()))%" } }
    var imageRect = CGRect.zero
    var lineX: CGFloat = 22
    var lineExclusionRects: [CGRect] = []
    var onChange: ((CGFloat) -> Void)?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isAccessibilityElement = true
        accessibilityIdentifier = "editor.compare.split"
        accessibilityTraits = [.adjustable]
        backgroundColor = .clear
        addGestureRecognizer(UIPanGestureRecognizer(target: self, action: #selector(drag(_:))))
        accessibilityCustomActions = [UIAccessibilityCustomAction(name: L10n.text("重置分割线"), target: self, selector: #selector(resetSplit))]
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    @objc private func drag(_ recognizer: UIPanGestureRecognizer) {
        guard imageRect.width > 0 else { return }
        if recognizer.state == .began { becomeFirstResponder() }
        let x = recognizer.location(in: superview).x
        onChange?((x - imageRect.minX) / imageRect.width)
    }
    @objc private func resetSplit() -> Bool { onChange?(0.5); return true }
    override func accessibilityIncrement() { onChange?(position + 0.05) }
    override func accessibilityDecrement() { onChange?(position - 0.05) }
    override var canBecomeFirstResponder: Bool { true }
    override var keyCommands: [UIKeyCommand]? {
        [UIKeyCommand(input: UIKeyCommand.inputLeftArrow, modifierFlags: [], action: #selector(stepLeft)),
         UIKeyCommand(input: UIKeyCommand.inputRightArrow, modifierFlags: [], action: #selector(stepRight)),
         UIKeyCommand(input: UIKeyCommand.inputHome, modifierFlags: [], action: #selector(home))]
    }
    @objc private func stepLeft() { accessibilityDecrement() }
    @objc private func stepRight() { accessibilityIncrement() }
    @objc private func home() { _ = resetSplit() }
    override func draw(_ rect: CGRect) {
        UIColor.white.setFill()
        let line = CGRect(x: lineX - 1, y: 0, width: 2, height: bounds.height)
        let exclusions = lineExclusionRects.map { $0.intersection(line) }
            .filter { !$0.isNull && !$0.isEmpty }.sorted { $0.minY < $1.minY }
        var start: CGFloat = 0
        for exclusion in exclusions {
            if exclusion.minY > start {
                UIBezierPath(rect: CGRect(x: line.minX, y: start, width: line.width, height: exclusion.minY - start)).fill()
            }
            start = max(start, exclusion.maxY)
        }
        if start < line.maxY {
            UIBezierPath(rect: CGRect(x: line.minX, y: start, width: line.width, height: line.maxY - start)).fill()
        }
    }
}

final class PhotoHoldRecognizer: UILongPressGestureRecognizer {
    private var origin: CGPoint?
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        if (event.allTouches?.filter { $0.phase != .ended && $0.phase != .cancelled }.count ?? 0) > 1 {
            state = state == .began || state == .changed ? .cancelled : .failed
            return
        }
        origin = touches.first?.location(in: view)
        super.touchesBegan(touches, with: event)
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        if let origin, let point = touches.first?.location(in: view),
           hypot(point.x - origin.x, point.y - origin.y) > allowableMovement {
            state = state == .began || state == .changed ? .cancelled : .failed
            return
        }
        super.touchesMoved(touches, with: event)
    }
    override func reset() { origin = nil; super.reset() }
}

// 只观察窗口内触点，不识别或抢占控件；第二触点即使落在 toolbar 也结束 hold。
final class PhotoTouchMonitor: UIGestureRecognizer {
    var onMultipleTouches: (() -> Void)?
    override init(target: Any?, action: Selector?) {
        super.init(target: target, action: action)
        cancelsTouchesInView = false
        delaysTouchesBegan = false
        delaysTouchesEnded = false
    }
    convenience init() { self.init(target: nil, action: nil) }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        if (event.allTouches?.filter { $0.phase != .ended && $0.phase != .cancelled }.count ?? 0) > 1 { onMultipleTouches?() }
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        if (event.allTouches?.filter { $0.phase != .ended && $0.phase != .cancelled }.count ?? 0) == 0 { state = .failed }
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        onMultipleTouches?()
        state = .failed
    }
}

final class InspectionReticleView: UIView {
    override init(frame: CGRect) {
        super.init(frame: frame)
        configureView()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        configureView()
    }

    private func configureView() {
        isOpaque = false
        backgroundColor = .clear
        contentScaleFactor = UIScreen.main.scale
        isUserInteractionEnabled = false
        contentMode = .redraw
    }

    override func draw(_ rect: CGRect) {
        guard let ctx = UIGraphicsGetCurrentContext() else { return }
        let center = CGPoint(x: bounds.midX, y: bounds.midY)
        let ringRadius: CGFloat = 6.5
        let tickInner: CGFloat = 3.5
        let tickOuter: CGFloat = 11.0

        func addReticlePath(to ctx: CGContext) {
            ctx.addEllipse(in: CGRect(
                x: center.x - ringRadius,
                y: center.y - ringRadius,
                width: ringRadius * 2,
                height: ringRadius * 2
            ))
            ctx.move(to: CGPoint(x: center.x - tickOuter, y: center.y))
            ctx.addLine(to: CGPoint(x: center.x - tickInner, y: center.y))
            ctx.move(to: CGPoint(x: center.x + tickInner, y: center.y))
            ctx.addLine(to: CGPoint(x: center.x + tickOuter, y: center.y))
            ctx.move(to: CGPoint(x: center.x, y: center.y - tickOuter))
            ctx.addLine(to: CGPoint(x: center.x, y: center.y - tickInner))
            ctx.move(to: CGPoint(x: center.x, y: center.y + tickInner))
            ctx.addLine(to: CGPoint(x: center.x, y: center.y + tickOuter))
        }

        // Pass 1: crisp dark halo underneath
        ctx.saveGState()
        ctx.setStrokeColor(UIColor.black.withAlphaComponent(0.85).cgColor)
        ctx.setLineWidth(3.0)
        ctx.setLineCap(.round)
        ctx.beginPath()
        addReticlePath(to: ctx)
        ctx.strokePath()

        let dotHaloRadius: CGFloat = 1.9
        ctx.setFillColor(UIColor.black.withAlphaComponent(0.85).cgColor)
        ctx.fillEllipse(in: CGRect(
            x: center.x - dotHaloRadius,
            y: center.y - dotHaloRadius,
            width: dotHaloRadius * 2,
            height: dotHaloRadius * 2
        ))
        ctx.restoreGState()

        // Pass 2: bright yellow optical reticle foreground
        ctx.saveGState()
        ctx.setStrokeColor(UIColor.systemYellow.cgColor)
        ctx.setLineWidth(1.4)
        ctx.setLineCap(.butt)
        ctx.beginPath()
        addReticlePath(to: ctx)
        ctx.strokePath()

        let dotRadius: CGFloat = 1.1
        ctx.setFillColor(UIColor.systemYellow.cgColor)
        ctx.fillEllipse(in: CGRect(
            x: center.x - dotRadius,
            y: center.y - dotRadius,
            width: dotRadius * 2,
            height: dotRadius * 2
        ))
        ctx.restoreGState()
    }
}

final class FocusPointOverlayView: UIView {
    var projection: FocusPointProjection?
    var imageBounds: CGRect = .zero

    override init(frame: CGRect) {
        super.init(frame: frame)
        configureView()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        configureView()
    }

    private func configureView() {
        isOpaque = false
        backgroundColor = .clear
        clipsToBounds = true
        contentScaleFactor = UIScreen.main.scale
        isUserInteractionEnabled = false
        contentMode = .redraw
    }

    override func draw(_ rect: CGRect) {
        guard let ctx = UIGraphicsGetCurrentContext(),
              let projection,
              projection.visible,
              imageBounds.width > 0,
              imageBounds.height > 0 else { return }
        let cx = imageBounds.minX + CGFloat(projection.normX) * imageBounds.width
        let cy = imageBounds.minY + CGFloat(projection.normY) * imageBounds.height
        guard cx.isFinite, cy.isFinite else { return }

        let afColor = UIColor(red: 0.24, green: 0.92, blue: 0.45, alpha: 1.0)
        let haloColor = UIColor.black.withAlphaComponent(0.72)

        func addCornerBrackets(to path: CGMutablePath, rect: CGRect, leg: CGFloat) {
            path.move(to: CGPoint(x: rect.minX, y: rect.minY + leg))
            path.addLine(to: CGPoint(x: rect.minX, y: rect.minY))
            path.addLine(to: CGPoint(x: rect.minX + leg, y: rect.minY))

            path.move(to: CGPoint(x: rect.maxX - leg, y: rect.minY))
            path.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
            path.addLine(to: CGPoint(x: rect.maxX, y: rect.minY + leg))

            path.move(to: CGPoint(x: rect.maxX, y: rect.maxY - leg))
            path.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
            path.addLine(to: CGPoint(x: rect.maxX - leg, y: rect.maxY))

            path.move(to: CGPoint(x: rect.minX + leg, y: rect.maxY))
            path.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
            path.addLine(to: CGPoint(x: rect.minX, y: rect.maxY - leg))
        }

        if projection.hasBox, projection.normWidth > 0, projection.normHeight > 0 {
            let w = max(14, CGFloat(projection.normWidth) * imageBounds.width)
            let h = max(14, CGFloat(projection.normHeight) * imageBounds.height)
            let boxRect = CGRect(x: cx - w * 0.5, y: cy - h * 0.5, width: w, height: h)
            let corner = max(4, min(14, min(w, h) * 0.28))

            ctx.saveGState()
            ctx.setStrokeColor(haloColor.cgColor)
            ctx.setLineWidth(2.5)
            ctx.stroke(boxRect)
            ctx.setStrokeColor(afColor.withAlphaComponent(0.65).cgColor)
            ctx.setLineWidth(1.0)
            ctx.stroke(boxRect)
            ctx.restoreGState()

            let brackets = CGMutablePath()
            addCornerBrackets(to: brackets, rect: boxRect, leg: corner)
            let crossHalf = min(4.0, min(w, h) * 0.2)
            brackets.move(to: CGPoint(x: cx - crossHalf, y: cy))
            brackets.addLine(to: CGPoint(x: cx + crossHalf, y: cy))
            brackets.move(to: CGPoint(x: cx, y: cy - crossHalf))
            brackets.addLine(to: CGPoint(x: cx, y: cy + crossHalf))

            ctx.saveGState()
            ctx.setLineCap(.round)
            ctx.setLineJoin(.round)
            ctx.setStrokeColor(haloColor.cgColor)
            ctx.setLineWidth(3.5)
            ctx.addPath(brackets)
            ctx.strokePath()
            ctx.restoreGState()

            ctx.saveGState()
            ctx.setLineCap(.butt)
            ctx.setLineJoin(.miter)
            ctx.setStrokeColor(afColor.cgColor)
            ctx.setLineWidth(1.75)
            ctx.addPath(brackets)
            ctx.strokePath()
            ctx.restoreGState()
        } else {
            let side: CGFloat = 22
            let reticleRect = CGRect(x: cx - side * 0.5, y: cy - side * 0.5, width: side, height: side)
            let reticle = CGMutablePath()
            addCornerBrackets(to: reticle, rect: reticleRect, leg: 6)
            reticle.move(to: CGPoint(x: cx - 5, y: cy))
            reticle.addLine(to: CGPoint(x: cx + 5, y: cy))
            reticle.move(to: CGPoint(x: cx, y: cy - 5))
            reticle.addLine(to: CGPoint(x: cx, y: cy + 5))

            ctx.saveGState()
            ctx.setLineCap(.round)
            ctx.setLineJoin(.round)
            ctx.setStrokeColor(haloColor.cgColor)
            ctx.setLineWidth(3.5)
            ctx.addPath(reticle)
            ctx.strokePath()
            ctx.restoreGState()

            ctx.saveGState()
            ctx.setLineCap(.butt)
            ctx.setLineJoin(.miter)
            ctx.setStrokeColor(afColor.cgColor)
            ctx.setLineWidth(1.75)
            ctx.addPath(reticle)
            ctx.strokePath()

            let dotRect = CGRect(x: cx - 1.75, y: cy - 1.75, width: 3.5, height: 3.5)
            ctx.setFillColor(afColor.cgColor)
            ctx.fillEllipse(in: dotRect)
            ctx.restoreGState()
        }
    }
}
