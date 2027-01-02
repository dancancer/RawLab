import Foundation

public struct MasterRecipeOverlay: Hashable, Codable, Sendable {
    public var id: String
    public var exposure: Double
    public var highlights: Double
    public var shadows: Double
    public var tint: Double

    public init(id: String, exposure: Double, highlights: Double, shadows: Double, tint: Double) {
        self.id = id
        self.exposure = exposure == 0 ? 0 : exposure
        self.highlights = highlights == 0 ? 0 : highlights
        self.shadows = shadows == 0 ? 0 : shadows
        self.tint = tint == 0 ? 0 : tint
    }

    public init(recipe: MasterRecipe) {
        self.init(
            id: recipe.id,
            exposure: recipe.exposureDelta,
            highlights: -recipe.highlightsDelta / 100.0,
            shadows: recipe.shadowsDelta / 100.0,
            tint: recipe.tintDelta
        )
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let id = try c.decode(String.self, forKey: .id)
        let exposure = try c.decode(Double.self, forKey: .exposure)
        let highlights = try c.decode(Double.self, forKey: .highlights)
        let shadows = try c.decode(Double.self, forKey: .shadows)
        let tint = try c.decode(Double.self, forKey: .tint)
        self.init(id: id, exposure: exposure, highlights: highlights, shadows: shadows, tint: tint)
    }

    public var isValid: Bool {
        !id.isEmpty && id.count <= 256
            && !id.unicodeScalars.contains(where: { $0.value < 32 || $0.value == 127 })
            && exposure.isFinite && (-5.0...5.0).contains(exposure)
            && highlights.isFinite && (-1.0...1.0).contains(highlights)
            && shadows.isFinite && (-1.0...1.0).contains(shadows)
            && tint.isFinite && (-150.0...150.0).contains(tint)
    }
}

public struct MasterRecipe: Identifiable, Hashable, Codable {
    public let id: String
    public let name: String
    public let subtitle: String
    public let summary: String
    public let lutFileName: String?
    public let legacyLutFileName: String?
    public let exposureDelta: Double
    public let shadowsDelta: Double
    public let highlightsDelta: Double
    public let contrastDelta: Double
    public let saturationDelta: Double
    public let tintDelta: Double
    public let hsl: HSLSettings
    public let settingsVersion: Int?
    public let tone: ToneControlsSettings?
    public let atmosphere: AtmosphereSettings?
    public let calibration: CameraCalibrationSettings?
    public let grading: ColorGradingSettings?
    public let curve: ToneCurveSettings?
    public let selectiveColor: SelectiveColorSettings?
    public let filmOptics: FilmOpticsSettings?
    public let grain: GrainSettings?
    public let opticalDiffusion: OpticalDiffusionSettings?
    public let filmEmulsion: FilmEmulsionSettings?
    public let retired: Bool?
    public let legacyDefaults: LegacyDefaults?

    public struct GrainSettings: Hashable, Codable, Sendable {
        public let amount: Double
        public let size: Double
        public let roughness: Double
        public let toneCurve: GrainToneCurve
        public let formatPreset: GrainFormatPreset

        public init(amount: Double = 0, size: Double = 25, roughness: Double = 50,
                    toneCurve: GrainToneCurve = .legacy, formatPreset: GrainFormatPreset = .custom) {
            self.amount = amount
            self.size = size
            self.roughness = roughness
            self.toneCurve = toneCurve
            self.formatPreset = formatPreset
        }

        public var isValid: Bool {
            amount.isFinite && PhotoEffectsSettings.grainAmountRange.contains(amount) &&
            size.isFinite && PhotoEffectsSettings.grainSizeRange.contains(size) &&
            roughness.isFinite && PhotoEffectsSettings.grainRoughnessRange.contains(roughness)
        }
    }

    public struct LegacyDefaults: Hashable, Codable, Sendable {
        public let exposureDelta: Double
        public let shadowsDelta: Double
        public let highlightsDelta: Double
        public let contrastDelta: Double
        public let saturationDelta: Double
        public let tintDelta: Double

        public init(exposureDelta: Double, shadowsDelta: Double, highlightsDelta: Double,
                    contrastDelta: Double, saturationDelta: Double, tintDelta: Double) {
            self.exposureDelta = exposureDelta
            self.shadowsDelta = shadowsDelta
            self.highlightsDelta = highlightsDelta
            self.contrastDelta = contrastDelta
            self.saturationDelta = saturationDelta
            self.tintDelta = tintDelta
        }
    }

