import Foundation

public enum XmpImportKind: String, Codable, Equatable, Sendable {
    case unknown
    case enhancedProfile = "enhanced_profile"
    case parametricPreset = "parametric_preset"
}

public struct XmpSkippedItem: Codable, Equatable, Identifiable, Sendable {
    public let key: String
    public let reason: String
    public let detail: String

    public var id: String { "\(key)::\(reason)" }

    public init(key: String, reason: String, detail: String) {
        self.key = key
        self.reason = reason
        self.detail = detail
    }

    public var localizedReason: String {
        switch reason {
        case "unsupported_adobe_camera_profile":
            return L10n.text("Adobe 相机配置文件依赖专有显影配置，RawLab 不映射。")
        case "unsupported_local_or_ai_mask":
            return L10n.text("局部蒙版、AI 选区或污点修复不参与 XMP 预设导入。")
        case "unsupported_point_color_encoding":
            return L10n.text("Adobe 点颜色编码格式不兼容，已忽略。")
        case "unsupported_adaptive_or_proprietary":
            return L10n.text("自适应或专有 Adobe 参数无法映射，已忽略。")
        case "unsupported_legacy_process_version":
            return L10n.text("旧版处理流程（PV2003 / PV2010）参数不支持映射。")
        case "unsupported_geometry_or_denoise":
            return L10n.text("镜头配置文件或 Adobe 降噪参数不参与 XMP 预设导入。")
        case "non_transferable_geometry":
            return L10n.text("裁切或透视等几何参数不随 XMP 预设迁移。")
        case "unsupported_named_white_balance":
            return L10n.text("命名白平衡预设无法直接换算为色温/色调，已忽略。")
        case "incomplete_xmp_white_balance":
            return L10n.text("缺少完整色温信息，无法建立自定义白平衡。")
        case "unsupported_relative_wb":
            return L10n.text("相对白平衡增量不参与 XMP 预设导入。")
        case "conflicting_relative_wb":
            return L10n.text("同时包含 RAW 色温白平衡，已忽略相对白平衡增量。")
        case "unsupported_vignette_style":
            return L10n.text("仅支持标准暗角样式（Style 1），已忽略此样式设置。")
        case "unsupported_value":
            return L10n.text("参数值格式无效或超出支持范围，已忽略。")
        case "unsupported_xmp_tag":
            return L10n.text("此 Adobe Camera Raw XMP 标签暂不支持映射。")
        default:
            return detail.isEmpty ? reason : detail
        }
    }
}

public struct XmpWarningItem: Codable, Equatable, Identifiable, Sendable {
    public let code: String
    public let detail: String

    public var id: String { code }

    public init(code: String, detail: String = "") {
        self.code = code
        self.detail = detail
    }

    enum CodingKeys: String, CodingKey {
        case code, detail
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        self.code = try container.decode(String.self, forKey: .code)
        self.detail = try container.decodeIfPresent(String.self, forKey: .detail) ?? ""
    }

    public var localizedMessage: String {
        switch code {
        case "raw_only_white_balance":
            return L10n.text("包含仅适用于 RAW 的白平衡（色温/色调），无法应用到 JPEG/PNG/TIFF 等栅格照片。")
        case "tone_curve_adjusted_approximate":
            return L10n.text("色调曲线已近似调整（超过 33 点重采样或非单调过冲钳制）。")
        case "enhanced_profile_companion_parameters":
            return L10n.text("Enhanced Profile 附带的滑块参数（crs:Parameters）不会烘焙到独立 LUT 中。")
        default:
            return detail.isEmpty ? code : detail
        }
    }
}

public struct XmpLookTableMetadata: Codable, Equatable, Sendable {
    public let hueDivisions: Int
    public let satDivisions: Int
    public let valDivisions: Int
    public let encoding: String
    public let minAmount: Double
    public let maxAmount: Double

