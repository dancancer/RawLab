import Foundation

public struct ToneCurveParametricInputConfiguration {
    public let read: () -> ToneCurveParametric
    public let readBlockSettings: (() -> ToneCurveSettings)?
    public let readLegacyPercent: () -> Double
    public let isHDR: Bool
    public let selectedSplit: ToneCurveParametricSplit?
    public let scope: String
    public let fine: Bool
    public let enabled: Bool
    public let isCurrent: () -> Bool
    public let prepare: () -> Bool
    public let begin: () -> Bool
    public let selectSplit: (ToneCurveParametricSplit?) -> Void
    public let activeBandChanged: (ToneCurveParametricBand?) -> Void
    public let change: (ToneCurveParametric) -> Void
    public let changeWithAlgorithm: ((ToneCurveParametric, ToneCurveAlgorithm) -> Void)?
    public let end: () -> Void
    public let cancel: () -> Void

    public init(
        read: @escaping () -> ToneCurveParametric,
        selectedSplit: ToneCurveParametricSplit?,
        scope: String,
        fine: Bool,
        enabled: Bool,
        isHDR: Bool = false,
        readBlockSettings: (() -> ToneCurveSettings)? = nil,
        readLegacyPercent: @escaping () -> Double = { 0 },
        isCurrent: @escaping () -> Bool,
        prepare: @escaping () -> Bool,
        begin: @escaping () -> Bool,
        selectSplit: @escaping (ToneCurveParametricSplit?) -> Void,
        activeBandChanged: @escaping (ToneCurveParametricBand?) -> Void = { _ in },
        change: @escaping (ToneCurveParametric) -> Void,
        changeWithAlgorithm: ((ToneCurveParametric, ToneCurveAlgorithm) -> Void)? = nil,
        end: @escaping () -> Void,
        cancel: @escaping () -> Void
    ) {
        self.read = read
        self.readBlockSettings = readBlockSettings
        self.readLegacyPercent = readLegacyPercent
        self.isHDR = isHDR
        self.selectedSplit = selectedSplit
        self.scope = scope
        self.fine = fine
        self.enabled = enabled
        self.isCurrent = isCurrent
        self.prepare = prepare
        self.begin = begin
        self.selectSplit = selectSplit
        self.activeBandChanged = activeBandChanged
        self.change = change
        self.changeWithAlgorithm = changeWithAlgorithm
        self.end = end
        self.cancel = cancel
    }

    internal func resolveAlgorithm(fallbackParametric: ToneCurveParametric) -> ToneCurveAlgorithm {
        let block = readBlockSettings?() ?? ToneCurveSettings(parametric: fallbackParametric)
        return ToneCurveSettings.resolveAlgorithmForInteraction(
            before: block,
            legacySCurve: readLegacyPercent() / 100.0,
            isHDR: isHDR,
            isLocalMask: false
        )
    }

    internal func applyChange(_ next: ToneCurveParametric, algorithm: ToneCurveAlgorithm) {
        if let changeWithAlgorithm {
            changeWithAlgorithm(next, algorithm)
        } else {
            change(next)
        }
    }
}

/// 参数曲线画布交互会话：支持在四段内上下拖动调值、在底边三个小三角上左右拖动/双击复位/方向键微调。
public final class ToneCurveParametricSession {
    public static let doubleTapResetInterval: TimeInterval = 0.35
    public static let significantMoveThreshold = 0.015
    public static let normalSplitKeyStep = 0.01
    public static let coarseSplitKeyStep = 0.05

    public var configuration: ToneCurveParametricInputConfiguration?
    private let now: () -> TimeInterval

    private enum DragTarget {
        case band(ToneCurveParametricBand)
        case split(ToneCurveParametricSplit)
    }

