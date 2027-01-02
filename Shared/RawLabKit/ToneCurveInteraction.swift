import Foundation

public struct ToneCurveInputConfiguration {
    public let read: () -> ToneCurveSettings
    public let selected: Int?
    public let scope: String
    public let fine: Bool
    public let enabled: Bool
    public let isHDR: Bool
    public let isLocalMask: Bool
    public let readBlockSettings: (() -> ToneCurveSettings)?
    public let readBlockLegacyPercent: (() -> Double)?
    public let readLegacyPercent: () -> Double
    public let clearLegacy: () -> Void
    public let evaluateY: ((ToneCurveSettings, Double) -> Double)?
    public let isCurrent: () -> Bool
    public let prepare: () -> Bool
    public let begin: () -> Bool
    public let select: (Int?) -> Void
    public let change: (ToneCurveSettings) -> Void
    public let end: () -> Void
    public let cancel: () -> Void

    public init(
        read: @escaping () -> ToneCurveSettings,
        selected: Int?,
        scope: String,
        fine: Bool,
        enabled: Bool,
        isHDR: Bool = false,
        isLocalMask: Bool = false,
        readBlockSettings: (() -> ToneCurveSettings)? = nil,
        readBlockLegacyPercent: (() -> Double)? = nil,
        readLegacyPercent: @escaping () -> Double = { 0 },
        clearLegacy: @escaping () -> Void = {},
        evaluateY: ((ToneCurveSettings, Double) -> Double)? = nil,
        isCurrent: @escaping () -> Bool,
        prepare: @escaping () -> Bool,
        begin: @escaping () -> Bool,
        select: @escaping (Int?) -> Void,
        change: @escaping (ToneCurveSettings) -> Void,
        end: @escaping () -> Void,
        cancel: @escaping () -> Void
    ) {
        self.read = read
        self.selected = selected
        self.scope = scope
        self.fine = fine
        self.enabled = enabled
        self.isHDR = isHDR; self.isLocalMask = isLocalMask
        self.readBlockSettings = readBlockSettings; self.readBlockLegacyPercent = readBlockLegacyPercent
        self.readLegacyPercent = readLegacyPercent; self.clearLegacy = clearLegacy
        self.evaluateY = evaluateY; self.isCurrent = isCurrent
        self.prepare = prepare; self.begin = begin
        self.select = select; self.change = change; self.end = end; self.cancel = cancel
    }

    /// 兼容未迁移的整数选中索引调用方（如 iOS 现行面板）。
    public init(
        read: @escaping () -> ToneCurveSettings,
        selected: Int,
        scope: String,
        fine: Bool,
        enabled: Bool,
        isCurrent: @escaping () -> Bool,
        prepare: @escaping () -> Bool,
        begin: @escaping () -> Bool,
        select: @escaping (Int) -> Void,
        change: @escaping (ToneCurveSettings) -> Void,
        end: @escaping () -> Void,
        cancel: @escaping () -> Void
    ) {
        self.init(
            read: read,
            selected: selected >= 0 ? selected : nil,
            scope: scope,
            fine: fine,
            enabled: enabled,
            isCurrent: isCurrent,
            prepare: prepare,
            begin: begin,
            select: { select($0 ?? 0) },
            change: change,
            end: end,
            cancel: cancel
        )
    }
}

public final class ToneCurveInputSession {
    public static let dragOutDeleteMargin = 0.12
    public static let doubleTapDeleteInterval: TimeInterval = 0.35
    public static let significantMoveThreshold = 0.02
    public static let normalKeyStep = 1.0 / 255.0
    public static let coarseKeyStep = 10.0 / 255.0

    public static func isOutsideDeleteBounds(x: Double, y: Double) -> Bool {
        let m = dragOutDeleteMargin
        return x < -m || x > 1.0 + m || y < -m || y > 1.0 + m
    }