    public var title: String { L10n.text(name) }
    public var isRetired: Bool { retired == true }
    public var overlay: MasterRecipeOverlay { MasterRecipeOverlay(recipe: self) }

    public var migrationDefaults: LegacyDefaults {
        legacyDefaults ?? LegacyDefaults(exposureDelta: exposureDelta, shadowsDelta: shadowsDelta,
            highlightsDelta: highlightsDelta, contrastDelta: contrastDelta,
            saturationDelta: saturationDelta, tintDelta: tintDelta)
    }

    public var version: Int { settingsVersion ?? 3 }
    public var isValid: Bool {
        guard hsl.isValid, [3, 4, 5, 6].contains(version) else { return false }
        if let name = lutFileName, name.isEmpty { return false }
        if let legacy = legacyLutFileName, legacy.isEmpty { return false }
        if version == 3 {
            return lutFileName != nil && tone == nil && atmosphere == nil && grading == nil && curve == nil
                && calibration == nil && selectiveColor == nil && filmOptics == nil && grain == nil
                && opticalDiffusion == nil && filmEmulsion == nil
        }
        let v4Valid = tone?.isValid == true && atmosphere?.isValid == true && grading?.isValid == true && curve?.isValid == true
        if version == 4 {
            return lutFileName != nil && v4Valid && calibration == nil && selectiveColor == nil && filmOptics == nil
                && grain == nil && opticalDiffusion == nil && filmEmulsion == nil
        }
        return lutFileName == nil && v4Valid && calibration?.isValid == true && selectiveColor?.isValid == true
            && filmOptics?.isValid == true && grain?.isValid == true
            && (opticalDiffusion?.isValid ?? true) && (filmEmulsion?.isValid ?? true)
    }

