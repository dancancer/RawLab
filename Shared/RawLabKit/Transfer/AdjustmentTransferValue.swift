import Foundation

public enum AdjustmentTransferValue: Codable, Equatable {
    case number(Double), string(String), boolean(Bool), object([String: Self]), array([Self]), null

    public var number: Double? { if case .number(let v) = self { return v }; return nil }
    public var string: String? { if case .string(let v) = self { return v }; return nil }
    public var boolean: Bool? { if case .boolean(let v) = self { return v }; return nil }
    public var object: [String: Self]? { if case .object(let v) = self { return v }; return nil }
    public var array: [Self]? { if case .array(let v) = self { return v }; return nil }
    public var hdrLookSettings: HDRLookSettings? {
        if self == .null { return HDRLookSettings() }
        let expectedKeys = Set(AdjustmentFieldSpec.Fields.hdrLook.protocolSpec.objectKeys)
        guard let object, Set(object.keys) == expectedKeys, let sha256 = object["sha256"]?.string,
              let name = object["name"]?.string, let strength = object["strength"]?.number else { return nil }
        let value = HDRLookSettings(sha256: sha256, name: name, strength: strength); return value.isValid ? value : nil
    }
    public var hdrCameraDevelopment: HDRCameraDevelopmentSettings? {
        let expectedKeys = Set(AdjustmentFieldSpec.Fields.hdrCameraDevelopment.protocolSpec.objectKeys)
        guard let object, Set(object.keys) == expectedKeys,
              let rawVersion = object["version"]?.number, rawVersion.rounded() == rawVersion,
              AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.allowedVersions.contains(Int(rawVersion)),
              let mode = object["white_balance_mode"]?.string.flatMap(HDRCameraDevelopmentSettings.WhiteBalance.init(rawValue:)),
              let temperature = object["temperature"]?.number, let tint = object["tint"]?.number,
              let exposure = object["exposure_reference"]?.string.flatMap(HDRCameraDevelopmentSettings.ExposureReference.init(rawValue:)),
              let level = object["fbdd_level"]?.number, level.rounded() == level,
              AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.allowedFbddLevels.contains(Int(level)) else { return nil }
        var value = HDRCameraDevelopmentSettings(); value.whiteBalance = mode; value.temperature = temperature; value.tint = tint
        value.exposureReference = exposure; value.fbddLevel = Int(level); return value.isValid ? value : nil
    }
    public var transferCurveAlgorithm: ToneCurveAlgorithm {
        object?["algorithm"]?.string == ToneCurveAlgorithm.huePreserving.rawValue ? .huePreserving : .perChannel
    }
    public var curve: ToneCurveSettings? {
        guard let object, Set(object.keys).isSuperset(of: ["mode", "points"]),
              Set(object.keys).isSubset(of: ["mode", "points", "channels", "algorithm", "refine_saturation"]) else { return nil }
        let algorithm: ToneCurveAlgorithm
        if let algVal = object["algorithm"] {
            guard let algStr = algVal.string, let parsed = ToneCurveAlgorithm(rawValue: algStr) else { return nil }
            algorithm = parsed
        } else {
            algorithm = .perChannel
        }
        let refineSaturation: Double
        if let rsVal = object["refine_saturation"] {
            guard algorithm == .huePreserving,
                  let rs = rsVal.number, rs.isFinite,
                  ToneCurveSettings.refineSaturationRange.contains(rs) else { return nil }
            refineSaturation = rs == 0 ? 0 : rs
        } else {
            refineSaturation = ToneCurveSettings.defaultRefineSaturation
        }
        func shape(_ object: [String: Self]) -> ToneCurveShape? {
            guard Set(object.keys) == ["mode", "points"],
                  let mode = object["mode"]?.string.flatMap(ToneCurveMode.init(rawValue:)),
                  let values = object["points"]?.array else { return nil }
            var points = [ToneCurvePoint]()
            for value in values {
                guard let pair = value.array, pair.count == 2, let x = pair[0].number, let y = pair[1].number else { return nil }
                points.append(.init(x: x, y: y))
            }
            let curve = ToneCurveShape(mode: mode, points: points)
            return curve.isValid(algorithm: algorithm) ? curve : nil
        }
        guard let master = shape(["mode": object["mode"]!, "points": object["points"]!]) else { return nil }
        var result = ToneCurveSettings(
            mode: master.mode,
            points: master.points,
            algorithm: algorithm,
            refineSaturation: refineSaturation
        )
        if let value = object["channels"] {
            guard let channels = value.object, Set(channels.keys).isSubset(of: ["red", "green", "blue"]) else { return nil }
            for channel in ToneCurveChannel.allCases where channel != .rgb {
                if let value = channels[channel.rawValue] {
                    guard let fields = value.object, let curve = shape(fields) else { return nil }
                    result = result.replacing(channel, with: curve)
                }
            }
        }
        return result
    }
    public var parametricCurve: ToneCurveParametric? {
        let expected = Set(AdjustmentFieldSpec.Fields.lightCurveParametric.protocolSpec.objectKeys)
        guard let object, Set(object.keys).isSuperset(of: expected),
              Set(object.keys).isSubset(of: expected.union(["algorithm"])),
              let highlights = object["highlights"]?.number, let lights = object["lights"]?.number,
              let darks = object["darks"]?.number, let shadows = object["shadows"]?.number,
              let splitShadow = object["split_shadow"]?.number, let splitMidtone = object["split_midtone"]?.number,
              let splitHighlight = object["split_highlight"]?.number else { return nil }
        if let algVal = object["algorithm"] {
            guard let algStr = algVal.string, ToneCurveAlgorithm(rawValue: algStr) != nil else { return nil }
        }
        let value = ToneCurveParametric(highlights: highlights, lights: lights, darks: darks, shadows: shadows,
                                        splitShadow: splitShadow, splitMidtone: splitMidtone, splitHighlight: splitHighlight)
        return value.isValid ? value : nil
    }
    public var gradingWheel: ColorGradingWheel? {
        let proto = AdjustmentFieldSpec.Fields.colorGradingShadows.protocolSpec
        guard let wheel = object, Set(wheel.keys).isSuperset(of: proto.objectKeys),
              Set(wheel.keys).isSubset(of: Set(proto.objectKeys).union(proto.optionalKeys)),
              let hue = wheel["hue"]?.number, let saturation = wheel["saturation"]?.number else { return nil }
        let luminance: Double
        if let lumVal = wheel["luminance"] { guard let lum = lumVal.number else { return nil }; luminance = lum } else { luminance = 0 }
        let result = ColorGradingWheel(hue: hue, saturation: saturation, luminance: luminance)
        return result.isValid ? result : nil
    }