    /// 纯 Swift 分段线性兜底求值（未注入原生样条求值器时供单测使用，兼容非单调下降段）。
    public static func fallbackEvaluateY(_ curve: ToneCurveSettings, at x: Double) -> Double {
        let clampedX = min(1.0, max(0.0, x))
        let pts = curve.mode == .custom ? curve.points : ToneCurveShape.identity.points
        guard pts.count >= 2 else { return clampedX }
        if clampedX <= pts[0].x { return pts[0].y }
        if clampedX >= pts[pts.count - 1].x { return pts[pts.count - 1].y }
        for i in 0..<(pts.count - 1) {
            let a = pts[i], b = pts[i + 1]
            if clampedX <= b.x {
                let span = b.x - a.x
                guard span > 1e-12 else { return a.y }
                let lo = min(a.y, b.y), hi = max(a.y, b.y)
                return min(hi, max(lo, a.y + (b.y - a.y) * ((clampedX - a.x) / span)))
            }
        }
        return clampedX
    }

    public var configuration: ToneCurveInputConfiguration?
    private let now: () -> TimeInterval

    private struct Drag {
        let config: ToneCurveInputConfiguration
        let rawOriginal: ToneCurveSettings
        let initial: ToneCurveSettings
        let index: Int
        let startX: Double
        let startY: Double
        var anchorPoint: ToneCurvePoint
        var anchorPointerX: Double
        var anchorPointerY: Double
        var lastPointerX: Double
        var lastPointerY: Double
        var isFine: Bool
        var scale: Double { isFine ? 0.25 : 1.0 }
        let hitExistingInterior: Bool
        let startTime: TimeInterval
        var latestPoint: ToneCurvePoint
        var movedSignificantly = false
        var removedByDragOut = false
        var pendingLegacyMaterialization = false
        var transactionBegun = true
    }

    private struct ArmedDelete {
        let scope: String
        let index: Int
        let point: ToneCurvePoint
        let time: TimeInterval
    }

    private var active: Drag?
    private var armedDelete: ArmedDelete?

    public init(now: @escaping () -> TimeInterval = { ProcessInfo.processInfo.systemUptime }) {
        self.now = now
    }

    public var isActive: Bool { active != nil }

    public func configure(_ next: ToneCurveInputConfiguration) {
        if let old = configuration {
            if old.scope != next.scope || !next.enabled {
                armedDelete = nil
                cancel(deferred: true)
            } else if old.fine != next.fine, active != nil {
                setFine(next.fine)
            }
        }
        configuration = next
    }

    /// 拖动中途按下或松开 Option / Shift 时只切换速度，不取消拖动也不跳变。
    public func setFine(_ fine: Bool) {
        guard var drag = active else { return }
        let effectiveFine = fine || drag.config.fine
        guard drag.isFine != effectiveFine else { return }
        if !drag.removedByDragOut {
            drag.anchorPoint = drag.latestPoint
            drag.anchorPointerX = drag.lastPointerX
            drag.anchorPointerY = drag.lastPointerY
        }
        drag.isFine = effectiveFine
        active = drag
    }

    public func hitPointIndex(x: Double, y: Double, toleranceX: Double, toleranceY: Double) -> Int? {
        guard let config = configuration, x.isFinite, y.isFinite, toleranceX > 0, toleranceY > 0 else { return nil }
        let current = config.read()
        guard current.mode == .custom else { return nil }
        guard let nearest = current.points.enumerated().min(by: {
            distance($0.element, x, y, toleranceX, toleranceY) < distance($1.element, x, y, toleranceX, toleranceY)
        }), distance(nearest.element, x, y, toleranceX, toleranceY) <= 1 else {
            return nil
        }
        return nearest.offset
    }

    public func hitInteriorPointIndex(x: Double, y: Double, toleranceX: Double, toleranceY: Double) -> Int? {
        guard let config = configuration,
              let idx = hitPointIndex(x: x, y: y, toleranceX: toleranceX, toleranceY: toleranceY),
              config.read().isInterior(idx) else { return nil }
        return idx
    }

