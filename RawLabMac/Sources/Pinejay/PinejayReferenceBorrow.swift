import Foundation
import RawLabKit

/// 参考照片借用调整的解析计划：
/// - 从松鸦只读拉取的编辑 JSON 宽容解析出本机可识别的调整；
/// - 标出本机缺失的外观文件（对应外观项灰掉不可勾）与本机版本不认识的参数（全部列出、不可勾）；
/// - 默认仅勾选参考照片中已修改且非几何的可借用项（裁切、旋转、局部调整、修补默认不勾）。
struct PinejayReferenceBorrowPlan {
    let sourceName: String
    let takenDate: String?
    let isRawSource: Bool
    let isHDRSource: Bool
    let captureState: PhotoEditState
    let sourceContext: MacAdjustmentTransferContext
    let allowedFields: Set<AdjustmentTransferField>
    let disabledFields: [AdjustmentTransferField: String]
    let missingLookName: String?
    let unknownParameters: [String]
    let defaultSelectedFields: Set<AdjustmentTransferField>
    let hasMasks: Bool
    let hasHeal: Bool
    let hasCaptureSharpening: Bool
    let fullPreviewPayload: AdjustmentTransferPayload?

    var selectableFields: Set<AdjustmentTransferField> {
        allowedFields.subtracting(disabledFields.keys)
    }

    var hasWarnings: Bool {
        missingLookName != nil || !unknownParameters.isEmpty
    }

    func previewPayload(
        fields: Set<AdjustmentTransferField>,
        includeMasks: Bool,
        includeHeal: Bool,
        includeCaptureSharpening: Bool
    ) throws -> AdjustmentTransferPayload {
        let filtered = fields.intersection(selectableFields)
        let scope = AdjustmentTransferScope.custom(
            filtered,
            includeMasks: !isHDRSource && includeMasks && hasMasks,
            includeHeal: !isHDRSource && includeHeal && hasHeal,
            includeCaptureSharpening: includeCaptureSharpening && hasCaptureSharpening
        )
        return try MacAdjustmentTransfer.capture(scope: scope, snapshot: captureState, context: sourceContext)
    }
}

enum PinejayReferenceBorrowError: Error, LocalizedError {
    case noRemoteEdit
    case noBorrowableAdjustments

    var errorDescription: String? {
        switch self {
        case .noRemoteEdit:
            return L10n.text("这张参考照片在松鸦上没有可借用的编辑参数。")
        case .noBorrowableAdjustments:
            return L10n.text("参考照片里没有本机可借用的调整项。")
        }
    }
}

enum PinejayReferenceBorrow {
    static let defaultExcludedGeometryFields: Set<AdjustmentTransferField> = Set(
        AdjustmentTransferField.allCases.filter { $0.group == "geometry" }
    )

    static func buildPlan(
        reference: PinejayReferenceContext,
        editResponse: PinejayFileEditResponse,
        availableLooks: Set<String>,
        analogAvailable: Bool,
        defaultCaptureSharpening: CaptureSharpeningSettings
    ) throws -> PinejayReferenceBorrowPlan {
        guard !editResponse.cleared, let stateJSON = editResponse.stateJSON, !stateJSON.isEmpty else {
            throw PinejayReferenceBorrowError.noRemoteEdit
        }
        return try buildPlan(
            sourceName: reference.fileName,
            takenDate: reference.takenDate,
            isRaw: reference.isRaw,
            stateJSON: stateJSON,
            unknownSlicesJSON: editResponse.unknownSlicesJSON,
            summaryLookName: editResponse.summary?.look,
            availableLooks: availableLooks,
            analogAvailable: analogAvailable,
            defaultCaptureSharpening: defaultCaptureSharpening
        )
    }