    public init(from decoder: Decoder) throws {
        let value = try decoder.singleValueContainer()
        if value.decodeNil() { self = .null }
        else if let bool = try? value.decode(Bool.self) { self = .boolean(bool) }
        else if let number = try? value.decode(Double.self), number.isFinite { self = .number(number) }
        else if let string = try? value.decode(String.self) { self = .string(string) }
        else if let array = try? value.decode([Self].self) { self = .array(array) }
        else { self = .object(try value.decode([String: Self].self)) }
    }

    public func encode(to encoder: Encoder) throws {
        var value = encoder.singleValueContainer()
        switch self {
        case .number(let n): try value.encode(n); case .string(let s): try value.encode(s); case .boolean(let b): try value.encode(b)
        case .object(let o): try value.encode(o); case .array(let a): try value.encode(a); case .null: try value.encodeNil()
        }
    }
}

public extension ToneCurveShape {
    var transferValue: AdjustmentTransferValue { .object(["mode": .string(mode.rawValue), "points": .array(points.map { .array([.number($0.x), .number($0.y)]) })]) }
}
public extension ToneCurveSettings {
    var transferValue: AdjustmentTransferValue {
        var value = master.transferValue.object!
        if hasChannelCurves {
            value["channels"] = .object([
                "red": channels.red.transferValue,
                "green": channels.green.transferValue,
                "blue": channels.blue.transferValue
            ])
        }
        if algorithm == .huePreserving {
            value["algorithm"] = .string(ToneCurveAlgorithm.huePreserving.rawValue)
            if abs(refineSaturation - Self.defaultRefineSaturation) > 1e-12 {
                value["refine_saturation"] = .number(refineSaturation)
            }
        }
        return .object(value)
    }
}
public extension ToneCurveParametric {
    var transferValue: AdjustmentTransferValue { transferValue(algorithm: .perChannel) }
    func transferValue(algorithm: ToneCurveAlgorithm) -> AdjustmentTransferValue {
        var obj: [String: AdjustmentTransferValue] = [
            "highlights": .number(highlights), "lights": .number(lights),
            "darks": .number(darks), "shadows": .number(shadows),
            "split_shadow": .number(splitShadow), "split_midtone": .number(splitMidtone),
            "split_highlight": .number(splitHighlight)
        ]
        if algorithm == .huePreserving {
            obj["algorithm"] = .string(ToneCurveAlgorithm.huePreserving.rawValue)
        }
        return .object(obj)
    }
}
public extension ColorGradingWheel {
    var transferValue: AdjustmentTransferValue {
        var obj: [String: AdjustmentTransferValue] = ["hue": .number(hue), "saturation": .number(saturation)]
        if luminance != 0.0 { obj["luminance"] = .number(luminance) }
        return .object(obj)
    }
}