    #if RAWLAB_BUNDLED_APP
    // 打包应用从 Bundle.main 读取资源，避免把编译机上的 #filePath 写入可执行文件。
    private static let packageSharedDirectory: URL? = nil
    private static let packageRepoRoot: URL? = nil
    #else
    private static let packageSharedDirectory: URL? = URL(fileURLWithPath: #filePath)
        .deletingLastPathComponent()
        .deletingLastPathComponent()
    private static let packageRepoRoot: URL? = packageSharedDirectory?.deletingLastPathComponent()
    #endif

    public static let allRecipes: [MasterRecipe] = {
        let candidates = [
            Bundle.main.url(forResource: "master-recipes", withExtension: "json"),
            ProcessInfo.processInfo.environment["RAWLAB_MASTER_RECIPE_CATALOG"].map { URL(fileURLWithPath: $0) },
            URL(fileURLWithPath: "Shared/master-recipes.json"),
            URL(fileURLWithPath: "../Shared/master-recipes.json"),
            URL(fileURLWithPath: "../../Shared/master-recipes.json"),
            packageSharedDirectory?.appendingPathComponent("master-recipes.json")
        ].compactMap { $0 }
        guard let url = candidates.first(where: { FileManager.default.fileExists(atPath: $0.path) }),
              let data = try? Data(contentsOf: url),
              let recipes = try? JSONDecoder().decode([MasterRecipe].self, from: data),
              recipes.count == 14, Set(recipes.map(\.id)).count == recipes.count,
              recipes.allSatisfy({ $0.isValid }) else {
            preconditionFailure("Missing or invalid bundled master recipe catalog")
        }
        return recipes
    }()

    /// 用户可选的大师配方列表（不含已停用配方）；按 id 查找仍使用 `allRecipes`。
    public static let selectableRecipes: [MasterRecipe] = allRecipes.filter { !$0.isRetired }

    public static var hamadaDaylightV2: MasterRecipe { recipe(for: "hamada_daylight_v2")! }
    public static var takashiYasuiZen: MasterRecipe { recipe(for: "takashi_yasui_zen")! }
    public static var takahiroSakaiBlue: MasterRecipe { recipe(for: "takahiro_sakai_blue")! }
    public static var withlukeEpic: MasterRecipe { recipe(for: "withluke_epic")! }
    public static var danielCassonAutumn: MasterRecipe { recipe(for: "daniel_casson_autumn")! }
    public static var billyDinhCinema: MasterRecipe { recipe(for: "billy_dinh_cinema")! }
    public static var rkrkrkCyberpunk: MasterRecipe { recipe(for: "rkrkrk_cyberpunk")! }
    public static var samaliveVintage: MasterRecipe { recipe(for: "samalive_vintage")! }
    public static var iwonaFairyTale: MasterRecipe { recipe(for: "iwona_fairy_tale")! }
    public static var cinestill800t: MasterRecipe { recipe(for: "cinestill_800t")! }
    public static var wilsonLeeGolden: MasterRecipe { recipe(for: "wilson_lee_golden")! }
    public static var luizclasPortrait: MasterRecipe { recipe(for: "luizclas_portrait")! }
    public static var ivanIvanchenkoTwilight: MasterRecipe { recipe(for: "ivan_ivanchenko_twilight")! }
    public static var jungraphyNeon: MasterRecipe { recipe(for: "jungraphy_neon")! }

    public static func recipe(for id: String?) -> MasterRecipe? {
        guard let id, !id.isEmpty else { return nil }
        return allRecipes.first { $0.id == id }
    }

    public func artworkURL() -> URL? {
        if let bundled = Bundle.main.url(forResource: id, withExtension: "png", subdirectory: "MasterRecipeIcons"),
           FileManager.default.fileExists(atPath: bundled.path) {
            return bundled
        }
        if let resources = Bundle.main.resourceURL {
            let bundled = resources.appendingPathComponent("MasterRecipeIcons").appendingPathComponent("\(id).png")
            if FileManager.default.fileExists(atPath: bundled.path) { return bundled }
        }
        let localDirs = [
            "RawLabMac", "../RawLabMac", "../../RawLabMac",
            Self.packageRepoRoot?.appendingPathComponent("RawLabMac").path
        ].compactMap { $0 }
        for directory in localDirs {
            let local = URL(fileURLWithPath: "\(directory)/Resources/MasterRecipeIcons/\(id).png")
            if FileManager.default.fileExists(atPath: local.path) { return local }
        }
        return nil
    }

    public func lutFileName(forSettingsVersion version: Int) -> String? {
        version >= 5 ? lutFileName : (legacyLutFileName ?? lutFileName)
    }

    public func isLookAvailable(forSettingsVersion version: Int? = nil) -> Bool {
        let resolvedVersion = version ?? self.version
        guard let name = lutFileName(forSettingsVersion: resolvedVersion), !name.isEmpty else { return true }
        return resolveLutURL(named: name) != nil
    }

    public func legacyLutURL() -> URL? {
        guard let name = legacyLutFileName ?? lutFileName, !name.isEmpty else { return nil }
        return resolveLutURL(named: name)
    }

    public func lutURL(forSettingsVersion version: Int? = nil) -> URL? {
        let resolvedVersion = version ?? self.version
        guard let name = lutFileName(forSettingsVersion: resolvedVersion), !name.isEmpty else { return nil }
        return resolveLutURL(named: name)
    }

    private func resolveLutURL(named fileName: String) -> URL? {
        if let bundled = Bundle.main.url(forResource: fileName, withExtension: nil, subdirectory: "MasterRecipes"),
           FileManager.default.fileExists(atPath: bundled.path) {
            return bundled
        }
        if let resourceURL = Bundle.main.resourceURL {
            let bundleRecipe = resourceURL.appendingPathComponent("MasterRecipes").appendingPathComponent(fileName)
            if FileManager.default.fileExists(atPath: bundleRecipe.path) {
                return bundleRecipe
            }
            let bundleLUT = resourceURL.appendingPathComponent("LUTs").appendingPathComponent(fileName)
            if FileManager.default.fileExists(atPath: bundleLUT.path) {
                return bundleLUT
            }
        }
        let searchCandidates = [
            "RawLabMac/Resources/MasterRecipes/\(fileName)",
            "experiments/hamada-neural/runs/run_b2_full/\(fileName)",
            "../RawLabMac/Resources/MasterRecipes/\(fileName)",
            "../../RawLabMac/Resources/MasterRecipes/\(fileName)",
            Self.packageRepoRoot?.appendingPathComponent("RawLabMac/Resources/MasterRecipes/\(fileName)").path
        ].compactMap { $0 }
        for candidate in searchCandidates {
            let url = URL(fileURLWithPath: candidate)
            if FileManager.default.fileExists(atPath: url.path) {
                return url
            }
        }
        return nil
    }
}