    static func buildPlan(
        sourceName: String,
        takenDate: String?,
        isRaw: Bool,
        stateJSON: String,
        unknownSlicesJSON: String?,
        summaryLookName: String?,
        availableLooks: Set<String>,
        analogAvailable: Bool,
        defaultCaptureSharpening: CaptureSharpeningSettings
    ) throws -> PinejayReferenceBorrowPlan {
        var disabledFields: [AdjustmentTransferField: String] = [:]
        var missingLookName: String?

        // 先从原始 JSON 检查缺失的 masterRecipeID，防止解码器或 validate 拒绝未知配方而误归为未知参数
        let sanitizedInputJSON = stripMissingMasterRecipe(
            from: stateJSON,
            summaryLookName: summaryLookName,
            availableLooks: availableLooks,
            disabledFields: &disabledFields,
            missingLookName: &missingLookName
        )

        let (decodedState, unknownParams) = parseBestEffortState(
            stateJSON: sanitizedInputJSON,
            unknownSlicesJSON: unknownSlicesJSON
        )

        var captureState = decodedState
        captureState.settings.aiDenoiseEnabled = false
        captureState.settings.hdrCameraAIEnabled = false
        let isHDR = captureState.settings.isHDREditing

        resolveMissingLook(
            in: &captureState,
            isHDR: isHDR,
            summaryLookName: summaryLookName,
            availableLooks: availableLooks,
            disabledFields: &disabledFields,
            missingLookName: &missingLookName
        )

        // 确保 masterRecipeID 在 state 与 settings 之间一致
        if captureState.masterRecipeID != captureState.settings.masterRecipeID {
            captureState.masterRecipeID = captureState.settings.masterRecipeID
        }

        let sourceContext = MacAdjustmentTransferContext(
            identifier: "pinejay-reference:\(sourceName)",
            isRaw: isRaw,
            sourceIsHDR: isHDR,
            sourceSupportsCameraHDR: isHDR && isRaw,
            sourceIsBayerHDR: isHDR && isRaw,
            sourceIsX3f: false,
            availableLookIDs: availableLooks,
            defaultExposureMode: isRaw ? .previewDisplay : .sensor,
            hasUncommittedDraft: false,
            analogAvailable: analogAvailable,
            defaultCaptureSharpening: defaultCaptureSharpening
        )

        let allowedFields: Set<AdjustmentTransferField> = isHDR
            ? AdjustmentTransferField.hdrTransferFields(cameraRAW: false)
            : AdjustmentTransferField.legacyFields(analogAvailable: analogAvailable)

        let selectable = allowedFields.subtracting(disabledFields.keys)
        let fullPreviewPayload = try? MacAdjustmentTransfer.capture(
            scope: .custom(
                selectable,
                includeMasks: !isHDR && !captureState.settings.localMaskSettings.isEmpty,
                includeHeal: !isHDR && !captureState.settings.spotHealSettings.isEmpty,
                includeCaptureSharpening: false
            ),
            snapshot: captureState,
            context: sourceContext
        )

        // 默认勾选：仅参考照片里修改过的、非几何、非缺失外观的项；裁切/旋转/局部调整/修补默认不勾
        let defaultSelected: Set<AdjustmentTransferField> = computeDefaultSelectedFields(
            captureState: captureState,
            isHDR: isHDR,
            sourceContext: sourceContext,
            selectable: selectable
        )

        let hasMasks = !isHDR && !captureState.settings.localMaskSettings.isEmpty
        let hasHeal = !isHDR && !captureState.settings.spotHealSettings.isEmpty
        let hasCaptureSharpening = isRaw && !isHDR && captureState.settings.processing == .v4

        return PinejayReferenceBorrowPlan(
            sourceName: sourceName,
            takenDate: takenDate,
            isRawSource: isRaw,
            isHDRSource: isHDR,
            captureState: captureState,
            sourceContext: sourceContext,
            allowedFields: allowedFields,
            disabledFields: disabledFields,
            missingLookName: missingLookName,
            unknownParameters: unknownParams,
            defaultSelectedFields: defaultSelected,
            hasMasks: hasMasks,
            hasHeal: hasHeal,
            hasCaptureSharpening: hasCaptureSharpening,
            fullPreviewPayload: fullPreviewPayload
        )
    }

    private static func stripMissingMasterRecipe(
        from stateJSON: String,
        summaryLookName: String?,
        availableLooks: Set<String>,
        disabledFields: inout [AdjustmentTransferField: String],
        missingLookName: inout String?
    ) -> String {
        guard var rawRoot = PinejayEditCodec.parseJSONObjectDict(stateJSON) else { return stateJSON }
        let rawSettings = rawRoot["settings"] as? [String: Any]
        let rawRecipeID = (rawSettings?["masterRecipeID"] as? String) ?? (rawRoot["masterRecipeID"] as? String)
        if let recipeID = rawRecipeID, !recipeID.isEmpty {
            let recipe = MasterRecipe.recipe(for: recipeID)
            let available = recipe?.isLookAvailable() == true && availableLooks.contains("recipe:\(recipeID)")
            if !available {
                let lookLabel = summaryLookName ?? recipe?.title ?? recipeID
                missingLookName = lookLabel
                disabledFields[.look] = L10n.format("本机没有外观文件“%@”，无法借用此项", lookLabel)
                rawRoot.removeValue(forKey: "masterRecipeID")
                if var s = rawSettings {
                    s.removeValue(forKey: "masterRecipeID")
                    rawRoot["settings"] = s
                }
            }
        }
        guard let data = try? JSONSerialization.data(withJSONObject: rawRoot, options: [.sortedKeys]) else {
            return stateJSON
        }
        return String(decoding: data, as: UTF8.self)
    }