    @discardableResult
    public func begin(x: Double, y: Double, toleranceX: Double, toleranceY: Double, fine: Bool = false) -> Bool {
        guard active == nil, let config = configuration, config.enabled, config.isCurrent(),
              x.isFinite, y.isFinite, toleranceX > 0, toleranceY > 0,
              config.prepare() else { return false }
        let timestamp = now()
        let armed = armedDelete
        armedDelete = nil

        let rawOriginal = config.read()
        let legacyPct = config.readLegacyPercent()
        let blockBefore = config.readBlockSettings?() ?? rawOriginal
        let resolvedAlgorithm = ToneCurveSettings.resolveAlgorithmForInteraction(
            before: blockBefore,
            legacySCurve: (config.readBlockLegacyPercent?() ?? legacyPct) / 100.0,
            isHDR: config.isHDR,
            isLocalMask: config.isLocalMask
        )
        let convertedLegacy: Bool
        var original: ToneCurveSettings
        if rawOriginal.mode == .legacy {
            let shape = abs(legacyPct) > 1e-6
                ? ToneCurveShape.fromLegacySCurve(percent: legacyPct, isHDR: config.isHDR)
                : .identity
            original = rawOriginal.replacing(.rgb, with: shape)
            convertedLegacy = abs(legacyPct) > 1e-6
        } else {
            original = rawOriginal
            convertedLegacy = false
        }
        original.algorithm = resolvedAlgorithm

        if !convertedLegacy,
           let armed, armed.scope == config.scope,
           timestamp >= armed.time, timestamp - armed.time <= Self.doubleTapDeleteInterval,
           original.points.indices.contains(armed.index),
           original.isInterior(armed.index),
           original.points[armed.index] == armed.point,
           distance(armed.point, x, y, toleranceX, toleranceY) <= 1 {
            let removed = original.removing(index: armed.index)
            guard removed != original, config.begin() else { config.cancel(); return false }
            config.change(removed)
            config.select(Self.selectionAfterRemoving(index: armed.index, in: removed))
            config.end()
            return false
        }

        let nearest = original.points.enumerated().min { a, b in
            distance(a.element, x, y, toleranceX, toleranceY) < distance(b.element, x, y, toleranceX, toleranceY)
        }
        var initial = original
        let index: Int
        let hitExistingNode: Bool
        let hitExistingInterior: Bool
        if let nearest, distance(nearest.element, x, y, toleranceX, toleranceY) <= 1 {
            index = nearest.offset
            hitExistingNode = true
            hitExistingInterior = !convertedLegacy && original.isInterior(index)
        } else {
            let clampedX = min(1.0, max(0.0, x))
            let curveY = (config.evaluateY ?? Self.fallbackEvaluateY)(original, clampedX)
            initial = initial.inserting(x: clampedX, y: curveY)
            guard initial != original,
                  let inserted = initial.points.firstIndex(where: { $0.x == clampedX }) else { return false }
            index = inserted
            hitExistingNode = false
            hitExistingInterior = false
        }

        let startPoint = initial.points[index]
        let effectiveFine = fine || config.fine
        // 旧 S 曲线仅点在 5 个节点之一且尚未拖动时，暂不换算也不开启撤销事务；一旦移动才换算并合并为一步撤销。
        if convertedLegacy && hitExistingNode {
            active = Drag(
                config: config,
                rawOriginal: rawOriginal,
                initial: initial,
                index: index,
                startX: x,
                startY: y,
                anchorPoint: startPoint,
                anchorPointerX: x,
                anchorPointerY: y,
                lastPointerX: x,
                lastPointerY: y,
                isFine: effectiveFine,
                hitExistingInterior: false,
                startTime: timestamp,
                latestPoint: startPoint,
                pendingLegacyMaterialization: true,
                transactionBegun: false
            )
            return true
        }

        guard config.begin() else { config.cancel(); return false }
        if convertedLegacy {
            config.clearLegacy()
        }
        config.select(index)
        active = Drag(
            config: config,
            rawOriginal: rawOriginal,
            initial: initial,
            index: index,
            startX: x,
            startY: y,
            anchorPoint: startPoint,
            anchorPointerX: x,
            anchorPointerY: y,
            lastPointerX: x,
            lastPointerY: y,
            isFine: effectiveFine,
            hitExistingInterior: hitExistingInterior,
            startTime: timestamp,
            latestPoint: startPoint,
            pendingLegacyMaterialization: false,
            transactionBegun: true
        )
        if initial != rawOriginal {
            config.change(initial)
        }
        return true
    }

    @discardableResult
    public func removePoint(index: Int) -> Bool {
        cancel()
        armedDelete = nil
        guard let config = configuration, config.enabled, config.isCurrent(),
              config.prepare() else { return false }
        let original = config.read()
        guard original.mode == .custom, original.isInterior(index) else { return false }
        let removed = original.removing(index: index)
        guard removed != original, config.begin() else { config.cancel(); return false }
        config.change(removed)
        config.select(Self.selectionAfterRemoving(index: index, in: removed))
        config.end()
        return true
    }