    enum CodingKeys: String, CodingKey {
        case hueDivisions = "hue_divisions"
        case satDivisions = "sat_divisions"
        case valDivisions = "val_divisions"
        case encoding
        case minAmount = "min_amount"
        case maxAmount = "max_amount"
    }
}

public struct XmpRgbTableMetadata: Codable, Equatable, Sendable {
    public let dimensions: Int
    public let divisions: Int
    public let primaries: Int
    public let gamma: Int
    public let gamut: Int
    public let minAmount: Double
    public let maxAmount: Double

    enum CodingKeys: String, CodingKey {
        case dimensions, divisions, primaries, gamma, gamut
        case minAmount = "min_amount"
        case maxAmount = "max_amount"
    }
}

public struct XmpImportReport: Codable, Equatable {
    public let schema: String
    public let kind: XmpImportKind
    public let kindCode: Int
    public let profileName: String?
    public let dcTitle: String?
    public let group: String?
    public let uuid: String?
    public let copyright: String?
    public let presetType: String?
    public let processVersion: String?
    public let supportsAmount: Bool
    public let supportsMonochrome: Bool
    public let defaultAmount: Double
    public let hasLookTable: Bool
    public let hasRgbTable: Bool
    public let lookTable: XmpLookTableMetadata?
    public let rgbTable: XmpRgbTableMetadata?
    public let cubeContractState: Int?
    public let sourceBytes: UInt64?
    public let sourceSHA256: String?
    public let presetPayload: AdjustmentTransferPayload?
    public let mappedFields: [String]
    public let skippedItems: [XmpSkippedItem]
    public let warnings: [String]
    public let warningItems: [XmpWarningItem]
    public let sidecarWritten: Bool

    enum CodingKeys: String, CodingKey {
        case schema, kind, group, uuid, copyright, warnings
        case kindCode = "kind_code"
        case profileName = "profile_name"
        case dcTitle = "dc_title"
        case presetType = "preset_type"
        case processVersion = "process_version"
        case supportsAmount = "supports_amount"
        case supportsMonochrome = "supports_monochrome"
        case defaultAmount = "default_amount"
        case hasLookTable = "has_look_table"
        case hasRgbTable = "has_rgb_table"
        case lookTable = "look_table"
        case rgbTable = "rgb_table"
        case cubeContractState = "cube_contract_state"
        case sourceBytes = "source_bytes"
        case sourceSHA256 = "source_sha256"
        case presetPayload = "preset_payload"
        case mappedFields = "mapped_fields"
        case skippedItems = "skipped_items"
        case warningItems = "warning_items"
        case sidecarWritten = "sidecar_written"
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        self.schema = try container.decode(String.self, forKey: .schema)
        self.kind = try container.decode(XmpImportKind.self, forKey: .kind)
        self.kindCode = try container.decode(Int.self, forKey: .kindCode)
        self.profileName = try container.decodeIfPresent(String.self, forKey: .profileName)
        self.dcTitle = try container.decodeIfPresent(String.self, forKey: .dcTitle)
        self.group = try container.decodeIfPresent(String.self, forKey: .group)
        self.uuid = try container.decodeIfPresent(String.self, forKey: .uuid)
        self.copyright = try container.decodeIfPresent(String.self, forKey: .copyright)
        self.presetType = try container.decodeIfPresent(String.self, forKey: .presetType)
        self.processVersion = try container.decodeIfPresent(String.self, forKey: .processVersion)
        self.supportsAmount = try container.decode(Bool.self, forKey: .supportsAmount)
        self.supportsMonochrome = try container.decode(Bool.self, forKey: .supportsMonochrome)
        self.defaultAmount = try container.decode(Double.self, forKey: .defaultAmount)
        self.hasLookTable = try container.decode(Bool.self, forKey: .hasLookTable)
        self.hasRgbTable = try container.decode(Bool.self, forKey: .hasRgbTable)
        self.lookTable = try container.decodeIfPresent(XmpLookTableMetadata.self, forKey: .lookTable)
        self.rgbTable = try container.decodeIfPresent(XmpRgbTableMetadata.self, forKey: .rgbTable)
        self.cubeContractState = try container.decodeIfPresent(Int.self, forKey: .cubeContractState)
        self.sourceBytes = try container.decodeIfPresent(UInt64.self, forKey: .sourceBytes)
        self.sourceSHA256 = try container.decodeIfPresent(String.self, forKey: .sourceSHA256)
        self.presetPayload = try container.decodeIfPresent(AdjustmentTransferPayload.self, forKey: .presetPayload)
        self.mappedFields = try container.decode([String].self, forKey: .mappedFields)
        self.skippedItems = try container.decode([XmpSkippedItem].self, forKey: .skippedItems)
        self.warnings = try container.decodeIfPresent([String].self, forKey: .warnings) ?? []
        self.warningItems = try container.decodeIfPresent([XmpWarningItem].self, forKey: .warningItems) ?? []
        self.sidecarWritten = try container.decode(Bool.self, forKey: .sidecarWritten)
    }

