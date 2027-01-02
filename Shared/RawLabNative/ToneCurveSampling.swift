@_exported import CSony2Fuji
@_exported import RawLabNativeTypes
import RawLabKit
import Foundation

public extension ToneCurveSettings {
    func sampledPoints(channel: ToneCurveChannel = .rgb, includeParametric: Bool? = nil, count: Int = 257) -> [ToneCurvePoint] {
        guard isValid, count >= 2, count <= 4097 else { return [] }
        let useParametric = includeParametric ?? (channel == .rgb)
        let targetShape = shape(channel)
        let evalShape = targetShape.mode == .custom ? targetShape : ToneCurveShape.identity
        var config = evalShape.nativeConfig
        var param = parametric.nativeConfig
        let xs = (0..<count).map { Double($0) / Double(count - 1) }
        var ys = [Double](repeating: 0, count: count)
        let status = xs.withUnsafeBufferPointer { x in
            ys.withUnsafeMutableBufferPointer { y in
                if useParametric {
                    return withUnsafePointer(to: &param) { paramPtr in
                        sony2fuji_sample_tone_curve_v2(&config, paramPtr, x.baseAddress, y.baseAddress, UInt32(count))
                    }
                }
                return sony2fuji_sample_tone_curve_v2(&config, nil, x.baseAddress, y.baseAddress, UInt32(count))
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { return [] }
        return zip(xs, ys).map { ToneCurvePoint(x: $0.0, y: $0.1) }
    }

    /// 采样画布实际要画的曲线（包含旧照片上未转成控制点的 S 曲线，参数曲线模式下叠加点曲线与参数曲线）。
    func sampledDisplayPoints(
        channel: ToneCurveChannel = .rgb,
        includeParametric: Bool,
        legacyPercent: Double = 0,
        isHDR: Bool = false,
        count: Int = 257
    ) -> [ToneCurvePoint] {
        let targetShape = shape(channel)
        let hasLegacyS = channel == .rgb && targetShape.mode == .legacy && abs(legacyPercent) > 1e-6
        guard hasLegacyS else {
            return sampledPoints(channel: channel, includeParametric: includeParametric, count: count)
        }
        if isHDR {
            let hdrShape = ToneCurveShape.fromLegacySCurve(percent: legacyPercent, isHDR: true)
            return replacing(.rgb, with: hdrShape)
                .sampledPoints(channel: .rgb, includeParametric: includeParametric, count: count)
        }
        guard count >= 2, count <= 4097 else { return [] }
        if includeParametric && !parametric.isIdentity {
            let paramSamples = sampledPoints(channel: .rgb, includeParametric: true, count: count)
            return paramSamples.map { sample in
                ToneCurvePoint(
                    x: sample.x,
                    y: ToneCurveShape.evaluateSDRLegacySCurve(at: sample.y, percent: legacyPercent)
                )
            }
        }
        return (0..<count).map { idx in
            let x = Double(idx) / Double(count - 1)
            return ToneCurvePoint(
                x: x,
                y: ToneCurveShape.evaluateSDRLegacySCurve(at: x, percent: legacyPercent)
            )
        }
    }

    /// 求单条点曲线在 x 处的纵坐标（不含参数曲线，用于点击曲线空白处精准落点不跳变）。
    func sampledPointCurveValue(
        at x: Double,
        channel: ToneCurveChannel = .rgb,
        legacyPercent: Double = 0,
        isHDR: Bool = false
    ) -> Double {
        let clamped = min(1.0, max(0.0, x))
        guard isValid, x.isFinite else { return clamped }
        let targetShape = shape(channel)
        if targetShape.mode == .legacy {
            guard channel == .rgb, abs(legacyPercent) > 1e-6 else { return clamped }
            if isHDR {
                let hdrShape = ToneCurveShape.fromLegacySCurve(percent: legacyPercent, isHDR: true)
                return replacing(.rgb, with: hdrShape).sampledPointCurveValue(at: clamped, channel: .rgb)
            }
            return ToneCurveShape.evaluateSDRLegacySCurve(at: clamped, percent: legacyPercent)
        }
        var config = targetShape.nativeConfig
        var input = clamped
        var output = clamped
        let status = sony2fuji_sample_tone_curve_v2(&config, nil, &input, &output, 1)
        return status == SONY2FUJI_STATUS_OK ? output : clamped
    }

    func sampledParametricValue(at x: Double) -> Double {
        guard isValid, x.isFinite else { return x }
        var config = ToneCurveShape.identity.nativeConfig
        var param = parametric.nativeConfig
        var input = x
        var output = x
        let status = withUnsafePointer(to: &param) { paramPtr in
            sony2fuji_sample_tone_curve_v2(&config, paramPtr, &input, &output, 1)
        }
        return status == SONY2FUJI_STATUS_OK ? output : x
    }
}