    @discardableResult
    public func removePoint(x: Double, y: Double, toleranceX: Double, toleranceY: Double) -> Bool {
        guard let idx = hitInteriorPointIndex(x: x, y: y, toleranceX: toleranceX, toleranceY: toleranceY) else {
            return false
        }
        return removePoint(index: idx)
    }

    private static func selectionAfterRemoving(index: Int, in curve: ToneCurveSettings) -> Int? {
        guard !curve.master.isIdentity, !curve.points.isEmpty else { return nil }
        return min(index, max(0, curve.points.count - 1))
    }

    private func distance(_ point: ToneCurvePoint, _ x: Double, _ y: Double, _ tx: Double, _ ty: Double) -> Double {
        let dx = (point.x - x) / tx, dy = (point.y - y) / ty
        return dx * dx + dy * dy
    }

    public func move(x: Double, y: Double, fine: Bool? = nil) {
        guard var drag = active else { return }
        guard drag.config.isCurrent() else { cancel(); return }
        if let fine {
            let effectiveFine = fine || drag.config.fine
            if drag.isFine != effectiveFine {
                if !drag.removedByDragOut {
                    drag.anchorPoint = drag.latestPoint
                    drag.anchorPointerX = drag.lastPointerX
                    drag.anchorPointerY = drag.lastPointerY
                }
                drag.isFine = effectiveFine
            }
        }
        drag.lastPointerX = x
        drag.lastPointerY = y
        if hypot(x - drag.startX, y - drag.startY) > Self.significantMoveThreshold {
            drag.movedSignificantly = true
        }
        if drag.pendingLegacyMaterialization {
            guard x != drag.startX || y != drag.startY else {
                active = drag
                return
            }
            guard drag.config.begin() else {
                active = nil
                drag.config.cancel()
                return
            }
            drag.config.clearLegacy()
            drag.config.select(drag.index)
            drag.pendingLegacyMaterialization = false
            drag.transactionBegun = true
        }
        if drag.initial.isInterior(drag.index) && Self.isOutsideDeleteBounds(x: x, y: y) {
            let removed = drag.initial.removing(index: drag.index)
            drag.removedByDragOut = true
            active = drag
            drag.config.select(Self.selectionAfterRemoving(index: drag.index, in: removed))
            drag.config.change(removed)
            return
        }
        let wasRemoved = drag.removedByDragOut
        drag.removedByDragOut = false
        let targetX = drag.anchorPoint.x + (x - drag.anchorPointerX) * drag.scale
        let targetY = drag.anchorPoint.y + (y - drag.anchorPointerY) * drag.scale
        let moved = drag.initial.moving(index: drag.index, x: targetX, y: targetY)
        drag.latestPoint = moved.points[drag.index]
        active = drag
        if wasRemoved { drag.config.select(drag.index) }
        drag.config.change(moved)
    }

    public func end() {
        guard let drag = active else { return }
        active = nil
        guard drag.transactionBegun else {
            armedDelete = nil
            return
        }
        if drag.hitExistingInterior && !drag.movedSignificantly && !drag.removedByDragOut {
            armedDelete = ArmedDelete(
                scope: drag.config.scope,
                index: drag.index,
                point: drag.latestPoint,
                time: drag.startTime
            )
        } else {
            armedDelete = nil
        }
        if drag.config.isCurrent() { drag.config.end() }
    }

    public func cancel(deferred: Bool = false) {
        armedDelete = nil
        guard let drag = active else { return }
        active = nil
        guard drag.transactionBegun else { return }
        if deferred {
            DispatchQueue.main.async { if drag.config.isCurrent() { drag.config.cancel() } }
        } else if drag.config.isCurrent() {
            drag.config.cancel()
        }
    }

