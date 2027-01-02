@_exported import CSony2Fuji
import RawLabKit
import Foundation

public extension ToneCurveShape {
    var nativeConfig: sony2fuji_tone_curve_config {
        var config = sony2fuji_tone_curve_config()
        config.version = UInt32(SONY2FUJI_TONE_CURVE_CONFIG_VERSION)
        config.struct_size = UInt32(MemoryLayout<sony2fuji_tone_curve_config>.size)
        config.mode = mode == .custom ? SONY2FUJI_CURVE_CUSTOM : SONY2FUJI_CURVE_LEGACY
        config.count = UInt32(points.count)
        withUnsafeMutableBytes(of: &config.points) { bytes in
            let values = bytes.bindMemory(to: sony2fuji_curve_point.self)
            for (index, point) in points.prefix(33).enumerated() {
                values[index] = sony2fuji_curve_point(x: point.x, y: point.y)
            }
        }
        return config
    }
}

public extension ToneCurveParametric {
    var nativeConfig: sony2fuji_tone_curve_parametric_config {
        var config = sony2fuji_tone_curve_parametric_config()
        config.version = UInt32(SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION)
        config.struct_size = UInt32(MemoryLayout<sony2fuji_tone_curve_parametric_config>.size)
        config.highlights = Float(highlights)
        config.lights = Float(lights)
        config.darks = Float(darks)
        config.shadows = Float(shadows)
        config.split_shadow = Float(splitShadow)
        config.split_midtone = Float(splitMidtone)
        config.split_highlight = Float(splitHighlight)
        config.reserved = 0
        return config
    }
}

public extension ToneCurveAlgorithm {
    var nativeAlgorithm: sony2fuji_tone_curve_algorithm {
        switch self {
        case .perChannel: return SONY2FUJI_CURVE_ALGORITHM_PER_CHANNEL
        case .huePreserving: return SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING
        }
    }

    init(native: sony2fuji_tone_curve_algorithm) {
        self = (native == SONY2FUJI_CURVE_ALGORITHM_HUE_PRESERVING) ? .huePreserving : .perChannel
    }
}

public extension ToneCurveSettings {
    var nativeConfig: sony2fuji_tone_curve_config { master.nativeConfig }
    var nativeSetConfig: sony2fuji_tone_curve_set_config {
        var config = sony2fuji_tone_curve_set_config()
        config.version = UInt32(SONY2FUJI_TONE_CURVE_SET_CONFIG_VERSION)
        config.struct_size = UInt32(MemoryLayout<sony2fuji_tone_curve_set_config>.size)
        withUnsafeMutableBytes(of: &config.curves) { bytes in
            let curves = bytes.bindMemory(to: sony2fuji_tone_curve_config.self)
            for (index, channel) in ToneCurveChannel.allCases.enumerated() { curves[index] = shape(channel).nativeConfig }
        }
        return config
    }
    var nativeSetV2Config: sony2fuji_tone_curve_set_v2_config {
        var config = sony2fuji_tone_curve_set_v2_config()
        config.version = UInt32(SONY2FUJI_TONE_CURVE_SET_V2_CONFIG_VERSION)
        config.struct_size = UInt32(MemoryLayout<sony2fuji_tone_curve_set_v2_config>.size)
        config.apply_to_luminosity = applyToLuminosity ? 1 : 0
        config.reserved = 0
        withUnsafeMutableBytes(of: &config.curves) { bytes in
            let curves = bytes.bindMemory(to: sony2fuji_tone_curve_config.self)
            for (index, channel) in ToneCurveChannel.allCases.enumerated() { curves[index] = shape(channel).nativeConfig }
        }
        config.parametric = parametric.nativeConfig
        return config
    }

    /// 构造带算法与旧 S 曲线的 v3 原生曲线集合结构（`base.version = 3, base.struct_size = sizeof(v3)`）。
    func nativeSetV3Config(legacySCurve: Float = 0) -> sony2fuji_tone_curve_set_v3_config {
        var config = sony2fuji_tone_curve_set_v3_config()
        config.base = nativeSetV2Config
        config.base.version = UInt32(SONY2FUJI_TONE_CURVE_SET_V3_CONFIG_VERSION)
        config.base.struct_size = UInt32(MemoryLayout<sony2fuji_tone_curve_set_v3_config>.size)
        config.algorithm = algorithm.nativeAlgorithm
        let clamped = legacySCurve.isFinite ? min(1, max(-1, legacySCurve)) : 0
        config.s_curve = (mode == .custom || algorithm == .huePreserving) ? 0 : (clamped == 0 ? 0 : clamped)
        return config
    }

    /// 安全将整个 v3 结构首地址作为 `&v3.base` 传给示波器 / 探针 C 接口（零临时拷贝，保证 C++ `reinterpret_cast<const v3*>` 内存完整）。
    func withNativeSetV3BasePointer<R>(
        legacySCurve: Float = 0,
        _ body: (UnsafePointer<sony2fuji_tone_curve_set_v2_config>) -> R
    ) -> R {
        var v3 = nativeSetV3Config(legacySCurve: legacySCurve)
        return withUnsafePointer(to: &v3) { v3Ptr in
            body(UnsafeRawPointer(v3Ptr).assumingMemoryBound(to: sony2fuji_tone_curve_set_v2_config.self))
        }
    }
}
