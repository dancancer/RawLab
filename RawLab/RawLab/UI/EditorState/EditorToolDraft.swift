import Foundation
import RawLabKit

public struct EditorGeometryDraftState: Codable, Equatable, Sendable {
    public var preset: String
    public var lockedRatio: Double?
    public var swapped: Bool
    public var grid: Bool
    public var includesLens: Bool

    public init(preset: String = "free", lockedRatio: Double? = nil, swapped: Bool = false, grid: Bool = true, includesLens: Bool = false) {
        self.preset = preset
        self.lockedRatio = lockedRatio
        self.swapped = swapped
        self.grid = grid
        self.includesLens = includesLens
    }
}

public struct EditorToolDraftStep: Codable, Equatable {
    public var value: RawSettings
    public var geometry: EditorGeometryDraftState

    public init(value: RawSettings, geometry: EditorGeometryDraftState = EditorGeometryDraftState()) {
        self.value = value
        self.geometry = geometry
    }
}

public enum IOSAdjustmentResetScope: Equatable {
    case shared(EditorAdjustmentScope)
    case localMasks
    case spotHeal
    case allLocal
}

public enum IOSEditorWorkspaceTool: Hashable, Codable, Sendable {
    case standard(EditorToolSelection)
    case localMasks
    case spotHeal

    public var standardTool: EditorToolSelection? {
        if case .standard(let tool) = self { return tool }
        return nil
    }

    public var isLocalWorkspace: Bool {
        self == .localMasks || self == .spotHeal
    }

    public func project(_ value: RawSettings, original: RawSettings, onto current: RawSettings) -> RawSettings {
        switch self {
        case .standard(let selection):
            return selection.project(value, original: original, onto: current)
        case .localMasks:
            guard !current.isHDREditing else { return current }
            var result = current
            result.localMaskSettings = value.localMaskSettings
            return result
        case .spotHeal:
            guard !current.isHDREditing else { return current }
            var result = current
            result.spotHealSettings = value.spotHealSettings
            return result
        }
    }
}

public struct EditorToolDraft: Codable, Equatable {
    public let tool: EditorToolSelection
    public let workspaceTool: IOSEditorWorkspaceTool
    public private(set) var original: RawSettings
    public private(set) var step: EditorToolDraftStep
    public private(set) var undoSteps: [EditorToolDraftStep] = []
    public private(set) var redoSteps: [EditorToolDraftStep] = []
    public private(set) var interacting = false

    public init(tool: EditorToolSelection, original: RawSettings) {
        self.tool = tool
        self.workspaceTool = .standard(tool)
        self.original = original
        step = EditorToolDraftStep(value: original)
    }

    public init(workspaceTool: IOSEditorWorkspaceTool, original: RawSettings) {
        switch workspaceTool {
        case .standard(let selection):
            self.tool = selection
        case .localMasks, .spotHeal:
            self.tool = .adjustment(.clarity)
        }
        self.workspaceTool = workspaceTool
        self.original = original
        self.step = EditorToolDraftStep(value: original)
    }

    public static func localMasks(original: RawSettings) -> Self {
        Self(workspaceTool: .localMasks, original: original)
    }

    public static func spotHeal(original: RawSettings) -> Self {
        Self(workspaceTool: .spotHeal, original: original)
    }