public extension AdjustmentTransferValue {
    var pointColorSettings: PointColorSettings? {
        let sf = AdjustmentFieldSpec.SubFields.PointColor.self
        guard let object, Set(object.keys) == Set(AdjustmentFieldSpec.Fields.colorPointColor.protocolSpec.objectKeys),
              let rawSwatches = object["swatches"]?.array, rawSwatches.count <= sf.maxSwatches else { return nil }
        let expectedSwatchKeys = Set(["src_hue", "src_saturation", "src_luminance",
                                      "hue_shift", "saturation_shift", "luminance_shift",
                                      "range", "hue_range", "sat_range", "lum_range", "variance", "enabled"])
        var parsed: [PointColorSwatch] = []
        for item in rawSwatches {
            guard let sw = item.object, Set(sw.keys) == expectedSwatchKeys,
                  let srcHue = sw["src_hue"]?.number, let srcSat = sw["src_saturation"]?.number, let srcLum = sw["src_luminance"]?.number,
                  let hueShift = sw["hue_shift"]?.number, let satShift = sw["saturation_shift"]?.number, let lumShift = sw["luminance_shift"]?.number,
                  let range = sw["range"]?.number, let hueRange = sw["hue_range"]?.number, let satRange = sw["sat_range"]?.number,
                  let lumRange = sw["lum_range"]?.number, let variance = sw["variance"]?.number,
                  let enabled = sw["enabled"]?.boolean else { return nil }
            let s = PointColorSwatch(srcHue: srcHue, srcSaturation: srcSat, srcLuminance: srcLum,
                                     hueShift: hueShift, saturationShift: satShift, luminanceShift: lumShift,
                                     range: range, hueRange: hueRange, satRange: satRange, lumRange: lumRange,
                                     variance: variance, enabled: enabled)
            guard s.isValid else { return nil }
            parsed.append(s)
        }
        return PointColorSettings(swatches: parsed)
    }

    var selectiveColorSettings: SelectiveColorSettings? {
        let sf = AdjustmentFieldSpec.SubFields.SelectiveColor.self
        guard let object, Set(object.keys) == Set(AdjustmentFieldSpec.Fields.colorSelectiveColor.protocolSpec.objectKeys),
              let methodStr = object["method"]?.string, sf.allowedMethods.contains(methodStr),
              let method = SelectiveColorMethod(rawValue: methodStr),
              let bandsObj = object["bands"]?.object, Set(bandsObj.keys) == Set(sf.allowedBands) else { return nil }
        let compKeys = Set(sf.allowedComponents)
        func parseBand(_ name: String) -> SelectiveColorBand? {
            guard let b = bandsObj[name]?.object, Set(b.keys) == compKeys,
                  let c = b["cyan"]?.number, let m = b["magenta"]?.number,
                  let y = b["yellow"]?.number, let k = b["black"]?.number else { return nil }
            let band = SelectiveColorBand(cyan: c, magenta: m, yellow: y, black: k)
            return band.isValid ? band : nil
        }
        guard let reds = parseBand("reds"), let yellows = parseBand("yellows"), let greens = parseBand("greens"),
              let cyans = parseBand("cyans"), let blues = parseBand("blues"), let magentas = parseBand("magentas"),
              let whites = parseBand("whites"), let neutrals = parseBand("neutrals"), let blacks = parseBand("blacks") else { return nil }
        return SelectiveColorSettings(method: method, bands: .init(reds: reds, yellows: yellows, greens: greens, cyans: cyans,
                                                                   blues: blues, magentas: magentas, whites: whites, neutrals: neutrals, blacks: blacks))
    }

    var bwMixerWeights: BwMixerChannelWeights? {
        let sf = AdjustmentFieldSpec.SubFields.BwMixer.self
        guard let object, Set(object.keys) == Set(sf.allowedChannels),
              let r = object["red"]?.number, let o = object["orange"]?.number, let y = object["yellow"]?.number,
              let g = object["green"]?.number, let a = object["aqua"]?.number, let b = object["blue"]?.number,
              let p = object["purple"]?.number, let m = object["magenta"]?.number else { return nil }
        let w = BwMixerChannelWeights(red: r, orange: o, yellow: y, green: g, aqua: a, blue: b, purple: p, magenta: m)
        return w.isValid ? w : nil
    }