    /// 键盘方向键与 Delete：默认步长 1/255，按住 Shift（coarse = true）步长 10/255；未选中任何点时忽略。
    public func key(horizontal: Double = 0, vertical: Double = 0, coarse: Bool = false, remove: Bool = false) {
        armedDelete = nil
        guard active == nil, let config = configuration, config.enabled, config.isCurrent(),
              let selected = config.selected,
              config.prepare() else { return }
        let rawOriginal = config.read()
        let legacyPct = config.readLegacyPercent()
        let blockBefore = config.readBlockSettings?() ?? rawOriginal
        let resolvedAlgorithm = ToneCurveSettings.resolveAlgorithmForInteraction(
            before: blockBefore,
            legacySCurve: (config.readBlockLegacyPercent?() ?? legacyPct) / 100.0,
            isHDR: config.isHDR,
            isLocalMask: config.isLocalMask
        )
        var original: ToneCurveSettings
        if rawOriginal.mode == .legacy {
            guard abs(legacyPct) <= 1e-6 else { return }
            original = rawOriginal.replacing(.rgb, with: .identity)
        } else {
            original = rawOriginal
        }
        original.algorithm = resolvedAlgorithm
        guard original.mode == .custom, original.points.indices.contains(selected) else { return }
        if remove {
            guard original.isInterior(selected) else { return }
        } else {
            guard (horizontal != 0 || vertical != 0),
                  (horizontal == 0 || original.canMoveX(selected)) &&
                  (vertical == 0 || original.canMoveY(selected)) else { return }
        }
        let point = original.points[selected]
        let step = coarse ? Self.coarseKeyStep : Self.normalKeyStep
        let next = remove
            ? original.removing(index: selected)
            : original.moving(index: selected, x: point.x + horizontal * step, y: point.y + vertical * step)
        guard next != original, config.begin() else { return }
        config.change(next)
        if remove {
            config.select(Self.selectionAfterRemoving(index: selected, in: next))
        }
        config.end()
    }
}

public struct CurveTargetDrag {
    public let before: ToneCurveSettings
    public let channel: ToneCurveChannel
    public let isParametric: Bool
    public let convertedFromLegacy: Bool
    public let insertedNewPoint: Bool
    public let initial: ToneCurveSettings
    public let pointIndex: Int
    public let parametricBand: ToneCurveParametricBand?
    public let sample: HSLTargetSample

    public static func targetValue(
        sample: HSLTargetSample,
        channel: ToneCurveChannel,
        isHDR: Bool
    ) -> Double? {
        guard (sample.availability == .available || sample.availability == .nearGray),
              sample.rgb.count == 3,
              sample.rgb.allSatisfy(\.isFinite) else { return nil }
        let raw: Double
        switch channel {
        case .rgb:
            raw = 0.2126 * sample.rgb[0] + 0.7152 * sample.rgb[1] + 0.0722 * sample.rgb[2]
        case .red:
            raw = sample.rgb[0]
        case .green:
            raw = sample.rgb[1]
        case .blue:
            raw = sample.rgb[2]
        }
        if isHDR {
            guard raw > 0 else { return 0.0 }
            let stops = log2(raw)
            return min(1.0, max(0.0, (stops + 8.0) / 16.0))
        }
        return min(1.0, max(0.0, raw))
    }

    public static func invertSampledCurve(_ yOut: Double, samples: [ToneCurvePoint]) -> Double {
        guard samples.count >= 2, yOut.isFinite else { return min(1.0, max(0.0, yOut)) }
        for i in 0..<(samples.count - 1) {
            let a = samples[i], b = samples[i + 1]
            let lo = min(a.y, b.y), hi = max(a.y, b.y)
            if yOut >= lo && yOut <= hi {
                let spanY = b.y - a.y
                if abs(spanY) <= 1e-12 { return a.x }
                return a.x + (b.x - a.x) * ((yOut - a.y) / spanY)
            }
        }
        var bestX = samples[0].x
        var bestDist = abs(samples[0].y - yOut)
        for sample in samples.dropFirst() {
            let dist = abs(sample.y - yOut)
            if dist < bestDist {
                bestDist = dist
                bestX = sample.x
            }
        }
        return bestX
    }