    enum CodingKeys: String, CodingKey {
        case tool, workspaceTool, original, step, undoSteps, redoSteps, interacting
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let decodedTool = try c.decode(EditorToolSelection.self, forKey: .tool)
        self.tool = decodedTool
        self.workspaceTool = try c.decodeIfPresent(IOSEditorWorkspaceTool.self, forKey: .workspaceTool) ?? .standard(decodedTool)
        self.original = try c.decode(RawSettings.self, forKey: .original)
        self.step = try c.decode(EditorToolDraftStep.self, forKey: .step)
        self.undoSteps = try c.decodeIfPresent([EditorToolDraftStep].self, forKey: .undoSteps) ?? []
        self.redoSteps = try c.decodeIfPresent([EditorToolDraftStep].self, forKey: .redoSteps) ?? []
        self.interacting = try c.decodeIfPresent(Bool.self, forKey: .interacting) ?? false
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(tool, forKey: .tool)
        if workspaceTool != .standard(tool) {
            try c.encode(workspaceTool, forKey: .workspaceTool)
        }
        try c.encode(original, forKey: .original)
        try c.encode(step, forKey: .step)
        try c.encode(undoSteps, forKey: .undoSteps)
        try c.encode(redoSteps, forKey: .redoSteps)
        try c.encode(interacting, forKey: .interacting)
    }

    public var value: RawSettings { step.value }
    public var changed: Bool { projecting(on: original) != original }
    public var canUndo: Bool { !undoSteps.isEmpty }
    public var canRedo: Bool { !redoSteps.isEmpty }

    public func projecting(on settings: RawSettings) -> RawSettings {
        guard value != original else { return settings }
        var result = workspaceTool.project(value, original: original, onto: settings)
        if step.geometry.includesLens {
            result.setGeometrySettings(value.geometrySettings)
            result.lensCorrection = value.lensCorrection
        }
        return result
    }

    public mutating func update(_ requested: RawSettings, geometry: EditorGeometryDraftState? = nil, interactive: Bool = false) {
        let base = (workspaceTool == .standard(.film) || workspaceTool == .standard(.recipe)) ? original : value
        var next = EditorToolDraftStep(value: workspaceTool.project(requested, original: original, onto: base),
                                       geometry: geometry ?? step.geometry)
        if next.geometry.includesLens {
            next.value.lensCorrection = requested.lensCorrection
            next.value.setGeometrySettings(requested.geometrySettings)
        }
        if next != step {
            if !interacting { undoSteps.append(step); undoSteps = Array(undoSteps.suffix(100)) }
            redoSteps.removeAll()
            if !interactive && interacting && undoSteps.last == next { undoSteps.removeLast() }
            step = next
            interacting = interactive
        } else if !interactive {
            if interacting && undoSteps.last == next { undoSteps.removeLast() }
            interacting = false
        }
    }

    public mutating func undo() {
        guard let previous = undoSteps.popLast() else { return }
        redoSteps.append(step); step = previous; interacting = false
    }
    public mutating func redo() {
        guard let next = redoSteps.popLast() else { return }
        undoSteps.append(step); step = next; interacting = false
    }
    public mutating func finishInteraction() { interacting = false }

    fileprivate var withoutHistory: Self {
        var result = self
        result.undoSteps = []
        result.redoSteps = []
        return result
    }

    /// 从离现在最近的一步往外留，撤销和重做轮流，直到用完 `budget`。更早的步骤不再计算大小，历史再长也不会越算越久。
    fileprivate func keepingNearestHistory(budget: Int, size: (EditorToolDraftStep) throws -> Int) rethrows -> Self {
        var undoCount = 0, redoCount = 0, left = budget
        func fits(_ steps: [EditorToolDraftStep], _ count: inout Int) throws -> Bool {
            guard count < steps.count else { return true }
            left -= try size(steps[steps.count - 1 - count])
            if left >= 0 { count += 1 }
            return left >= 0
        }
        while undoCount < undoSteps.count || redoCount < redoSteps.count {
            guard try fits(undoSteps, &undoCount), try fits(redoSteps, &redoCount) else { break }
        }
        var result = self
        result.undoSteps = undoSteps.suffix(undoCount)
        result.redoSteps = redoSteps.suffix(redoCount)
        return result
    }