    var opticalDiffusionSettings: OpticalDiffusionSettings? {
        if self == .null { return OpticalDiffusionSettings() }
        guard let object else { return nil }
        let proto = AdjustmentFieldSpec.Fields.looksOpticalDiffusion.protocolSpec
        let allowed = Set(proto.objectKeys).union(proto.optionalKeys)
        guard Set(object.keys).isSuperset(of: proto.objectKeys), Set(object.keys).isSubset(of: allowed),
              let enabled = object["enabled"]?.boolean else { return nil }
        let family: String
        if let v = object["family"] {
            guard let s = v.string, !s.isEmpty else { return nil }; family = s
        } else { family = "Shadow-Retaining Mist" }
        let preset: String
        if let v = object["preset"] {
            guard let s = v.string, !s.isEmpty else { return nil }; preset = s
        } else { preset = "Light 1/4" }
        let intensity: Double
        if let v = object["intensity"] {
            guard let n = v.number, n.isFinite, OpticalDiffusionSettings.intensityRange.contains(n) else { return nil }; intensity = n
        } else { intensity = 1.0 }
        let focalMm: Double?
        if let v = object["focal_mm"], v != .null {
            guard let n = v.number, n.isFinite, OpticalDiffusionSettings.focalRange.contains(n) else { return nil }; focalMm = n
        } else { focalMm = nil }
        let edgeMode: OpticalDiffusionEdgeMode
        if let v = object["edge_mode"] {
            guard let s = v.string, let m = OpticalDiffusionEdgeMode(rawValue: s) else { return nil }; edgeMode = m
        } else { edgeMode = .mirrored }
        let edgeGain: Double
        if let v = object["edge_gain"] {
            guard let n = v.number, n.isFinite, OpticalDiffusionSettings.edgeGainRange.contains(n) else { return nil }; edgeGain = n
        } else { edgeGain = 1.0 }
        let highlightBoostEV: Double
        if let v = object["highlight_boost_ev"] {
            guard let n = v.number, n.isFinite, OpticalDiffusionSettings.highlightBoostRange.contains(n) else { return nil }; highlightBoostEV = n
        } else { highlightBoostEV = 0.0 }
        var recovery = OpticalDiffusionHighlightRecovery()
        if let hrVal = object["highlight_recovery"] {
            guard let hr = hrVal.object, Set(hr.keys).isSubset(of: ["enabled", "radius", "saturation", "clip_start"]) else { return nil }
            if let v = hr["enabled"] { guard let b = v.boolean else { return nil }; recovery.enabled = b }
            if let v = hr["radius"] {
                guard let n = v.number, n.isFinite, OpticalDiffusionHighlightRecovery.radiusRange.contains(n) else { return nil }; recovery.radius = n
            }
            if let v = hr["saturation"] {
                guard let n = v.number, n.isFinite, OpticalDiffusionHighlightRecovery.saturationRange.contains(n) else { return nil }; recovery.saturation = n
            }
            if let v = hr["clip_start"] {
                guard let n = v.number, n.isFinite, OpticalDiffusionHighlightRecovery.clipStartRange.contains(n) else { return nil }; recovery.clipStart = n
            }
        }
        let result = OpticalDiffusionSettings(
            enabled: enabled, family: family, preset: preset, intensity: intensity,
            focalMm: focalMm, edgeMode: edgeMode, edgeGain: edgeGain,
            highlightBoostEV: highlightBoostEV, highlightRecovery: recovery
        )
        return result.isValid ? result : nil
    }