    private static func resolveMissingLook(
        in captureState: inout PhotoEditState,
        isHDR: Bool,
        summaryLookName: String?,
        availableLooks: Set<String>,
        disabledFields: inout [AdjustmentTransferField: String],
        missingLookName: inout String?
    ) {
        if isHDR {
            if let hdr = captureState.settings.hdr, !hdr.lookSettings.assetIsAvailable() {
                let lookLabel = hdr.lookSettings.name ?? summaryLookName ?? "HDR LUT"
                missingLookName = lookLabel
                disabledFields[.hdrLook] = L10n.format("本机没有外观文件“%@”，无法借用此项", lookLabel)
                captureState.settings.hdr?.lookSettings = HDRLookSettings()
            }
        } else if disabledFields[.look] == nil {
            if let recipeID = captureState.settings.masterRecipeID, !recipeID.isEmpty {
                let recipe = MasterRecipe.recipe(for: recipeID)
                let available = recipe?.isLookAvailable() == true && availableLooks.contains("recipe:\(recipeID)")
                if !available {
                    let lookLabel = summaryLookName ?? recipe?.title ?? recipeID
                    missingLookName = lookLabel
                    disabledFields[.look] = L10n.format("本机没有外观文件“%@”，无法借用此项", lookLabel)
                    captureState.settings.setTransferRecipe(nil)
                    captureState.masterRecipeID = nil
                }
            } else if let filmID = captureState.filmID, !filmID.isEmpty {
                let lookup: String
                if filmID.hasPrefix("builtin:") {
                    lookup = filmID
                } else if filmID.hasPrefix("recipe-lut:") {
                    lookup = "recipe:\(String(filmID.dropFirst(11)))"
                } else {
                    lookup = filmID
                }
                if !availableLooks.contains(lookup) {
                    let lookLabel = summaryLookName ?? friendlyMissingLookName(filmID)
                    missingLookName = lookLabel
                    disabledFields[.look] = L10n.format("本机没有外观文件“%@”，无法借用此项", lookLabel)
                }
            }
        }
    }

    private static func computeDefaultSelectedFields(
        captureState: PhotoEditState,
        isHDR: Bool,
        sourceContext: MacAdjustmentTransferContext,
        selectable: Set<AdjustmentTransferField>
    ) -> Set<AdjustmentTransferField> {
        if isHDR {
            if let modified = try? MacAdjustmentTransfer.capture(
                scope: .modified(includeMasks: false, includeHeal: false, includeCaptureSharpening: false),
                snapshot: captureState,
                context: sourceContext
            ) {
                return modified.fields
                    .subtracting(defaultExcludedGeometryFields)
                    .intersection(selectable)
            }
            return AdjustmentTransferField.hdrCommon
                .subtracting(defaultExcludedGeometryFields)
                .intersection(selectable)
        }
        if let modified = try? MacAdjustmentTransfer.capture(
            scope: .modified(includeMasks: false, includeHeal: false, includeCaptureSharpening: false),
            snapshot: captureState,
            context: sourceContext
        ) {
            return modified.fields
                .subtracting(defaultExcludedGeometryFields)
                .intersection(selectable)
        }
        return []
    }