    fileprivate func mappingRasterData(_ transform: (String) throws -> String) throws -> Self {
        func mapped(_ step: EditorToolDraftStep) throws -> EditorToolDraftStep {
            EditorToolDraftStep(value: try step.value.mappingRasterData(transform), geometry: step.geometry)
        }
        var result = self
        result.original = try original.mappingRasterData(transform)
        result.step = try mapped(step)
        result.undoSteps = try undoSteps.map(mapped)
        result.redoSteps = try redoSteps.map(mapped)
        return result
    }
}

private extension RawSettings {
    func mappingRasterData(_ transform: (String) throws -> String) throws -> Self {
        var masks = localMaskSettings
        var changed = false
        for layer in masks.layers.indices {
            for index in masks.layers[layer].components.indices {
                guard case .raster(let raster) = masks.layers[layer].components[index].payload else { continue }
                guard let mapped = LocalMaskRaster(width: raster.width, height: raster.height,
                                                   data: try transform(raster.data), source: raster.source,
                                                   feather: raster.feather, rect: raster.rect) else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                masks.layers[layer].components[index].payload = .raster(mapped)
                changed = true
            }
        }
        guard changed else { return self }
        var result = self
        result.localMaskSettings = masks
        return result
    }
}

public extension EditorToolSelection {
    func project(_ value: RawSettings, original: RawSettings, onto current: RawSettings) -> RawSettings {
        var result = current
        switch self {
        case .geometry: result.setGeometrySettings(value.geometrySettings)
        case .lens: result.lensCorrection = value.lensCorrection
        case .film, .recipe:
            result.lutID = value.lutID; result.masterRecipeID = value.masterRecipeID
            result.lutStrength = value.lutStrength; result.masterRecipeSettingsVersion = value.masterRecipeSettingsVersion; result.recipeOverlay = value.recipeOverlay
            func copyChanged<T: Equatable>(_ key: WritableKeyPath<RawSettings, T>) {
                if original[keyPath: key] != value[keyPath: key] { result[keyPath: key] = value[keyPath: key] }
            }
            copyChanged(\.exposure); copyChanged(\.highlights); copyChanged(\.shadows)
            copyChanged(\.contrast); copyChanged(\.saturation); copyChanged(\.toneCurve)
            copyChanged(\.whiteBalanceMode); copyChanged(\.temperature); copyChanged(\.tint)
            copyChanged(\.hsl); copyChanged(\.toneControls); copyChanged(\.atmosphere)
            copyChanged(\.colorGrading); copyChanged(\.toneCurveConfig)
            copyChanged(\.opticalDiffusion); copyChanged(\.filmEmulsion)
            copyChanged(\.cameraCalibration); copyChanged(\.selectiveColor); copyChanged(\.filmOptics)
            if !result.isHDREditing {
                let origEffects = original.effectSettings
                let nextEffects = value.effectSettings
                if origEffects.grainAmount != nextEffects.grainAmount ||
                   origEffects.grainSize != nextEffects.grainSize ||
                   origEffects.grainRoughness != nextEffects.grainRoughness ||
                   origEffects.grainToneCurve != nextEffects.grainToneCurve ||
                   origEffects.grainFormatPreset != nextEffects.grainFormatPreset {
                    var effects = result.effectSettings
                    if origEffects.grainAmount != nextEffects.grainAmount { effects.grainAmount = nextEffects.grainAmount }
                    if origEffects.grainSize != nextEffects.grainSize { effects.grainSize = nextEffects.grainSize }
                    if origEffects.grainRoughness != nextEffects.grainRoughness { effects.grainRoughness = nextEffects.grainRoughness }
                    if origEffects.grainToneCurve != nextEffects.grainToneCurve { effects.grainToneCurve = nextEffects.grainToneCurve }
                    if origEffects.grainFormatPreset != nextEffects.grainFormatPreset { effects.grainFormatPreset = nextEffects.grainFormatPreset }
                    result.photoEffects = effects.isDefault ? nil : effects
                }
            }
            if result.isHDREditing, let before = original.hdr, let after = value.hdr, before != after {
                result.hdr?.lookSettings = after.lookSettings
                if before.toneSettings != after.toneSettings { result.hdr?.toneSettings = after.toneSettings }
                if before.colorSettings != after.colorSettings { result.hdr?.colorSettings = after.colorSettings }
                if before.effectsSettings != after.effectsSettings { result.hdr?.effectsSettings = after.effectsSettings }
                if before.detailSettings != after.detailSettings { result.hdr?.detailSettings = after.detailSettings }
                if before.exposure != after.exposure { result.hdr?.exposure = after.exposure }
                if before.contrast != after.contrast { result.hdr?.contrast = after.contrast }
                if before.highlights != after.highlights { result.hdr?.highlights = after.highlights }
                if before.shadows != after.shadows { result.hdr?.shadows = after.shadows }
                if before.saturation != after.saturation { result.hdr?.saturation = after.saturation }
                if before.temperature != after.temperature { result.hdr?.temperature = after.temperature }
                if before.tint != after.tint { result.hdr?.tint = after.tint }
            }
        case .adjustment(let kind):
            switch kind {
            case .temperature, .tint:
                result.whiteBalanceMode = value.whiteBalanceMode
                AdjustmentKind.temperature.setValue(AdjustmentKind.temperature.value(from: value), in: &result)
                AdjustmentKind.tint.setValue(AdjustmentKind.tint.value(from: value), in: &result)
            case .hsl: result.editingHSLSettings = value.editingHSLSettings
            case .colorGrading: result.editingGradingSettings = value.editingGradingSettings
            case .toneCurve:
                result.editingCurveSettings = value.editingCurveSettings
                kind.setValue(kind.value(from: value), in: &result)
            case .noiseReduction:
                if result.isHDREditing { kind.setValue(kind.value(from: value), in: &result) }
                else { result.denoise = value.denoise; result.displayChromaDenoise = value.displayChromaDenoise }
            case .vignette, .grain:
                for parameter in PhotoEffectParameter.allCases where parameter.isVignette == (kind == .vignette) {
                    result.setExactEditingEffect(parameter, to: value.editingEffectValue(parameter))
                }
                if kind == .grain && !result.isHDREditing {
                    var effects = result.effectSettings
                    effects.grainToneCurve = value.effectSettings.grainToneCurve
                    effects.grainFormatPreset = value.effectSettings.grainFormatPreset
                    result.photoEffects = effects.isDefault ? nil : effects
                }
            default:
                kind.setValue(kind.value(from: value), in: &result)
                if kind == .exposure { result.exposureMode = value.exposureMode }
            }
        case .pointColor:
            result.pointColor = value.pointColor
        case .selectiveColor:
            result.selectiveColor = value.selectiveColor
        case .bwMixer:
            result.bwMixer = value.bwMixer
        case .cameraCalibration:
            result.cameraCalibration = value.cameraCalibration
        case .halation:
            if !result.isHDREditing {
                var optics = result.filmOpticsSettings
                let src = value.filmOpticsSettings
                optics.halationAmount = src.halationAmount
                optics.halationThreshold = src.halationThreshold
                optics.halationRadius = src.halationRadius
                optics.halationHue = src.halationHue
                result.filmOptics = optics.isDefault ? nil : optics
            }
        case .bloom:
            if !result.isHDREditing {
                var optics = result.filmOpticsSettings
                let src = value.filmOpticsSettings
                optics.bloomAmount = src.bloomAmount
                optics.bloomThreshold = src.bloomThreshold
                optics.bloomRadius = src.bloomRadius
                result.filmOptics = optics.isDefault ? nil : optics
            }
        case .captureSharpening:
            result.captureSharpening = value.captureSharpening
        case .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation:
            if result.isHDREditing, let keyPath = hdrRenditionKeyPath {
                result.hdr?.renditionSettings[keyPath: keyPath] = value.hdr?.renditionSettings[keyPath: keyPath] ?? 0
            }
        }
        return result
    }
}