    var filmEmulsionSettings: FilmEmulsionSettings? {
        if self == .null { return FilmEmulsionSettings() }
        guard let object else { return nil }
        let proto = AdjustmentFieldSpec.Fields.looksFilmEmulsion.protocolSpec
        let allowed = Set(proto.objectKeys).union(proto.optionalKeys)
        guard Set(object.keys).isSuperset(of: proto.objectKeys), Set(object.keys).isSubset(of: allowed),
              let enabled = object["enabled"]?.boolean else { return nil }
        let stock: String
        if let v = object["stock"] {
            guard let s = v.string, !s.isEmpty else { return nil }; stock = s
        } else { stock = "Portra 160" }
        let printProfile: String
        if let v = object["print_profile"] {
            guard let s = v.string, !s.isEmpty else { return nil }; printProfile = s
        } else { printProfile = "auto" }
        let format: AnalogFilmFormat
        if let v = object["format"] {
            guard let s = v.string, let f = AnalogFilmFormat(rawValue: s) else { return nil }; format = f
        } else { format = .f35mm }
        let strength: Double
        if let v = object["strength"] {
            guard let n = v.number, n.isFinite, FilmEmulsionSettings.strengthRange.contains(n) else { return nil }; strength = n
        } else { strength = 1.0 }
        let exposureEV: Double
        if let v = object["exposure_ev"] {
            guard let n = v.number, n.isFinite, FilmEmulsionSettings.exposureEVRange.contains(n) else { return nil }; exposureEV = n
        } else { exposureEV = 0.0 }
        var halation = AnalogHalationSettings()
        if let hVal = object["halation"] {
            guard let h = hVal.object, Set(h.keys).isSubset(of: ["enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio"]) else { return nil }
            if let v = h["enabled"] { guard let b = v.boolean else { return nil }; halation.enabled = b }
            if let v = h["amount"] { guard let n = v.number, n.isFinite, AnalogHalationSettings.amountRange.contains(n) else { return nil }; halation.amount = n }
            if let v = h["threshold_ev"] { guard let n = v.number, n.isFinite, AnalogHalationSettings.thresholdRange.contains(n) else { return nil }; halation.thresholdEV = n }
            if let v = h["radius_scale"] { guard let n = v.number, n.isFinite, AnalogHalationSettings.radiusScaleRange.contains(n) else { return nil }; halation.radiusScale = n }
            if let v = h["amber_ratio"] { guard let n = v.number, n.isFinite, AnalogHalationSettings.amberRatioRange.contains(n) else { return nil }; halation.amberRatio = n }
        }
        var grain = AnalogGrainSettings()
        if let gVal = object["grain"] {
            guard let g = gVal.object, Set(g.keys).isSubset(of: ["enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed"]) else { return nil }
            if let v = g["enabled"] { guard let b = v.boolean else { return nil }; grain.enabled = b }
            if let v = g["amount"] { guard let n = v.number, n.isFinite, AnalogGrainSettings.amountRange.contains(n) else { return nil }; grain.amount = n }
            if let v = g["iso"], v != .null {
                guard let n = v.number, n.isFinite, AnalogGrainSettings.isoRange.contains(n) else { return nil }; grain.isoOverride = n
            }
            if let v = g["chroma_coupling"], v != .null {
                guard let n = v.number, n.isFinite, AnalogGrainSettings.chromaRange.contains(n) else { return nil }; grain.chromaCoupling = n
            }
            if let v = g["exposure_coupling"] {
                guard let n = v.number, n.isFinite, AnalogGrainSettings.exposureCouplingRange.contains(n) else { return nil }; grain.exposureCoupling = n
            }
            if let v = g["seed"], v != .null {
                guard let n = v.number, n.isFinite, n.rounded() == n, n >= 0, n <= Double(UInt32.max) else { return nil }; grain.seed = UInt32(n)
            }
        }
        var lab = AnalogLabSettings()
        if let lVal = object["lab"] {
            guard let l = lVal.object, Set(l.keys).isSubset(of: ["vibrance", "density", "separation"]) else { return nil }
            if let v = l["vibrance"] { guard let n = v.number, n.isFinite, AnalogLabSettings.componentRange.contains(n) else { return nil }; lab.vibrance = n }
            if let v = l["density"] { guard let n = v.number, n.isFinite, AnalogLabSettings.componentRange.contains(n) else { return nil }; lab.density = n }
            if let v = l["separation"] { guard let n = v.number, n.isFinite, AnalogLabSettings.componentRange.contains(n) else { return nil }; lab.separation = n }
        }
        var acutance = AnalogAcutanceSettings()
        if let aVal = object["acutance"] {
            guard let a = aVal.object, Set(a.keys).isSubset(of: ["enabled", "amount", "radius", "ringing"]) else { return nil }
            if let v = a["enabled"] { guard let b = v.boolean else { return nil }; acutance.enabled = b }
            if let v = a["amount"] { guard let n = v.number, n.isFinite, AnalogAcutanceSettings.amountRange.contains(n) else { return nil }; acutance.amount = n }
            if let v = a["radius"] { guard let n = v.number, n.isFinite, AnalogAcutanceSettings.radiusRange.contains(n) else { return nil }; acutance.radius = n }
            if let v = a["ringing"] { guard let n = v.number, n.isFinite, AnalogAcutanceSettings.ringingRange.contains(n) else { return nil }; acutance.ringing = n }
        }
        let outputMode: AnalogFilmOutputMode
        if let v = object["output_mode"] {
            guard let s = v.string, let om = AnalogFilmOutputMode(rawValue: s) else { return nil }
            outputMode = om
        } else { outputMode = .print }
        var negativeScan = AnalogNegativeScanSettings()
        if let nsVal = object["negative_scan"] {
            guard let ns = nsVal.object, Set(ns.keys).isSubset(of: ["red_nm", "green_nm", "blue_nm", "bandwidth_nm", "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow"]) else { return nil }
            if let v = ns["red_nm"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.redNmRange.contains(n) else { return nil }; negativeScan.redNm = n }
            if let v = ns["green_nm"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.greenNmRange.contains(n) else { return nil }; negativeScan.greenNm = n }
            if let v = ns["blue_nm"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.blueNmRange.contains(n) else { return nil }; negativeScan.blueNm = n }
            if let v = ns["bandwidth_nm"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.bandwidthNmRange.contains(n) else { return nil }; negativeScan.bandwidthNm = n }
            if let v = ns["auto_wb"] { guard let s = v.string, let awb = AnalogScanAutoWbMode(rawValue: s) else { return nil }; negativeScan.autoWb = awb }
            if let v = ns["exposure_ev"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.exposureEVRange.contains(n) else { return nil }; negativeScan.exposureEV = n }
            if let v = ns["contrast"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.contrastRange.contains(n) else { return nil }; negativeScan.contrast = n }
            if let v = ns["cyan"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.filterRange.contains(n) else { return nil }; negativeScan.cyan = n }
            if let v = ns["magenta"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.filterRange.contains(n) else { return nil }; negativeScan.magenta = n }
            if let v = ns["yellow"] { guard let n = v.number, n.isFinite, AnalogNegativeScanSettings.filterRange.contains(n) else { return nil }; negativeScan.yellow = n }
        }
        let result = FilmEmulsionSettings(
            enabled: enabled, stock: stock, printProfile: printProfile, format: format,
            strength: strength, exposureEV: exposureEV, halation: halation, grain: grain, lab: lab, acutance: acutance,
            outputMode: outputMode, negativeScan: negativeScan
        )
        return result.isValid ? result : nil
    }
}