    public init?(
        before: ToneCurveSettings,
        channel: ToneCurveChannel,
        sample: HSLTargetSample,
        sampledCurve: [ToneCurvePoint],
        isHDR: Bool = false,
        isParametric: Bool = false,
        legacyPercent: Double = 0,
        parametricEvaluator: ((Double) -> Double)? = nil,
        pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)? = nil,
        toleranceX: Double = 0.04
    ) {
        let effectiveChannel = isParametric ? .rgb : channel
        guard before.isValid,
              let yOut = Self.targetValue(sample: sample, channel: effectiveChannel, isHDR: isHDR) else { return nil }
        self.before = before
        self.channel = effectiveChannel
        self.isParametric = isParametric
        self.sample = sample

        let resolvedAlgorithm = ToneCurveSettings.resolveAlgorithmForInteraction(
            before: before,
            legacySCurve: legacyPercent,
            isHDR: isHDR,
            isLocalMask: false
        )
        var resolvedBase = before
        resolvedBase.algorithm = resolvedAlgorithm

        let xIn = Self.invertSampledCurve(yOut, samples: sampledCurve)
        if isParametric {
            self.convertedFromLegacy = false
            self.insertedNewPoint = false
            self.initial = resolvedBase
            self.pointIndex = 0
            self.parametricBand = before.parametric.band(at: xIn)
            return
        }

        self.parametricBand = nil
        let existingShape = resolvedBase.shape(effectiveChannel)
        let didConvertLegacy = effectiveChannel == .rgb && existingShape.mode == .legacy && abs(legacyPercent) > 1e-6
        self.convertedFromLegacy = didConvertLegacy
        let workingShape: ToneCurveShape
        if existingShape.mode == .legacy {
            workingShape = didConvertLegacy
                ? ToneCurveShape.fromLegacySCurve(percent: legacyPercent, isHDR: isHDR)
                : ToneCurveShape.identity
        } else {
            workingShape = existingShape
        }

        let targetX: Double
        if effectiveChannel == .rgb, !before.parametric.isIdentity, let eval = parametricEvaluator {
            targetX = min(1.0, max(0.0, eval(xIn)))
        } else {
            targetX = xIn
        }

        if let nearest = workingShape.points.enumerated().min(by: { abs($0.element.x - targetX) < abs($1.element.x - targetX) }),
           abs(nearest.element.x - targetX) <= toleranceX {
            self.pointIndex = nearest.offset
            self.insertedNewPoint = false
            self.initial = resolvedBase.replacing(effectiveChannel, with: workingShape)
        } else if targetX > 0.0 && targetX < 1.0 && workingShape.points.count < 33 {
            let yAtX: Double
            if let pointEval = pointCurveEvaluator {
                yAtX = pointEval(workingShape, targetX)
            } else if existingShape.mode == .legacy && !didConvertLegacy {
                yAtX = targetX
            } else {
                yAtX = ToneCurveInputSession.fallbackEvaluateY(resolvedBase.replacing(.rgb, with: workingShape), at: targetX)
            }
            let inserted = workingShape.inserting(x: targetX, y: yAtX, algorithm: resolvedAlgorithm)
            if let idx = inserted.points.firstIndex(where: { $0.x == targetX }) {
                self.pointIndex = idx
                self.insertedNewPoint = true
                self.initial = resolvedBase.replacing(effectiveChannel, with: inserted)
            } else if let nearest = workingShape.points.enumerated().min(by: { abs($0.element.x - targetX) < abs($1.element.x - targetX) }) {
                self.pointIndex = nearest.offset
                self.insertedNewPoint = false
                self.initial = resolvedBase.replacing(effectiveChannel, with: workingShape)
            } else {
                return nil
            }
        } else if let nearest = workingShape.points.enumerated().min(by: { abs($0.element.x - targetX) < abs($1.element.x - targetX) }) {
            self.pointIndex = nearest.offset
            self.insertedNewPoint = false
            self.initial = resolvedBase.replacing(effectiveChannel, with: workingShape)
        } else {
            return nil
        }
    }

    public func clearsLegacy(delta: Double) -> Bool {
        convertedFromLegacy && (insertedNewPoint || (delta.isFinite && abs(delta) > 1e-12))
    }

    public func value(delta: Double, keepConvertedLegacy: Bool = false) -> ToneCurveSettings {
        guard delta.isFinite else { return keepConvertedLegacy && convertedFromLegacy ? initial : before }
        if isParametric, let band = parametricBand {
            var next = initial
            let base = initial.parametric.value(for: band)
            next.parametric = initial.parametric.settingBand(band, to: base + delta * 0.5)
            return next.normalized()
        }
        if convertedFromLegacy && !insertedNewPoint && !keepConvertedLegacy && abs(delta) <= 1e-12 {
            return before
        }
        let shape = initial.shape(channel)
        guard shape.points.indices.contains(pointIndex) else { return before }
        let p = shape.points[pointIndex]
        let nextShape = shape.moving(index: pointIndex, x: p.x, y: p.y + delta / 200.0, algorithm: initial.algorithm)
        return initial.replacing(channel, with: nextShape)
    }
}