    /// 宽容解码松鸦编辑 JSON：收集所有本机版本不认识的键与 `unknown_slices`，
    /// 即使存在更新版本的必需特性标记或无法解码的单个字段，也剥离后尽量保留其余已知字段供借用。
    static func parseBestEffortState(
        stateJSON: String,
        unknownSlicesJSON: String?
    ) -> (state: PhotoEditState, unknownParameters: [String]) {
        var unknownKeys: [String] = []
        var seenUnknown = Set<String>()
        func recordUnknown(_ name: String) {
            let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty, seenUnknown.insert(trimmed).inserted else { return }
            unknownKeys.append(trimmed)
        }

        if let unkDict = PinejayEditCodec.parseJSONObjectDict(unknownSlicesJSON) {
            for key in unkDict.keys.sorted() {
                if key == "required_features" || key == "requiredFeatures", let arr = unkDict[key] as? [Any] {
                    for item in arr {
                        if let str = item as? String { recordUnknown(str) }
                    }
                } else {
                    recordUnknown(key)
                }
            }
        }

        guard var root = PinejayEditCodec.parseJSONObjectDict(stateJSON) else {
            return (PhotoEditState(settings: Adjustments(), filmID: ""), unknownKeys)
        }

        for key in root.keys.sorted() {
            if key == "required_features" || key == "requiredFeatures" {
                if let arr = root[key] as? [Any] {
                    for item in arr {
                        if let str = item as? String { recordUnknown(str) }
                    }
                }
                root.removeValue(forKey: key)
            } else if key == "min_supported_version" {
                if let minVer = root[key] as? Int, minVer > 25 {
                    recordUnknown("min_supported_version (\(minVer))")
                }
                root.removeValue(forKey: key)
            } else if !PinejayEditCodec.knownStateKeys.contains(key) {
                recordUnknown(key)
                root.removeValue(forKey: key)
            }
        }

        if var settings = root["settings"] as? [String: Any] {
            for key in settings.keys.sorted() {
                if key == "required_features" || key == "requiredFeatures" {
                    if let arr = settings[key] as? [Any] {
                        for item in arr {
                            if let str = item as? String { recordUnknown(str) }
                        }
                    }
                    settings.removeValue(forKey: key)
                } else if !PinejayEditCodec.knownAdjustmentKeys.contains(key) {
                    recordUnknown(key)
                    settings.removeValue(forKey: key)
                }
            }
            root["settings"] = settings
        }

        if let decoded = decodeValidatedState(root) {
            return (decoded, unknownKeys)
        }

        // 若已知键中有某个字段的值超出当前版本枚举/结构，逐键剔除坏字段保留其余合法参数
        if let settings = root["settings"] as? [String: Any] {
            let metaPriority = ["settingsVersion", "schemaVersion", "processing", "exposureMode", "whiteBalanceMode"]
            let otherKeys = settings.keys.filter { !metaPriority.contains($0) }.sorted()
            let orderedKeys = metaPriority.filter { settings[$0] != nil } + otherKeys
            var kept: [String: Any] = [:]
            for key in orderedKeys {
                var probeRoot = root
                var probeSettings = kept
                probeSettings[key] = settings[key]
                probeRoot["settings"] = probeSettings
                if decodeValidatedState(probeRoot) != nil {
                    kept[key] = settings[key]
                } else {
                    recordUnknown(key)
                }
            }
            root["settings"] = kept
            if let recovered = decodeValidatedState(root) {
                return (recovered, unknownKeys)
            }
        }

        return (PhotoEditState(settings: Adjustments(), filmID: ""), unknownKeys)
    }

    private static func decodeValidatedState(_ root: [String: Any]) -> PhotoEditState? {
        guard let data = try? JSONSerialization.data(withJSONObject: root, options: [.sortedKeys]) else {
            return nil
        }
        let decoder = JSONDecoder()
        decoder.userInfo[Adjustments.legacyFormatHintKey] = Adjustments.LegacyWireFlavor.mac
        guard let state = try? decoder.decode(PhotoEditState.self, from: data) else {
            return nil
        }
        do {
            try state.settings.validateResetValues()
            if state.settings.isHDREditing {
                var sdr = state.settings
                sdr.hdr?.mode = .sdr
                try sdr.validateResetValues()
            } else if state.settings.hdr?.isValid == false {
                return nil
            }
            return state
        } catch {
            return nil
        }
    }

    private static func friendlyMissingLookName(_ filmID: String) -> String {
        let stripped: String
        if filmID.hasPrefix("builtin:") {
            stripped = String(filmID.dropFirst(8))
        } else if filmID.hasPrefix("recipe-lut:") {
            stripped = String(filmID.dropFirst(11))
        } else {
            stripped = filmID
        }
        let stem = URL(fileURLWithPath: stripped).deletingPathExtension().lastPathComponent
        return stem.isEmpty ? stripped : stem
    }
}