public extension OpticalDiffusionSettings {
    var transferValue: AdjustmentTransferValue {
        var obj: [String: AdjustmentTransferValue] = [
            "enabled": .boolean(enabled),
            "family": .string(family),
            "preset": .string(preset),
            "intensity": .number(intensity),
            "edge_mode": .string(edgeMode.rawValue),
            "edge_gain": .number(edgeGain),
            "highlight_boost_ev": .number(highlightBoostEV),
            "highlight_recovery": .object([
                "enabled": .boolean(highlightRecovery.enabled),
                "radius": .number(highlightRecovery.radius),
                "saturation": .number(highlightRecovery.saturation),
                "clip_start": .number(highlightRecovery.clipStart)
            ])
        ]
        if let focalMm { obj["focal_mm"] = .number(focalMm) }
        return .object(obj)
    }
}

public extension FilmEmulsionSettings {
    var transferValue: AdjustmentTransferValue {
        var grainObj: [String: AdjustmentTransferValue] = [
            "enabled": .boolean(grain.enabled),
            "amount": .number(grain.amount),
            "exposure_coupling": .number(grain.exposureCoupling)
        ]
        if let iso = grain.isoOverride { grainObj["iso"] = .number(iso) }
        if let chroma = grain.chromaCoupling { grainObj["chroma_coupling"] = .number(chroma) }
        if let seed = grain.seed { grainObj["seed"] = .number(Double(seed)) }
        var obj: [String: AdjustmentTransferValue] = [
            "enabled": .boolean(enabled),
            "stock": .string(stock),
            "print_profile": .string(printProfile),
            "format": .string(format.rawValue),
            "strength": .number(strength),
            "exposure_ev": .number(exposureEV),
            "halation": .object([
                "enabled": .boolean(halation.enabled),
                "amount": .number(halation.amount),
                "threshold_ev": .number(halation.thresholdEV),
                "radius_scale": .number(halation.radiusScale),
                "amber_ratio": .number(halation.amberRatio)
            ]),
            "grain": .object(grainObj),
            "lab": .object([
                "vibrance": .number(lab.vibrance),
                "density": .number(lab.density),
                "separation": .number(lab.separation)
            ]),
            "acutance": .object([
                "enabled": .boolean(acutance.enabled),
                "amount": .number(acutance.amount),
                "radius": .number(acutance.radius),
                "ringing": .number(acutance.ringing)
            ])
        ]
        if usesNegativeScan {
            obj["output_mode"] = .string(outputMode.rawValue)
            if !negativeScan.isDefault {
                obj["negative_scan"] = .object([
                    "red_nm": .number(negativeScan.redNm),
                    "green_nm": .number(negativeScan.greenNm),
                    "blue_nm": .number(negativeScan.blueNm),
                    "bandwidth_nm": .number(negativeScan.bandwidthNm),
                    "auto_wb": .string(negativeScan.autoWb.rawValue),
                    "exposure_ev": .number(negativeScan.exposureEV),
                    "contrast": .number(negativeScan.contrast),
                    "cyan": .number(negativeScan.cyan),
                    "magenta": .number(negativeScan.magenta),
                    "yellow": .number(negativeScan.yellow)
                ])
            }
        }
        return .object(obj)
    }
}

public extension PointColorSettings {
    var transferValue: AdjustmentTransferValue {
        .object(["swatches": .array(swatches.map { s in
            .object([
                "src_hue": .number(s.srcHue), "src_saturation": .number(s.srcSaturation), "src_luminance": .number(s.srcLuminance),
                "hue_shift": .number(s.hueShift), "saturation_shift": .number(s.saturationShift), "luminance_shift": .number(s.luminanceShift),
                "range": .number(s.range), "hue_range": .number(s.hueRange), "sat_range": .number(s.satRange),
                "lum_range": .number(s.lumRange), "variance": .number(s.variance), "enabled": .boolean(s.enabled)
            ])
        })])
    }
}

public extension SelectiveColorSettings {
    var transferValue: AdjustmentTransferValue {
        .object([
            "method": .string(method.rawValue),
            "bands": .object(Dictionary(uniqueKeysWithValues: bands.allBands.map { name, band in
                (name, .object(["cyan": .number(band.cyan), "magenta": .number(band.magenta),
                                "yellow": .number(band.yellow), "black": .number(band.black)]))
            }))
        ])
    }
}