public struct CurveTargetInteraction {
    private struct Pending {
        let token: UInt64
        let before: ToneCurveSettings
        let channel: ToneCurveChannel
        let isParametric: Bool
        let legacyPercent: Double
        let revision: HSLTargetRevision
        let sampledCurve: [ToneCurvePoint]
        let isHDR: Bool
        let parametricEvaluator: ((Double) -> Double)?
        let pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)?
        var delta = 0.0
        var released = false
        var drag: CurveTargetDrag?
    }

    private var generation: UInt64 = 0
    private var pending: Pending?
    public private(set) var selection: HSLTargetSample?
    public private(set) var activeConvertedLegacy = false
    public init() {}
    public var isDragging: Bool { pending?.released == false }
    public var isWaiting: Bool { pending != nil && pending?.drag == nil }
    public var selectedPointIndex: Int? { pending?.drag?.isParametric == true ? nil : pending?.drag?.pointIndex }
    public var selectedParametricBand: ToneCurveParametricBand? { pending?.drag?.parametricBand }
    public func matches(_ token: UInt64) -> Bool { pending?.token == token }

    public mutating func accumulateReleased(delta: Double) {
        guard delta.isFinite, pending?.released == true, pending?.drag == nil,
              let amount = pending?.delta, (amount + delta).isFinite else { return }
        pending?.delta = amount + delta
    }

    @discardableResult
    public mutating func begin(
        before: ToneCurveSettings,
        channel: ToneCurveChannel,
        revision: HSLTargetRevision,
        sampledCurve: [ToneCurvePoint] = [],
        isHDR: Bool = false,
        isParametric: Bool = false,
        legacyPercent: Double = 0,
        parametricEvaluator: ((Double) -> Double)? = nil,
        pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)? = nil
    ) -> UInt64 {
        generation &+= 1
        selection = nil
        activeConvertedLegacy = false
        pending = Pending(
            token: generation,
            before: before,
            channel: channel,
            isParametric: isParametric,
            legacyPercent: legacyPercent,
            revision: revision,
            sampledCurve: sampledCurve,
            isHDR: isHDR,
            parametricEvaluator: parametricEvaluator,
            pointCurveEvaluator: pointCurveEvaluator
        )
        return generation
    }

    @discardableResult
    public mutating func move(delta: Double) -> ToneCurveSettings? {
        guard delta.isFinite, pending?.released == false else { return nil }
        pending?.delta = delta
        if let drag = pending?.drag {
            if drag.clearsLegacy(delta: delta) {
                activeConvertedLegacy = true
            }
            return drag.value(delta: delta, keepConvertedLegacy: activeConvertedLegacy)
        }
        return nil
    }

    @discardableResult
    public mutating func accept(
        _ sample: HSLTargetSample,
        token: UInt64,
        currentRevision: HSLTargetRevision?
    ) -> ToneCurveSettings? {
        guard var active = pending, active.token == token else { return nil }
        guard active.revision == currentRevision, sample.revision == active.revision else {
            pending = nil; selection = nil; activeConvertedLegacy = false; return nil
        }
        selection = sample
        guard let drag = CurveTargetDrag(
            before: active.before,
            channel: active.channel,
            sample: sample,
            sampledCurve: active.sampledCurve,
            isHDR: active.isHDR,
            isParametric: active.isParametric,
            legacyPercent: active.legacyPercent,
            parametricEvaluator: active.parametricEvaluator,
            pointCurveEvaluator: active.pointCurveEvaluator
        ) else {
            pending = nil; activeConvertedLegacy = false; return nil
        }
        if drag.clearsLegacy(delta: active.delta) {
            activeConvertedLegacy = true
        }
        active.drag = drag
        pending = active.released ? nil : active
        return drag.value(delta: active.delta, keepConvertedLegacy: activeConvertedLegacy)
    }

    public mutating func end() {
        if pending?.drag != nil { pending = nil }
        else { pending?.released = true }
    }

    @discardableResult
    public mutating func cancel() -> ToneCurveSettings? {
        let before = pending?.drag == nil ? nil : pending?.before
        pending = nil; selection = nil; activeConvertedLegacy = false
        return before
    }
}