    private struct Drag {
        let config: ToneCurveParametricInputConfiguration
        let initial: ToneCurveParametric
        let resolvedAlgorithm: ToneCurveAlgorithm
        let target: DragTarget
        let startX: Double
        let startY: Double
        var anchorValue: Double
        var anchorPointer: Double
        var lastPointerX: Double
        var lastPointerY: Double
        var latestValue: Double
        var isFine: Bool
        var scale: Double { isFine ? 0.25 : 1.0 }
        let startTime: TimeInterval
        var movedSignificantly = false
    }

    private struct ArmedSplitReset {
        let scope: String
        let split: ToneCurveParametricSplit
        let time: TimeInterval
    }

    private var active: Drag?
    private var armedReset: ArmedSplitReset?

    public init(now: @escaping () -> TimeInterval = { ProcessInfo.processInfo.systemUptime }) {
        self.now = now
    }

    public var isActive: Bool { active != nil }

    public var draggingBand: ToneCurveParametricBand? {
        guard case .band(let band)? = active?.target else { return nil }
        return band
    }

    public var draggingSplit: ToneCurveParametricSplit? {
        guard case .split(let split)? = active?.target else { return nil }
        return split
    }

    public func configure(_ next: ToneCurveParametricInputConfiguration) {
        if let old = configuration {
            if old.scope != next.scope || !next.enabled {
                armedReset = nil
                cancel(deferred: true)
            } else if old.fine != next.fine, active != nil {
                setFine(next.fine)
            }
        }
        configuration = next
    }

    public func setFine(_ fine: Bool) {
        guard var drag = active else { return }
        let effectiveFine = fine || drag.config.fine
        guard drag.isFine != effectiveFine else { return }
        drag.anchorValue = drag.latestValue
        switch drag.target {
        case .band:
            drag.anchorPointer = drag.lastPointerY
        case .split:
            drag.anchorPointer = drag.lastPointerX
        }
        drag.isFine = effectiveFine
        active = drag
    }

    /// 检测指针是否命中最接近的底边分割三角（y 位于底边附近且横坐标在容差以内）。
    public func hitSplit(x: Double, y: Double, toleranceX: Double, splitHitMaxY: Double) -> ToneCurveParametricSplit? {
        guard let config = configuration, x.isFinite, y.isFinite, toleranceX > 0, y <= splitHitMaxY else {
            return nil
        }
        let param = config.read()
        guard let nearest = ToneCurveParametricSplit.allCases.min(by: {
            abs(param.value(for: $0) - x) < abs(param.value(for: $1) - x)
        }), abs(param.value(for: nearest) - x) <= toleranceX else {
            return nil
        }
        return nearest
    }

    @discardableResult
    public func begin(
        x: Double,
        y: Double,
        toleranceX: Double,
        splitHitMaxY: Double,
        fine: Bool = false
    ) -> Bool {
        guard active == nil, let config = configuration, config.enabled, config.isCurrent(),
              x.isFinite, y.isFinite, toleranceX > 0,
              config.prepare() else { return false }
        let timestamp = now()
        let armed = armedReset
        armedReset = nil
        let original = config.read()
        let resolvedAlgorithm = config.resolveAlgorithm(fallbackParametric: original)
        let effectiveFine = fine || config.fine

        if let split = hitSplit(x: x, y: y, toleranceX: toleranceX, splitHitMaxY: splitHitMaxY) {
            if let armed, armed.scope == config.scope, armed.split == split,
               timestamp >= armed.time, timestamp - armed.time <= Self.doubleTapResetInterval {
                let reset = original.resettingSplit(split)
                config.selectSplit(split)
                if reset != original {
                    guard config.begin() else { config.cancel(); return false }
                    config.applyChange(reset, algorithm: resolvedAlgorithm)
                    config.end()
                }
                return false
            }
            guard config.begin() else { config.cancel(); return false }
            config.selectSplit(split)
            config.activeBandChanged(nil)
            let startVal = original.value(for: split)
            active = Drag(
                config: config,
                initial: original,
                resolvedAlgorithm: resolvedAlgorithm,
                target: .split(split),
                startX: x,
                startY: y,
                anchorValue: startVal,
                anchorPointer: x,
                lastPointerX: x,
                lastPointerY: y,
                latestValue: startVal,
                isFine: effectiveFine,
                startTime: timestamp
            )
            return true
        }

        let clampedX = min(1.0, max(0.0, x))
        let band = original.band(at: clampedX)
        guard config.begin() else { config.cancel(); return false }
        config.selectSplit(nil)
        config.activeBandChanged(band)
        let startVal = original.value(for: band)
        active = Drag(
            config: config,
            initial: original,
            resolvedAlgorithm: resolvedAlgorithm,
            target: .band(band),
            startX: x,
            startY: y,
            anchorValue: startVal,
            anchorPointer: y,
            lastPointerX: x,
            lastPointerY: y,
            latestValue: startVal,
            isFine: effectiveFine,
            startTime: timestamp
        )
        return true
    }