public extension BwMixerChannelWeights {
    var transferValue: AdjustmentTransferValue {
        .object(Dictionary(uniqueKeysWithValues: allChannels.map { ($0.0, .number($0.1)) }))
    }
}

public enum AdjustmentTransferRefinement {
    public typealias Value = AdjustmentTransferValue
    public typealias Field = AdjustmentTransferField

    public static func values(curve: ToneCurveSettings, grading: ColorGradingSettings,
                              selectiveColor: SelectiveColorSettings = SelectiveColorSettings()) -> [Field: Value] {
        let cleanCurve = curve.usesHuePreserving ? curve : curve.normalized()
        let paramAlgo: ToneCurveAlgorithm = cleanCurve.usesHuePreserving ? .huePreserving : .perChannel
        var result: [Field: Value] = [.curve: cleanCurve.transferValue, .curveParametric: cleanCurve.parametric.transferValue(algorithm: paramAlgo),
                                      .gradingGlobal: grading.global.transferValue, .selectiveColor: selectiveColor.transferValue]
        for field in Field.refinementObjects { if let zone = field.gradingZone { result[field] = grading[zone].transferValue } }
        return result
    }

    public static func applying(_ payload: AdjustmentTransferPayload, original: [Field: Value],
                                previousScale: Double, targetScale: Double, fullRecipe: Bool,
                                previousV5Scale: Double = 1, targetV5Scale: Double = 1) throws -> [Field: Value] {
        var result = original
        for field in Array(Field.refinementObjects) + [.curveParametric, .gradingGlobal] {
            guard let originalValue = original[field] ?? (field == .curveParametric ? ToneCurveParametric().transferValue : field == .gradingGlobal ? ColorGradingWheel().transferValue : nil) else { continue }
            let expected = try payload[field].map { try scaled($0, field: field, by: payload.source.recipe?.refinementScale ?? 1) } ?? scaled(originalValue, field: field, by: previousScale)
            let preferred = fullRecipe ? payload[field] ?? originalValue : originalValue
            let value = try logical(expected, field: field, strength: targetScale, preserving: preferred)
            guard equivalent(try scaled(value, field: field, by: targetScale), expected, field: field) else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            result[field] = value
        }
        if let originalSC = original[.selectiveColor] ?? SelectiveColorSettings().transferValue as Value? {
            let srcV5Scale = payload.source.recipe?.v5RefinementScale ?? 1
            let expectedSC = try payload[.selectiveColor].map { try scaled($0, field: .selectiveColor, by: srcV5Scale) } ?? scaled(originalSC, field: .selectiveColor, by: previousV5Scale)
            let preferredSC = fullRecipe ? payload[.selectiveColor] ?? originalSC : originalSC
            let valueSC = try logical(expectedSC, field: .selectiveColor, strength: targetV5Scale, preserving: preferredSC)
            guard equivalent(try scaled(valueSC, field: .selectiveColor, by: targetV5Scale), expectedSC, field: .selectiveColor) else {
                throw AdjustmentTransferError.unrepresentable(Field.selectiveColor.rawValue)
            }
            result[.selectiveColor] = valueSC
        }
        return result
    }

    public static func scaled(_ value: Value, field: Field, by strength: Double) throws -> Value {
        if field == .curve, let curve = value.curve { return curve.scaled(by: strength).transferValue }
        if field == .curveParametric, let parametric = value.parametricCurve {
            return parametric.scaled(by: strength).transferValue(algorithm: value.transferCurveAlgorithm)
        }
        if field == .selectiveColor, let sc = value.selectiveColorSettings { return sc.scaled(by: strength).transferValue }
        guard (field.gradingZone != nil || field == .gradingGlobal), let wheel = value.gradingWheel else { throw AdjustmentTransferError.invalidPayload(field.rawValue) }
        return ColorGradingWheel(hue: wheel.hue, saturation: min(100, max(0, wheel.saturation * strength)), luminance: min(100, max(-100, wheel.luminance * strength))).transferValue
    }