    public init(
        schema: String = "rawlab.xmp_import.v1",
        kind: XmpImportKind,
        kindCode: Int = 0,
        profileName: String? = nil,
        dcTitle: String? = nil,
        group: String? = nil,
        uuid: String? = nil,
        copyright: String? = nil,
        presetType: String? = nil,
        processVersion: String? = nil,
        supportsAmount: Bool = false,
        supportsMonochrome: Bool = false,
        defaultAmount: Double = 1.0,
        hasLookTable: Bool = false,
        hasRgbTable: Bool = false,
        lookTable: XmpLookTableMetadata? = nil,
        rgbTable: XmpRgbTableMetadata? = nil,
        cubeContractState: Int? = nil,
        sourceBytes: UInt64? = nil,
        sourceSHA256: String? = nil,
        presetPayload: AdjustmentTransferPayload? = nil,
        mappedFields: [String] = [],
        skippedItems: [XmpSkippedItem] = [],
        warnings: [String] = [],
        warningItems: [XmpWarningItem] = [],
        sidecarWritten: Bool = false
    ) {
        self.schema = schema
        self.kind = kind
        self.kindCode = kindCode
        self.profileName = profileName
        self.dcTitle = dcTitle
        self.group = group
        self.uuid = uuid
        self.copyright = copyright
        self.presetType = presetType
        self.processVersion = processVersion
        self.supportsAmount = supportsAmount
        self.supportsMonochrome = supportsMonochrome
        self.defaultAmount = defaultAmount
        self.hasLookTable = hasLookTable
        self.hasRgbTable = hasRgbTable
        self.lookTable = lookTable
        self.rgbTable = rgbTable
        self.cubeContractState = cubeContractState
        self.sourceBytes = sourceBytes
        self.sourceSHA256 = sourceSHA256
        self.presetPayload = presetPayload
        self.mappedFields = mappedFields
        self.skippedItems = skippedItems
        self.warnings = warnings
        self.warningItems = warningItems
        self.sidecarWritten = sidecarWritten
    }

    public var mappedTransferFields: [AdjustmentTransferField] {
        let mappedSet = Set(mappedFields)
        return AdjustmentTransferField.allCases.filter { mappedSet.contains($0.rawValue) }
    }

    public var hasRawOnlyWhiteBalance: Bool {
        presetPayload?.source.isRaw == true &&
            presetPayload?[.whiteBalanceMode]?.string == "temperature"
    }

    public var localizedWarnings: [String] {
        if !warningItems.isEmpty {
            return warningItems.map(\.localizedMessage)
        }
        return warnings
    }