    public func move(x: Double, y: Double, fine: Bool? = nil) {
        guard var drag = active else { return }
        guard drag.config.isCurrent() else { cancel(); return }
        if let fine {
            let effectiveFine = fine || drag.config.fine
            if drag.isFine != effectiveFine {
                drag.anchorValue = drag.latestValue
                switch drag.target {
                case .band: drag.anchorPointer = drag.lastPointerY
                case .split: drag.anchorPointer = drag.lastPointerX
                }
                drag.isFine = effectiveFine
            }
        }
        drag.lastPointerX = x
        drag.lastPointerY = y
        if hypot(x - drag.startX, y - drag.startY) > Self.significantMoveThreshold {
            drag.movedSignificantly = true
        }

        switch drag.target {
        case .band(let band):
            let amp = band.nominalAmplitude(for: drag.resolvedAlgorithm)
            let deltaBand = ((y - drag.anchorPointer) / amp) * 100.0 * drag.scale
            let next = drag.initial.settingBand(band, to: drag.anchorValue + deltaBand)
            drag.latestValue = next.value(for: band)
            active = drag
            drag.config.applyChange(next, algorithm: drag.resolvedAlgorithm)
        case .split(let split):
            let deltaSplit = (x - drag.anchorPointer) * drag.scale
            let next = drag.initial.settingSplit(split, to: drag.anchorValue + deltaSplit)
            drag.latestValue = next.value(for: split)
            active = drag
            drag.config.applyChange(next, algorithm: drag.resolvedAlgorithm)
        }
    }

    public func end() {
        guard let drag = active else { return }
        active = nil
        if case .split(let split) = drag.target, !drag.movedSignificantly {
            armedReset = ArmedSplitReset(scope: drag.config.scope, split: split, time: drag.startTime)
        } else {
            armedReset = nil
        }
        drag.config.activeBandChanged(nil)
        if drag.config.isCurrent() { drag.config.end() }
    }

    public func cancel(deferred: Bool = false) {
        armedReset = nil
        guard let drag = active else { return }
        active = nil
        drag.config.activeBandChanged(nil)
        if deferred {
            DispatchQueue.main.async { if drag.config.isCurrent() { drag.config.cancel() } }
        } else if drag.config.isCurrent() {
            drag.config.cancel()
        }
    }

    /// 选中分割三角时可用左右方向键调节（默认 1%，按住 Shift 5%）。
    @discardableResult
    public func key(horizontal: Double, coarse: Bool = false) -> Bool {
        armedReset = nil
        guard active == nil, horizontal != 0,
              let config = configuration, config.enabled, config.isCurrent(),
              let split = config.selectedSplit,
              config.prepare() else { return false }
        let original = config.read()
        let resolvedAlgorithm = config.resolveAlgorithm(fallbackParametric: original)
        let step = coarse ? Self.coarseSplitKeyStep : Self.normalSplitKeyStep
        let next = original.settingSplit(split, to: original.value(for: split) + horizontal * step)
        guard next != original, config.begin() else { return false }
        config.applyChange(next, algorithm: resolvedAlgorithm)
        config.end()
        return true
    }
}
