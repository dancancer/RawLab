import Foundation
import RawLabKit

/// 松鸦自动修图留下的参数（RawLab 命令行的 recipe），换算成编辑器里的设置。
struct PinejayAutoRecipe: Equatable {
    let settings: Adjustments
    /// 这个版本认不出、没有套用的参数，原样放进编辑记录的 `unknown_slices`。
    let unknownSlicesJSON: String?

    /// 处理方式对不上、含有必需的新效果、数值越界，或者一项都认不出时返回 nil：硬套上去画面不对。
    /// `canUseAI` 为 false（没装模型或这台 Mac 跑不了）时，AI 降噪算认不出的，recipe 里的普通降噪照常套用。
    init?(json: String, base: Adjustments, canUseAI: Bool) {
        guard !PinejayEditCodec.hasRequiredUnsupportedMarker(in: json.data(using: .utf8)),
              let recipe = PinejayEditCodec.parseJSONObjectDict(json) else { return nil }
        var reader = Reader(recipe: recipe)
        var settings = base
        // 命令行给正常显影的 X3F 写处理版本 3，别的 RAW 写编辑器新建编辑用的那一版
        var processing = base.processing
        if reader.take("x3f_mode", as: X3fMode.normal.rawValue) {
            settings.selectX3fMode(.normal)
            processing = .v3
        }
        guard reader.takeProcessing(processing) else { return nil }

        // 数值含义以命令行写 recipe 的地方为准（agent_commands_auto.cpp）
        if reader.takeEdit("exposure", "mode", as: "preview_display") { settings.exposureMode = .previewDisplay }
        if reader.takeEdit("exposure", "mode", as: "preview") { settings.exposureMode = .preview }
        if reader.takeEdit("exposure", "mode", as: "sensor") { settings.exposureMode = .sensor }
        if let ev = reader.number("exposure", "ev") { settings.exposure = ev }
        if reader.takeEdit("white_balance", "mode", as: "temperature") {
            settings.whiteBalanceMode = .custom
            if let kelvin = reader.number("white_balance", "temperature_kelvin") { settings.temperature = kelvin }
            if let tint = reader.number("white_balance", "tint") { settings.tint = tint }
        }
        if let contrast = reader.number("tone", "contrast") { settings.contrast = contrast }
        if let highlights = reader.number("tone", "highlights") { settings.highlights = highlights }
        if let shadows = reader.number("tone", "shadows") { settings.shadows = shadows }
        if let black = reader.number("tone", "black_point") { settings.blackPoint = Self.percent(black) }
        if let white = reader.number("tone", "white_point") { settings.whitePoint = Self.percent(white) }
        if let vibrance = reader.number("color", "vibrance") { settings.vibrance = Self.percent(vibrance) }
        if let dehaze = reader.number("effects", "dehaze") { settings.dehaze = Self.percent(dehaze) }
        if let degrees = reader.number("geometry", "straighten_degrees") {
            var geometry = settings.geometry ?? GeometrySettings()
            geometry.straightenDegrees = degrees
            settings.geometry = geometry
        }
        var lens = settings.lensCorrection ?? LensCorrectionSettings()
        if let distortion: Bool = reader.value("lens_correction", "distortion") { lens.distortion = distortion }
        if let tca: Bool = reader.value("lens_correction", "tca") { lens.tca = tca }
        if lens != LensCorrectionSettings() { settings.lensCorrection = lens }
        if let mode: Int = reader.value("denoise", "chroma_mode") { settings.chromaNoiseReduction = mode }
        if let wavelet = reader.wavelet() { settings.waveletNoiseReduction = wavelet }
        if canUseAI, let mode = AIDenoiseMode.allCases.first(where: { reader.take("ai_denoise_mode", as: $0.rawValue) }) {
            settings.aiDenoiseEnabled = true
            settings.aiDenoiseMode = mode
        }
        guard settings != base, (try? settings.validateResetValues()) != nil else { return nil }

        self.settings = settings
        let leftover = reader.leftover
        unknownSlicesJSON = leftover.isEmpty ? nil : PinejayEditCodec.parseJSONObjectString(["auto_recipe": leftover])
    }

    /// recipe 里是 −1…1，编辑器里是 −100…100；取整到万分位，免得 0.07 变成 7.000000000000001。
    private static func percent(_ value: Double) -> Double { (value * 1_000_000).rounded() / 10_000 }

    /// 认出一项就拿走一项，剩下的就是认不出的。
    private struct Reader {
        private var top: [String: Any]
        private var edits: [String: Any]

        init(recipe: [String: Any]) {
            top = recipe
            edits = recipe["edits"] as? [String: Any] ?? [:]
            // 版本号、原图路径和输出位置只描述那次命令行运行，不是调整
            for key in ["edits", "schema_version", "input", "output"] { top[key] = nil }
        }

        mutating func take(_ key: String, as expected: String) -> Bool {
            guard top[key] as? String == expected else { return false }
            top[key] = nil
            return true
        }

        mutating func takeProcessing(_ expected: ProcessingIdentity) -> Bool {
            guard let processing = top.removeValue(forKey: "processing") as? [String: Any] else { return false }
            return processing["family"] as? String == expected.family && processing["version"] as? Int == expected.version
                && processing["quality"] as? String == expected.quality
        }

        mutating func takeEdit(_ group: String, _ key: String, as expected: String) -> Bool {
            guard var values = edits[group] as? [String: Any], values[key] as? String == expected else { return false }
            values[key] = nil
            edits[group] = values
            return true
        }

        mutating func number(_ group: String, _ key: String) -> Double? { value(group, key) }

        /// recipe 和编辑器里的键名、单位都一样；多出不认识的键就整组留着。
        mutating func wavelet() -> WaveletDenoiseSettings? {
            guard let values = (edits["denoise"] as? [String: Any])?["wavelet"] as? [String: Any],
                  Set(values.keys).isSubset(of: ["enabled", "luma", "chroma", "coarse"]),
                  let data = try? JSONSerialization.data(withJSONObject: values),
                  let settings = try? JSONDecoder().decode(WaveletDenoiseSettings.self, from: data) else { return nil }
            let _: [String: Any]? = value("denoise", "wavelet")
            return settings
        }

        mutating func value<T>(_ group: String, _ key: String) -> T? {
            guard var values = edits[group] as? [String: Any], let value = values[key] as? T else { return nil }
            values[key] = nil
            edits[group] = values
            return value
        }

        var leftover: [String: Any] {
            var result = top
            let rest = edits.filter { ($0.value as? [String: Any])?.isEmpty != true }
            if !rest.isEmpty { result["edits"] = rest }
            return result
        }
    }
}