public struct EditorToolDraftStore {
    public struct Record: Codable {
        public var version = 1
        public let identity: PhotoIdentity
        public let draft: EditorToolDraft
        /// 栅格蒙版数据，`draft` 里只留它在这里的下标。
        public let rasterData: [String]?

        public init(version: Int = 1, identity: PhotoIdentity, draft: EditorToolDraft, rasterData: [String]? = nil) {
            self.version = version
            self.identity = identity
            self.draft = draft
            self.rasterData = rasterData
        }
    }
    /// 能读回来的最大文件。草稿至少带改动前后两份设置，核心允许每份到 8 MiB。
    private static let maximumBytes = 20 * 1024 * 1024
    /// 文件不到这个大小时才继续加撤销步骤，保存才不会越来越慢。
    private static let historyBytes = 4 * 1024 * 1024
    public let directory: URL
    private var file: URL { directory.appendingPathComponent("active.json") }

    public init(directory: URL) {
        self.directory = directory
    }

    public static func appStore() throws -> Self {
        let root = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                               appropriateFor: nil, create: true)
        return Self(directory: root.appendingPathComponent("RawLab/EditorDraft", isDirectory: true))
    }

    public func save(identity: PhotoIdentity, draft: EditorToolDraft) throws {
        guard identity.contentIdentifier != nil else { return }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        // 每个撤销步骤都带整份设置；栅格数据按内容只存一份，否则几十步就会占满 historyBytes。
        var rasterData: [String] = []
        var indices: [String: Int] = [:]
        let compact = try draft.mappingRasterData { data in
            if let index = indices[data] { return String(index) }
            indices[data] = rasterData.count
            rasterData.append(data)
            return String(rasterData.count - 1)
        }
        func encoded(_ draft: EditorToolDraft) throws -> Data {
            try JSONEncoder().encode(Record(identity: identity, draft: draft, rasterData: rasterData.isEmpty ? nil : rasterData))
        }
        // 笔画很多时每一步都带着全部笔画，宁可少留几步撤销。
        let budget = Self.historyBytes - (try encoded(compact.withoutHistory).count)
        let kept = try compact.keepingNearestHistory(budget: budget) { step in
            try autoreleasepool { try JSONEncoder().encode(step).count + 1 }
        }
        try encoded(kept).write(to: file, options: .atomic)
    }

    public func load(identity: PhotoIdentity, committed: RawSettings) throws -> EditorToolDraft? {
        guard let record = try read(), record.identity == identity, record.draft.original == committed else { return nil }
        return record.draft
    }

    public func clear(identity: PhotoIdentity) throws {
        if try read()?.identity == identity { try FileManager.default.removeItem(at: file) }
    }

    private func read() throws -> Record? {
        guard FileManager.default.fileExists(atPath: file.path) else { return nil }
        let size = try file.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
        guard size <= Self.maximumBytes else { throw CocoaError(.fileReadCorruptFile) }
        let stored = try JSONDecoder().decode(Record.self, from: Data(contentsOf: file))
        let rasterData = stored.rasterData ?? []
        let draft = try stored.draft.mappingRasterData { key in
            guard let index = Int(key), rasterData.indices.contains(index) else { throw CocoaError(.fileReadCorruptFile) }
            return rasterData[index]
        }
        let record = Record(version: stored.version, identity: stored.identity, draft: draft)
        let states = [record.draft.original, record.draft.value] + record.draft.undoSteps.map(\.value) + record.draft.redoSteps.map(\.value)
        guard record.version == 1, record.draft.undoSteps.count <= 100, record.draft.redoSteps.count <= 100,
              states.allSatisfy({ EditorAdjustmentRules.valid($0) && ($0.hdr?.isValid ?? true) }) else {
            throw CocoaError(.fileReadCorruptFile)
        }
        return record
    }
}