    public static func logical(_ effective: Value, field: Field, strength: Double, preserving current: Value) throws -> Value {
        if equivalent(try scaled(current, field: field, by: strength), effective, field: field) { return current }
        let result: Value
        if field == .curve, let curve = effective.curve {
            if curve.master.isIdentity && curve.channels.isIdentity { return effective }
            if strength == 1 {
                guard curve.isValid else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
                return effective
            }
            guard strength != 0 else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            var inverse = curve
            for channel in ToneCurveChannel.allCases {
                let shape = curve.shape(channel)
                if shape.mode == .custom {
                    let last = shape.points.count - 1
                    let inverted = shape.points.enumerated().map { idx, pt in
                        let clamp01 = { (v: Double) in min(1, max(0, v)) }
                        if idx == 0 { return ToneCurvePoint(x: clamp01(pt.x / strength), y: clamp01(pt.y / strength)) }
                        if idx == last { return ToneCurvePoint(x: clamp01(1 + (pt.x - 1) / strength), y: clamp01(1 + (pt.y - 1) / strength)) }
                        return ToneCurvePoint(x: pt.x, y: clamp01(pt.x + (pt.y - pt.x) / strength))
                    }
                    inverse = inverse.replacing(channel, with: .init(mode: .custom, points: inverted))
                }
            }
            guard inverse.isValid else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            result = inverse.transferValue
        } else if field == .curveParametric, let p = effective.parametricCurve {
            if p.isIdentity { return effective }
            guard strength != 0 else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            let clampBand = { (v: Double) in min(100, max(-100, v)) }
            let inverse = ToneCurveParametric(highlights: clampBand(p.highlights / strength), lights: clampBand(p.lights / strength),
                                              darks: clampBand(p.darks / strength), shadows: clampBand(p.shadows / strength),
                                              splitShadow: p.splitShadow, splitMidtone: p.splitMidtone, splitHighlight: p.splitHighlight)
            guard inverse.isValid else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            result = inverse.transferValue(algorithm: effective.transferCurveAlgorithm)
        } else if (field.gradingZone != nil || field == .gradingGlobal), let wheel = effective.gradingWheel {
            guard strength != 0 || (wheel.saturation == 0 && wheel.luminance == 0) else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            let sat = strength == 0 ? 0 : min(100, max(0, wheel.saturation / strength))
            let lum = strength == 0 ? 0 : min(100, max(-100, wheel.luminance / strength))
            let inverse = ColorGradingWheel(hue: wheel.hue, saturation: sat, luminance: lum)
            guard inverse.isValid else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            result = inverse.transferValue
        } else if field == .selectiveColor, let sc = effective.selectiveColorSettings {
            func invBand(_ b: SelectiveColorBand) throws -> SelectiveColorBand {
                func inv(_ v: Double) throws -> Double {
                    guard strength != 0 || v == 0 else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
                    return strength == 0 ? 0 : min(100, max(-100, v / strength))
                }
                return SelectiveColorBand(cyan: try inv(b.cyan), magenta: try inv(b.magenta), yellow: try inv(b.yellow), black: try inv(b.black))
            }
            let b = sc.bands
            let inv = SelectiveColorSettings(method: sc.method, bands: SelectiveColorBands(
                reds: try invBand(b.reds), yellows: try invBand(b.yellows), greens: try invBand(b.greens),
                cyans: try invBand(b.cyans), blues: try invBand(b.blues), magentas: try invBand(b.magentas),
                whites: try invBand(b.whites), neutrals: try invBand(b.neutrals), blacks: try invBand(b.blacks)
            ))
            guard inv.isValid else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            result = inv.transferValue
        } else { throw AdjustmentTransferError.invalidPayload(field.rawValue) }
        guard equivalent(try scaled(result, field: field, by: strength), effective, field: field) else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
        return result
    }

    public static func equivalent(_ a: Value, _ b: Value, field: Field) -> Bool {
        if field == .selectiveColor, let first = a.selectiveColorSettings, let second = b.selectiveColorSettings {
            guard first.method == second.method else { return false }
            return zip(first.bands.allBands, second.bands.allBands).allSatisfy { lhs, rhs in
                Float(lhs.1.cyan) == Float(rhs.1.cyan) && Float(lhs.1.magenta) == Float(rhs.1.magenta) &&
                Float(lhs.1.yellow) == Float(rhs.1.yellow) && Float(lhs.1.black) == Float(rhs.1.black)
            }
        }
        if field == .curve, let first = a.curve, let second = b.curve {
            guard first.algorithm == second.algorithm,
                  abs(first.refineSaturation - second.refineSaturation) <= 1e-12 else { return false }
            return ToneCurveChannel.allCases.allSatisfy { channel in
                let a = first.shape(channel), b = second.shape(channel)
                guard a.mode == b.mode else { return false }
                if a.isIdentity && b.isIdentity { return true }
                return a.points.count == b.points.count && zip(a.points, b.points).allSatisfy { abs($0.x - $1.x) <= 1e-12 && abs($0.y - $1.y) <= 1e-12 }
            }
        }
        if field == .curveParametric, let first = a.parametricCurve, let second = b.parametricCurve {
            guard a.transferCurveAlgorithm == b.transferCurveAlgorithm else { return false }
            return first.splitShadow == second.splitShadow && first.splitMidtone == second.splitMidtone && first.splitHighlight == second.splitHighlight &&
                [abs(first.highlights - second.highlights), abs(first.lights - second.lights), abs(first.darks - second.darks), abs(first.shadows - second.shadows)].allSatisfy { $0 <= 1e-12 }
        }
        guard let first = a.gradingWheel, let second = b.gradingWheel else { return false }
        return first.hue == second.hue && Float(first.saturation) == Float(second.saturation) && Float(first.luminance) == Float(second.luminance)
    }
}