    public func resolvedDisplayName(
        dcTitle: String? = nil,
        sourceURL: URL? = nil,
        sourceName: String? = nil
    ) -> String {
        if let profileName {
            let trimmed = profileName.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmed.isEmpty { return trimmed }
        }
        if let effectiveTitle = dcTitle ?? self.dcTitle {
            let trimmed = effectiveTitle.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmed.isEmpty { return trimmed }
        }
        if let stem = sourceURL?.deletingPathExtension().lastPathComponent
            .trimmingCharacters(in: .whitespacesAndNewlines), !stem.isEmpty {
            return stem
        }
        if let sourceName {
            let stem = URL(fileURLWithPath: sourceName).deletingPathExtension().lastPathComponent
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if !stem.isEmpty { return stem }
        }
        return L10n.text("未命名 XMP")
    }
}

public struct XmpInspectionResult: Equatable {
    public let report: XmpImportReport
    public let displayName: String
    public let dcTitle: String?

    public init(report: XmpImportReport, displayName: String, dcTitle: String? = nil) {
        self.report = report
        self.displayName = displayName
        self.dcTitle = dcTitle
    }
}

public struct XmpPresetImportDraft: Identifiable, Equatable {
    public let id: UUID
    public let sourceURL: URL
    public let inspection: XmpInspectionResult

    public init(id: UUID = UUID(), sourceURL: URL, inspection: XmpInspectionResult) {
        self.id = id
        self.sourceURL = sourceURL
        self.inspection = inspection
    }
}

public struct XmpEnhancedProfileConversion: Equatable {
    public let cubeData: Data
    public let report: XmpImportReport
    public let displayName: String
    public let dcTitle: String?

    public init(cubeData: Data, report: XmpImportReport, displayName: String, dcTitle: String? = nil) {
        self.cubeData = cubeData
        self.report = report
        self.displayName = displayName
        self.dcTitle = dcTitle
    }
}

public enum XmpImportError: LocalizedError, Equatable, Sendable {
    case securityLimit(code: String, message: String)
    case invalidXml(code: String, message: String)
    case unsupported(code: String, message: String)
    case ioError(code: String, message: String)
    case processingError(code: String, message: String)
    case nothingMappable
    case notEnhancedProfile

    public var errorDescription: String? {
        switch self {
        case .securityLimit(let code, let message):
            if code == "xml_doctype_rejected" || code == "xmp_forbidden_dtd" {
                return L10n.text("XMP 文件包含不受支持的 DTD 或实体声明，出于安全考虑已拒绝导入。")
            }
            if code == "xmp_too_large" {
                return L10n.text("XMP 文件超过 16 MiB 安全大小限制。")
            }
            if code == "xml_depth_exceeded" || code == "xml_node_limit_exceeded" || code == "xml_attribute_limit_exceeded"
                || code == "xmp_depth_limit" || code == "xmp_node_limit" || code == "xmp_attribute_limit" {
                return L10n.text("XMP 文件结构嵌套或节点数量超出安全限制。")
            }
            return message.isEmpty ? L10n.text("XMP 文件超出安全限制。") : message
        case .invalidXml(_, let message):
            return message.isEmpty
                ? L10n.text("XMP 文件格式无效或已损坏。")
                : L10n.format("XMP 文件格式无效：%@", message)
        case .unsupported(let code, let message):
            if code == "not_enhanced_profile" {
                return L10n.text("此 XMP 文件不含嵌入 LUT 查找表（RGBTable / LookTable）。")
            }
            return message.isEmpty ? L10n.text("暂不支持导入此 XMP 文件。") : message
        case .ioError(_, let message):
            return message.isEmpty ? L10n.text("无法读取 XMP 文件。") : message
        case .processingError(_, let message):
            return message.isEmpty ? L10n.text("转换 XMP 文件时发生错误。") : message
        case .nothingMappable:
            return L10n.text("此 XMP 文件没有可导入的调整参数。")
        case .notEnhancedProfile:
            return L10n.text("此 XMP 文件不含嵌入 LUT 查找表（RGBTable / LookTable）。")
        }
    }
}
