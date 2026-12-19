import CryptoKit
import Foundation

public protocol BatchRenderError: Error {
    var isAICancelled: Bool { get }
    var isOutputIO: Bool { get }
}

public enum BatchExportEnvironment {
    public static var isRasterInput: (URL) -> Bool = { PhotoInputClassification.isRasterInput($0) }
    public static var isX3fInput: (URL) -> Bool = { $0.pathExtension.lowercased() == "x3f" }
    public static var defaultX3fMode: (URL) throws -> X3fMode = { _ in throw CocoaError(.featureUnsupported) }
    public static var isAICancelledError: (Error) -> Bool = { ($0 as? BatchRenderError)?.isAICancelled == true }
    public static var isOutputIOError: (Error) -> Bool = { ($0 as? BatchRenderError)?.isOutputIO == true }
}
public typealias MacBatchExportEnvironment = BatchExportEnvironment

public enum BatchJournalVersionKey: String, CaseIterable, Sendable {
    case job, frozen, frozenSettings, processing, masterRecipeSettings, hdrProcessing, hdrRecord, hdrCameraDevelopment
    public var maxSupportedVersion: Int {
        switch self {
        case .job: return 3
        case .frozen, .frozenSettings, .hdrCameraDevelopment: return 1
        case .processing: return ProcessingIdentity.current.version
        case .masterRecipeSettings: return 5
        case .hdrProcessing: return 10
        case .hdrRecord: return 11
        }
    }
}
public enum BatchSourceKind: String, Codable, Equatable, Sendable { case raw, raster }
public enum BatchTargetStatus: String, Codable, Equatable, Sendable {
    case pending, processing, publishing, needsConfirmation, succeeded, failed, cancelled
    public var title: String {
        switch self {
        case .pending: return L10n.text("等待导出"); case .processing: return L10n.text("正在显影")
        case .publishing: return L10n.text("正在保存"); case .needsConfirmation: return L10n.text("保存结果待确认")
        case .succeeded: return L10n.text("已保存"); case .failed: return L10n.text("导出失败"); case .cancelled: return L10n.text("未处理")
        }
    }
}
public enum BatchJobStatus: String, Codable, Equatable, Sendable { case draft, running, completed, partialFailure, cancelled, interrupted, failed }
public enum BatchExportError: LocalizedError, CustomNSError {
    case target(String), global(String, underlying: Error? = nil), uncertain(String, underlying: Error? = nil)
    public var errorDescription: String? { switch self { case .target(let m), .global(let m, _), .uncertain(let m, _): return m } }
    public var underlyingError: Error? { switch self { case .target: return nil; case .global(_, let e), .uncertain(_, let e): return e } }
    public var errorUserInfo: [String: Any] {
        var info = [String: Any]()
        if let d = errorDescription { info[NSLocalizedDescriptionKey] = d }; if let e = underlyingError { info[NSUnderlyingErrorKey] = e }; return info
    }
}
public enum BatchItemStatus: String, Codable, Sendable {
    case waiting, running, publishing, succeeded, failed
    public var title: String {
        switch self { case .waiting: return L10n.text("等待导出"); case .running, .publishing: return L10n.text("正在导出"); case .succeeded: return L10n.text("已导出"); case .failed: return L10n.text("导出失败") }
    }
}
public enum BatchRunScope: Sendable { case unfinished, failed }
public enum BatchExportFailure: LocalizedError, Sendable {
    case destination, changedInput, missingLook, noSelection
    public var errorDescription: String? {
        switch self {
        case .destination: return L10n.text("无法写入输出目录，请检查访问权限和剩余空间。")
        case .changedInput: return L10n.text("原始文件已被替换，请重新选择照片。")
        case .missingLook: return L10n.text("任务使用的外观文件不可用，请重新创建任务。")
        case .noSelection: return L10n.text("请至少选择一张照片。")
        }
    }
}

internal enum BatchExportCore {
    static let maxSupportedJobVersion = 2

    static func sha256(of url: URL) throws -> String {
        let h = try FileHandle(forReadingFrom: url); defer { try? h.close() }
        var hasher = SHA256()
        while true { let c = try h.read(upToCount: 1024 * 1024) ?? Data(); if c.isEmpty { break }; hasher.update(data: c) }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    static func validateSettings(_ settings: Adjustments) throws {
        do {
            try settings.validateResetValues()
            if settings.isHDREditing { var sdr = settings; sdr.hdr?.mode = .sdr; try sdr.validateResetValues() }
            else if settings.hdr?.isValid == false { throw CocoaError(.fileReadCorruptFile) }
        } catch { throw CocoaError(.fileReadCorruptFile) }
    }

    static func resolveSettings(_ base: Adjustments, isRaw: Bool, isX3f: Bool,
                                defaultRawExposureMode: ExposureMode, resolveX3fMode: () throws -> X3fMode) throws -> Adjustments {
        var r = base; r.exposureMode = isRaw ? defaultRawExposureMode : .sensor
        if isX3f { r.x3fMode = try resolveX3fMode() }
        return r
    }

    static func itemType(atPath path: String) throws -> FileAttributeType? {
        do { return try FileManager.default.attributesOfItem(atPath: path)[.type] as? FileAttributeType }
        catch let e as NSError where (e.domain == NSCocoaErrorDomain && e.code == NSFileReadNoSuchFileError) || (e.domain == NSPOSIXErrorDomain && e.code == ENOENT) { return nil }
    }

    static func quarantineCorruptFile(at url: URL, in directory: URL, now: Date = Date()) throws -> URL {
        let f = DateFormatter(); f.calendar = Calendar(identifier: .gregorian)
        f.locale = Locale(identifier: "en_US_POSIX"); f.timeZone = TimeZone(secondsFromGMT: 0); f.dateFormat = "yyyyMMdd'T'HHmmss'Z'"
        let baseName = "\(url.lastPathComponent).corrupt-\(f.string(from: now))"
        var suffix = 0
        while true {
            let dest = directory.appendingPathComponent(suffix == 0 ? baseName : "\(baseName)-\(suffix)")
            if !FileManager.default.fileExists(atPath: dest.path) { try FileManager.default.moveItem(at: url, to: dest); return dest }
            suffix += 1
        }
    }

    static func writeAtomic(_ data: Data, to destination: URL, in directory: URL, wrapError: ((Error) -> Error)? = nil) throws {
        do {
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
            let tmp = directory.appendingPathComponent(".\(destination.lastPathComponent).tmp-\(UUID().uuidString)")
            try data.write(to: tmp, options: .atomic)
            _ = try? FileManager.default.replaceItemAt(destination, withItemAt: tmp)
            if FileManager.default.fileExists(atPath: tmp.path) { try? FileManager.default.removeItem(at: destination); try FileManager.default.moveItem(at: tmp, to: destination) }
        } catch { throw wrapError?(error) ?? error }
    }

    static func isUnsupportedFutureJournal(_ data: Data, maxJobVersion: Int = BatchJournalVersionKey.job.maxSupportedVersion) -> Bool {
        if let backend = RawLabCoreBackends.batchJournal {
            return backend.isFutureBytes(data, maxJobVersion: Int32(maxJobVersion))
        }
        guard let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return false }
        func intAbove(_ val: Any?, _ limit: Int) -> Bool {
            guard let n = val as? NSNumber, CFGetTypeID(n) != CFBooleanGetTypeID() else { return false }
            let d = n.decimalValue; var r = Decimal(), c = d; NSDecimalRound(&r, &c, 0, .plain)
            return !d.isNaN && d == r && d > Decimal(limit)
        }
        func futureSettings(_ val: Any?) -> Bool {
            guard let s = val as? [String: Any] else { return false }
            if let p = s["processing"] as? [String: Any], p["family"] as? String == "rawlab", intAbove(p["version"], BatchJournalVersionKey.processing.maxSupportedVersion) { return true }
            if intAbove(s["masterRecipeSettingsVersion"], BatchJournalVersionKey.masterRecipeSettings.maxSupportedVersion) { return true }
            if let h = s["hdr"] as? [String: Any] {
                if intAbove(h["hdr_processing_version"], BatchJournalVersionKey.hdrProcessing.maxSupportedVersion) || intAbove(h["record_version"], BatchJournalVersionKey.hdrRecord.maxSupportedVersion) { return true }
                if let cd = h["camera_development"] as? [String: Any], intAbove(cd["version"], BatchJournalVersionKey.hdrCameraDevelopment.maxSupportedVersion) { return true }
            }
            return false
        }
        if intAbove(obj["version"], maxJobVersion) { return true }
        if futureSettings(obj["settings"]) || futureSettings((obj["source"] as? [String: Any])?["settings"]) { return true }
        let entries = (obj["targets"] as? [[String: Any]] ?? []) + (obj["items"] as? [[String: Any]] ?? [])
        return entries.contains {
            guard let f = $0["frozen"] as? [String: Any] else { return false }
            return intAbove(f["version"], BatchJournalVersionKey.frozen.maxSupportedVersion) || intAbove(f["settingsVersion"], BatchJournalVersionKey.frozenSettings.maxSupportedVersion) || futureSettings(f["settings"])
        }
    }

    static func jobDirectory(root: URL, jobID: UUID) throws -> URL {
        let dir = root.appendingPathComponent(jobID.uuidString, isDirectory: true)
        do { try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true); return dir }
        catch { throw BatchExportError.global(error.localizedDescription, underlying: error) }
    }
    static func appSupportSubdirectory(_ name: String) -> URL {
        let support = (try? FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true))
            ?? FileManager.default.temporaryDirectory
        return support.appendingPathComponent(name, isDirectory: true)
    }

    static func isOutputIOFailure(_ error: Error, directory: URL) -> Bool {
        let ns = error as NSError
        if ns.domain == NSCocoaErrorDomain && [NSFileWriteOutOfSpaceError, NSFileWriteNoPermissionError, NSFileWriteVolumeReadOnlyError, NSFileWriteUnknownError].contains(ns.code) { return true }
        if ns.domain == NSPOSIXErrorDomain && [ENOSPC, EROFS, EACCES, EPERM, EIO].contains(Int32(ns.code)) { return true }
        return !FileManager.default.isWritableFile(atPath: directory.path)
    }

    static func safeFilename(_ name: String) -> String {
        let cleaned = name.trimmingCharacters(in: .whitespacesAndNewlines).replacingOccurrences(of: "/", with: "-").replacingOccurrences(of: ":", with: "-")
        return cleaned.isEmpty ? "RawLab" : cleaned
    }
}

public struct BatchFrozenSettings: Codable, Equatable {
    public var version = 1, settingsVersion = 1
    public let ordinal: Int; public let settings: Adjustments; public let inputSHA256: String?
    public var lookURL: URL?; public let lookSHA256: String?, lookName: String?
    public let outputFormat: ExportFormat; public let longEdge: Int?; public let outputSharpening: OutputSharpening?
    public let tiffCompression: TiffCompression?; public let exportColorSpace: ExportColorSpace?
    public let jpegQuality: Int?
    public let includeLocation: Bool?; public let includeSerialNumbers: Bool?
    public var look: URL? { get { lookURL } set { lookURL = newValue } }
    public var effectiveOutputSharpening: OutputSharpening { outputFormat == .renderedDNG ? .off : (outputSharpening ?? .off) }
    public var effectiveTiffCompression: TiffCompression { outputFormat == .tiff ? (tiffCompression ?? .deflate) : .deflate }
    public var effectiveExportColorSpace: ExportColorSpace { outputFormat.supportsExportColorSpace ? (exportColorSpace ?? .sRGB) : .sRGB }
    public var effectiveJpegQuality: Int { outputFormat.supportsJpegQuality ? ExportJPEGQuality.normalized(jpegQuality) : ExportJPEGQuality.defaultQuality }
    public var effectiveIncludeLocation: Bool { outputFormat != .renderedDNG && (includeLocation ?? false) }
    public var effectiveIncludeSerialNumbers: Bool { outputFormat != .renderedDNG && (includeSerialNumbers ?? false) }

    public init(version: Int = 1, settingsVersion: Int = 1, ordinal: Int, settings: Adjustments, inputSHA256: String? = nil,
                lookURL: URL? = nil, lookSHA256: String? = nil, lookName: String? = nil, outputFormat: ExportFormat, longEdge: Int? = nil, outputSharpening: OutputSharpening? = nil,
                tiffCompression: TiffCompression? = nil, exportColorSpace: ExportColorSpace? = nil, jpegQuality: Int? = nil,
                includeLocation: Bool? = nil, includeSerialNumbers: Bool? = nil) {
        self.version = version; self.settingsVersion = settingsVersion; self.ordinal = ordinal; self.settings = settings
        self.inputSHA256 = inputSHA256; self.lookURL = lookURL; self.lookSHA256 = lookSHA256; self.lookName = lookName
        self.outputFormat = outputFormat; self.longEdge = longEdge; self.outputSharpening = outputSharpening
        self.tiffCompression = tiffCompression; self.exportColorSpace = exportColorSpace; self.jpegQuality = jpegQuality
        self.includeLocation = includeLocation; self.includeSerialNumbers = includeSerialNumbers
    }
    public init(version: Int = 1, settingsVersion: Int = 1, ordinal: Int, settings: Adjustments, look: URL?,
                lookSHA256: String?, lookName: String?, outputFormat: ExportFormat, longEdge: Int?, outputSharpening: OutputSharpening? = nil,
                tiffCompression: TiffCompression? = nil, exportColorSpace: ExportColorSpace? = nil, jpegQuality: Int? = nil,
                includeLocation: Bool? = nil, includeSerialNumbers: Bool? = nil) {
        self.init(version: version, settingsVersion: settingsVersion, ordinal: ordinal, settings: settings, inputSHA256: nil,
                  lookURL: look, lookSHA256: lookSHA256, lookName: lookName, outputFormat: outputFormat, longEdge: longEdge, outputSharpening: outputSharpening,
                  tiffCompression: tiffCompression, exportColorSpace: exportColorSpace, jpegQuality: jpegQuality,
                  includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
    }
    public enum CodingKeys: String, CodingKey {
        case version, settingsVersion, ordinal, settings, inputSHA256, lookURL, look, lookSHA256, lookName, outputFormat, longEdge, outputSharpening
        case tiffCompression = "tiff_compression", exportColorSpace = "color_space", jpegQuality = "jpeg_quality"
        case includeLocation = "include_location", includeSerialNumbers = "include_serial_numbers"
    }
    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        version = try c.decodeIfPresent(Int.self, forKey: .version) ?? 1; settingsVersion = try c.decodeIfPresent(Int.self, forKey: .settingsVersion) ?? 1
        ordinal = try c.decode(Int.self, forKey: .ordinal); settings = try c.decode(Adjustments.self, forKey: .settings)
        inputSHA256 = try c.decodeIfPresent(String.self, forKey: .inputSHA256)
        lookURL = try c.decodeIfPresent(URL.self, forKey: .lookURL) ?? c.decodeIfPresent(URL.self, forKey: .look)
        lookSHA256 = try c.decodeIfPresent(String.self, forKey: .lookSHA256); lookName = try c.decodeIfPresent(String.self, forKey: .lookName)
        outputFormat = try c.decode(ExportFormat.self, forKey: .outputFormat); longEdge = try c.decodeIfPresent(Int.self, forKey: .longEdge)
        outputSharpening = try c.decodeIfPresent(OutputSharpening.self, forKey: .outputSharpening)
        tiffCompression = try c.decodeIfPresent(TiffCompression.self, forKey: .tiffCompression)
        exportColorSpace = try c.decodeIfPresent(ExportColorSpace.self, forKey: .exportColorSpace)
        jpegQuality = try c.decodeIfPresent(Int.self, forKey: .jpegQuality)
        includeLocation = try c.decodeIfPresent(Bool.self, forKey: .includeLocation)
        includeSerialNumbers = try c.decodeIfPresent(Bool.self, forKey: .includeSerialNumbers)
    }
    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(version, forKey: .version); try c.encode(settingsVersion, forKey: .settingsVersion)
        try c.encode(ordinal, forKey: .ordinal); try c.encode(settings, forKey: .settings)
        if let inputSHA256 { try c.encode(inputSHA256, forKey: .inputSHA256); try c.encodeIfPresent(lookURL, forKey: .lookURL) }
        else { try c.encodeIfPresent(lookURL, forKey: .look) }
        try c.encodeIfPresent(lookSHA256, forKey: .lookSHA256); try c.encodeIfPresent(lookName, forKey: .lookName)
        try c.encode(outputFormat, forKey: .outputFormat); try c.encodeIfPresent(longEdge, forKey: .longEdge)
        try c.encodeIfPresent(outputSharpening, forKey: .outputSharpening)
        if outputFormat == .tiff || effectiveTiffCompression != .deflate {
            try c.encode(effectiveTiffCompression, forKey: .tiffCompression)
        }
        if effectiveExportColorSpace != .sRGB {
            try c.encode(effectiveExportColorSpace, forKey: .exportColorSpace)
        }
        if outputFormat.supportsJpegQuality || effectiveJpegQuality != ExportJPEGQuality.defaultQuality {
            try c.encode(effectiveJpegQuality, forKey: .jpegQuality)
        }
        if effectiveIncludeLocation {
            try c.encode(true, forKey: .includeLocation)
        }
        if effectiveIncludeSerialNumbers {
            try c.encode(true, forKey: .includeSerialNumbers)
        }
    }
    public static func checksum(_ url: URL) throws -> String {
        try MacResourceDigestCache.shared.fingerprintDigest(for: url).digest.map { String(format: "%02x", $0) }.joined()
    }
    public static func validateSettings(_ settings: Adjustments) throws { try BatchExportCore.validateSettings(settings) }
    public func validate() throws {
        func digest(_ v: String?) -> Bool { v?.count == 64 && v!.allSatisfy { "0123456789abcdef".contains($0) } }
        guard version == 1, settingsVersion == 1, ordinal >= 0, ExportJPEGQuality.isValid(jpegQuality) else { throw CocoaError(.fileReadCorruptFile) }
        if let inputSHA256 {
            guard ExportSize.isValid(longEdge), digest(inputSHA256),
                  (lookURL == nil && lookSHA256 == nil && !settings.requiresLUTFile) || (lookURL != nil && digest(lookSHA256)) else { throw CocoaError(.fileReadCorruptFile) }
        } else {
            guard longEdge.map({ (1...65535).contains($0) }) ?? true,
                  settings.isHDREditing || !settings.requiresLUTFile || lookURL != nil,
                  (lookURL == nil && lookSHA256 == nil) || (lookURL != nil && digest(lookSHA256)) else { throw CocoaError(.fileReadCorruptFile) }
        }
        try Self.validateSettings(settings)
    }
    public func verifyFiles(input: URL) throws {
        if let inputSHA256, (try? PhotoIdentity.cachedFallback(for: input).contentIdentifier) != inputSHA256 {
            throw BatchExportError.target(L10n.text("原始文件已被替换，请重新选择照片。"))
        }
        if let lookURL, (try? PhotoIdentity.cachedFallback(for: lookURL).contentIdentifier) != lookSHA256 {
            throw BatchExportError.target(L10n.text("任务使用的外观文件不可用，请重新创建任务。"))
        }
    }
    public func verifyLook() throws {
        if let lookURL { guard let expected = lookSHA256, (try? Self.checksum(lookURL)) == expected else { throw BatchExportFailure.missingLook } }
    }
}
public typealias MacBatchFrozenSettings = BatchFrozenSettings

public struct BatchSourceSnapshot: Codable, Equatable {
    public let identity: PhotoIdentity; public var sourceFile: PhotoSourceFile; public let displayName: String
    public let sourceKind: BatchSourceKind; public let settings: Adjustments; public var lookURL: URL?; public var lookName: String?

    enum CodingKeys: String, CodingKey { case sourceFile = "sourceURL", identity, displayName, sourceKind, settings, lookURL, lookName }
    public init(identity: PhotoIdentity, sourceFile: PhotoSourceFile, displayName: String, sourceKind: BatchSourceKind = .raw,
                settings: Adjustments, lookURL: URL? = nil, lookName: String? = nil) {
        self.identity = identity; self.sourceFile = sourceFile; self.displayName = displayName
        self.sourceKind = sourceKind; self.settings = settings; self.lookURL = lookURL; self.lookName = lookName
    }
    public init(identity: PhotoIdentity, sourceURL: URL, displayName: String, sourceKind: BatchSourceKind = .raw,
                settings: Adjustments, lookURL: URL? = nil, lookName: String? = nil) {
        self.init(identity: identity, sourceFile: .externallyManaged(sourceURL), displayName: displayName,
                  sourceKind: sourceKind, settings: settings, lookURL: lookURL, lookName: lookName)
    }
    public var sourceURL: URL { get { sourceFile.withReadAccess { $0 } } set { sourceFile = .externallyManaged(newValue) } }
    public func settings(for targetKind: BatchSourceKind) -> Adjustments {
        if sourceKind == .raw, targetKind == .raster { var r = settings; r.lensCorrection = r.lensCorrection?.defringeOnly; return r }
        guard sourceKind == .raster, targetKind == .raw else { return settings }
        var r = settings; r.exposureMode = Adjustments.default.exposureMode; r.whiteBalanceMode = .camera; r.temperature = 6500
        if r.masterRecipeID == nil { r.tint = 0 }; r.lensCorrection = r.lensCorrection?.defringeOnly; return r
    }
    public func settings(for target: BatchTarget, resolveX3fMode: BatchExportJob.X3fModeResolver = BatchExportJob.resolveX3fMode) throws -> Adjustments {
        var r = settings(for: target.sourceKind); if target.isX3f { r.selectX3fMode(try resolveX3fMode(target.identity, target.sourceURL)) }; return r
    }
}

public struct BatchTarget: Codable, Equatable, Identifiable {
    public let identity: PhotoIdentity; public var sourceURL: URL; public let displayName: String; public var sourceKind: BatchSourceKind
    public var status: BatchTargetStatus; public var errorMessage: String?, outputName: String, outputAssetIdentifier: String?, outputFileURL: URL?; public var frozen: BatchFrozenSettings?
    public var id: String { identity.key }
    public var isX3f: Bool { sourceKind == .raw && (BatchExportEnvironment.isX3fInput(sourceURL) || URL(fileURLWithPath: displayName).pathExtension.lowercased() == "x3f") }

    public init(identity: PhotoIdentity, sourceURL: URL, displayName: String, sourceKind: BatchSourceKind = .raw, status: BatchTargetStatus = .pending,
                errorMessage: String? = nil, outputName: String? = nil, outputFileURL: URL? = nil, outputAssetIdentifier: String? = nil, frozen: BatchFrozenSettings? = nil) {
        self.identity = identity; self.sourceURL = sourceURL; self.displayName = displayName; self.sourceKind = sourceKind
        self.status = status; self.errorMessage = errorMessage; self.outputName = outputName ?? OutputNameAllocator.baseName(for: displayName)
        self.outputAssetIdentifier = outputAssetIdentifier; self.outputFileURL = outputFileURL; self.frozen = frozen
    }
    enum CodingKeys: String, CodingKey { case identity, sourceURL, displayName, sourceKind, status, errorMessage, outputName, outputAssetIdentifier, outputFileURL, frozen }
    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        identity = try c.decode(PhotoIdentity.self, forKey: .identity); sourceURL = try c.decode(URL.self, forKey: .sourceURL)
        displayName = try c.decode(String.self, forKey: .displayName); sourceKind = try c.decodeIfPresent(BatchSourceKind.self, forKey: .sourceKind) ?? .raw
        status = try c.decodeIfPresent(BatchTargetStatus.self, forKey: .status) ?? .pending; errorMessage = try c.decodeIfPresent(String.self, forKey: .errorMessage)
        outputName = try c.decodeIfPresent(String.self, forKey: .outputName) ?? OutputNameAllocator.baseName(for: displayName)
        outputAssetIdentifier = try c.decodeIfPresent(String.self, forKey: .outputAssetIdentifier)
        outputFileURL = try c.decodeIfPresent(URL.self, forKey: .outputFileURL); frozen = try c.decodeIfPresent(BatchFrozenSettings.self, forKey: .frozen)
    }
}

public struct BatchExportJob: Codable, Equatable, Identifiable {
    public static var defaultX3fModeProvider: ((URL) throws -> X3fMode)? {
        get { BatchExportEnvironment.defaultX3fMode }
        set { BatchExportEnvironment.defaultX3fMode = newValue ?? { _ in throw CocoaError(.featureUnsupported) } }
    }
    public var version = 1; public var settingsMode: BatchSettingsMode = .uniformFrozen; public let id: UUID
    public var source: BatchSourceSnapshot; public var targets: [BatchTarget]; public var status: BatchJobStatus; public var outputFormat: ExportFormat
    public var longEdge: Int?, outputSharpening: OutputSharpening?, tiffCompression: TiffCompression?, exportColorSpace: ExportColorSpace?, jpegQuality: Int?
    public var includeLocation: Bool?, includeSerialNumbers: Bool?
    public var createdAt: Date, updatedAt: Date, globalError: String?
    public var effectiveOutputSharpening: OutputSharpening { outputFormat == .renderedDNG ? .off : (outputSharpening ?? .off) }
    public var effectiveTiffCompression: TiffCompression { outputFormat == .tiff ? (tiffCompression ?? .deflate) : .deflate }
    public var effectiveExportColorSpace: ExportColorSpace { outputFormat.supportsExportColorSpace ? (exportColorSpace ?? .sRGB) : .sRGB }
    public var effectiveJpegQuality: Int { outputFormat.supportsJpegQuality ? ExportJPEGQuality.normalized(jpegQuality) : ExportJPEGQuality.defaultQuality }
    public var effectiveIncludeLocation: Bool { outputFormat != .renderedDNG && (includeLocation ?? false) }
    public var effectiveIncludeSerialNumbers: Bool { outputFormat != .renderedDNG && (includeSerialNumbers ?? false) }

    public init(id: UUID = UUID(), source: BatchSourceSnapshot, targets: [BatchTarget], outputFormat: ExportFormat = .jpeg,
                longEdge: Int? = nil, outputSharpening: OutputSharpening? = nil, tiffCompression: TiffCompression? = nil,
                exportColorSpace: ExportColorSpace? = nil, jpegQuality: Int? = nil,
                includeLocation: Bool? = nil, includeSerialNumbers: Bool? = nil,
                status: BatchJobStatus = .draft, createdAt: Date = Date()) {
        self.id = id; self.source = source; self.targets = OutputNameAllocator.assignUniqueNames(targets, suffix: outputFormat.suffix)
        self.status = status; self.outputFormat = outputFormat; self.longEdge = ExportSize.normalized(longEdge)
        self.outputSharpening = outputSharpening; self.tiffCompression = tiffCompression; self.exportColorSpace = exportColorSpace
        self.jpegQuality = jpegQuality
        self.includeLocation = includeLocation; self.includeSerialNumbers = includeSerialNumbers
        self.createdAt = createdAt; self.updatedAt = createdAt; self.globalError = nil
    }
    enum CodingKeys: String, CodingKey {
        case version, id, source, targets, status, outputFormat, longEdge, createdAt, updatedAt, globalError
        case outputSharpening = "output_sharpening", settingsMode = "settings_mode"
        case tiffCompression = "tiff_compression", exportColorSpace = "color_space", jpegQuality = "jpeg_quality"
        case includeLocation = "include_location", includeSerialNumbers = "include_serial_numbers"
    }
    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        version = try c.decodeIfPresent(Int.self, forKey: .version) ?? 1; settingsMode = try c.decodeIfPresent(BatchSettingsMode.self, forKey: .settingsMode) ?? .uniformFrozen
        id = try c.decode(UUID.self, forKey: .id); source = try c.decode(BatchSourceSnapshot.self, forKey: .source)
        targets = try c.decode([BatchTarget].self, forKey: .targets); status = try c.decode(BatchJobStatus.self, forKey: .status)
        outputFormat = try c.decodeIfPresent(ExportFormat.self, forKey: .outputFormat) ?? .jpeg; longEdge = try c.decodeIfPresent(Int.self, forKey: .longEdge)
        outputSharpening = try c.decodeIfPresent(OutputSharpening.self, forKey: .outputSharpening)
        tiffCompression = try c.decodeIfPresent(TiffCompression.self, forKey: .tiffCompression)
        exportColorSpace = try c.decodeIfPresent(ExportColorSpace.self, forKey: .exportColorSpace)
        jpegQuality = try c.decodeIfPresent(Int.self, forKey: .jpegQuality)
        includeLocation = try c.decodeIfPresent(Bool.self, forKey: .includeLocation)
        includeSerialNumbers = try c.decodeIfPresent(Bool.self, forKey: .includeSerialNumbers)
        createdAt = try c.decode(Date.self, forKey: .createdAt); updatedAt = try c.decode(Date.self, forKey: .updatedAt)
        globalError = try c.decodeIfPresent(String.self, forKey: .globalError); try validate()
    }
    public func validate() throws {
        guard (1...BatchExportCore.maxSupportedJobVersion).contains(version),
              ExportJPEGQuality.isValid(jpegQuality) else { throw CocoaError(.fileReadCorruptFile) }
        guard settingsMode == .perTargetFrozen else { guard version == 1, targets.allSatisfy({ $0.frozen == nil }) else { throw CocoaError(.fileReadCorruptFile) }; return }
        guard version == 2, !targets.isEmpty, Set(targets.map(\.id)).count == targets.count else { throw CocoaError(.fileReadCorruptFile) }
        for (index, target) in targets.enumerated() {
            guard let frozen = target.frozen, frozen.ordinal == index, frozen.outputFormat == outputFormat,
                  frozen.longEdge == longEdge, frozen.effectiveOutputSharpening == effectiveOutputSharpening,
                  frozen.effectiveTiffCompression == effectiveTiffCompression,
                  frozen.effectiveExportColorSpace == effectiveExportColorSpace,
                  frozen.effectiveJpegQuality == effectiveJpegQuality,
                  frozen.effectiveIncludeLocation == effectiveIncludeLocation,
                  frozen.effectiveIncludeSerialNumbers == effectiveIncludeSerialNumbers else { throw CocoaError(.fileReadCorruptFile) }
            try frozen.validate()
        }
    }
    public typealias X3fModeResolver = (PhotoIdentity, URL) throws -> X3fMode
    public static func x3fModeResolver(store: EditPersistence? = nil, x3fDefaultMode: @escaping (URL) throws -> X3fMode = Self.defaultX3fMode(for:)) -> X3fModeResolver {
        { id, url in try (try store ?? EditPersistence.appStore()).readState(for: id, isX3f: BatchExportEnvironment.isX3fInput(url)).state?.settings.x3fMode ?? x3fDefaultMode(url) }
    }
    public static func resolveX3fMode(identity: PhotoIdentity, url: URL) throws -> X3fMode { try x3fModeResolver()(identity, url) }
    public static func defaultX3fMode(for url: URL) throws -> X3fMode { try BatchExportEnvironment.defaultX3fMode(url) }
    private func requireFrozen(for target: BatchTarget) throws -> BatchFrozenSettings {
        guard let f = target.frozen else { throw CocoaError(.fileReadCorruptFile) }; return f
    }
    public func settings(for target: BatchTarget, resolveX3fMode: X3fModeResolver = Self.resolveX3fMode) throws -> Adjustments {
        settingsMode == .perTargetFrozen ? try requireFrozen(for: target).settings : try source.settings(for: target, resolveX3fMode: resolveX3fMode)
    }
    public func look(for target: BatchTarget) throws -> URL? { settingsMode == .perTargetFrozen ? try requireFrozen(for: target).lookURL : source.lookURL }
    public func longEdge(for target: BatchTarget) throws -> Int? { settingsMode == .perTargetFrozen ? try requireFrozen(for: target).longEdge : longEdge }
    public func recovered(assetExists: (String) -> Bool? = { _ in nil }, fileExists: (URL) -> Bool = { FileManager.default.fileExists(atPath: $0.path) }) -> BatchExportJob {
        var copy = self
        func existingDNGOutput(for t: BatchTarget) -> URL? {
            let cur = BatchFileOutputStore.destination(jobID: id, outputName: t.outputName)
            if fileExists(cur) { return cur }; if let o = t.outputFileURL, fileExists(o) { return o }
            if let a = t.outputAssetIdentifier, a.hasPrefix("file:") { let u = URL(fileURLWithPath: String(a.dropFirst(5))); if fileExists(u) { return u } }
            return nil
        }
        for i in copy.targets.indices {
            switch copy.targets[i].status {
            case .processing: copy.targets[i].status = .pending
            case .succeeded where outputFormat == .renderedDNG:
                if let out = existingDNGOutput(for: copy.targets[i]) { copy.targets[i].outputFileURL = out; copy.targets[i].outputAssetIdentifier = nil; copy.targets[i].errorMessage = nil }
                else { copy.targets[i].outputFileURL = nil; copy.targets[i].outputAssetIdentifier = nil; copy.targets[i].status = .pending; copy.targets[i].errorMessage = nil }
            case .publishing, .needsConfirmation:
                if outputFormat == .renderedDNG {
                    if let out = existingDNGOutput(for: copy.targets[i]) { copy.targets[i].outputFileURL = out; copy.targets[i].outputAssetIdentifier = nil; copy.targets[i].status = .succeeded }
                    else { copy.targets[i].outputFileURL = nil; copy.targets[i].outputAssetIdentifier = nil; copy.targets[i].status = .pending }
                    if copy.globalError == copy.targets[i].errorMessage { copy.globalError = nil }; copy.targets[i].errorMessage = nil
                } else if let a = copy.targets[i].outputAssetIdentifier, let ok = assetExists(a) {
                    copy.targets[i].status = ok ? .succeeded : .pending; if !ok { copy.targets[i].outputAssetIdentifier = nil }; copy.targets[i].errorMessage = nil
                } else {
                    copy.targets[i].status = .needsConfirmation; copy.targets[i].errorMessage = L10n.text("保存时发生中断，请先核对照片图库，避免重复生成。")
                }
            default: break
            }
        }
        if status == .running || copy.targets.contains(where: { $0.status == .needsConfirmation }) { copy.status = .interrupted }
        if outputFormat == .renderedDNG && copy.status == .completed && copy.targets.contains(where: { $0.status != .succeeded }) { copy.status = .interrupted }
        if !copy.targets.isEmpty && copy.targets.allSatisfy({ $0.status == .succeeded }) { copy.status = .completed }
        return copy
    }
}

public final class BatchJournalStore {
    public let directory: URL
    public private(set) var lastQuarantinedURL: URL?
    public private(set) var diskReloads = 0
    private struct FileFingerprint: Equatable { let dev, ino, size, mt, mns, ct, cns: Int }
    private var writtenFingerprints: [UUID: FileFingerprint] = [:]

    public init(directory: URL) throws {
        self.directory = directory; try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    }
    public static func appStore() throws -> BatchJournalStore { try BatchJournalStore(directory: BatchExportCore.appSupportSubdirectory("RawLab/BatchJobs")) }
    private static func fingerprint(at url: URL) -> FileFingerprint? {
        var info = stat(); guard stat(url.path, &info) == 0 else { return nil }
        return FileFingerprint(dev: Int(info.st_dev), ino: Int(info.st_ino), size: Int(info.st_size),
                               mt: Int(info.st_mtimespec.tv_sec), mns: Int(info.st_mtimespec.tv_nsec), ct: Int(info.st_ctimespec.tv_sec), cns: Int(info.st_ctimespec.tv_nsec))
    }
    public func save(_ job: BatchExportJob) throws {
        try job.validate()
        let dest = directory.appendingPathComponent("\(job.id.uuidString).json")
        if writtenFingerprints[job.id] == nil || writtenFingerprints[job.id] != Self.fingerprint(at: dest) {
            diskReloads += 1; _ = try load(id: job.id)
        }
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        try encoder.encode(job).write(to: dest, options: .atomic)
        writtenFingerprints[job.id] = Self.fingerprint(at: dest)
    }
    public func load(id: UUID) throws -> BatchExportJob? {
        let file = directory.appendingPathComponent("\(id.uuidString).json")
        guard FileManager.default.fileExists(atPath: file.path) else { return nil }
        let data = try Data(contentsOf: file)
        do { return relocateOwnedFiles(try JSONDecoder().decode(BatchExportJob.self, from: data)) }
        catch {
            if BatchExportCore.isUnsupportedFutureJournal(data, maxJobVersion: BatchExportCore.maxSupportedJobVersion) { throw error }
            try quarantineCorruptJob(at: file, error: error); return nil
        }
    }
    public func pendingJobs() throws -> [BatchExportJob] {
        let urls = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil).filter { $0.pathExtension == "json" }
        return try urls.compactMap { url -> BatchExportJob? in
            let data = try Data(contentsOf: url); let original: BatchExportJob
            do { original = try JSONDecoder().decode(BatchExportJob.self, from: data) }
            catch {
                if BatchExportCore.isUnsupportedFutureJournal(data, maxJobVersion: BatchExportCore.maxSupportedJobVersion) { throw error }
                try quarantineCorruptJob(at: url, error: error); return nil
            }
            let recovered = relocateOwnedFiles(original).recovered()
            if recovered.status == .completed && recovered.outputFormat != .renderedDNG { try discard(id: recovered.id); return nil }
            if recovered != original { try save(recovered) }
            return recovered
        }.sorted { $0.updatedAt > $1.updatedAt }
    }
    @discardableResult public func quarantineCorruptJob(at url: URL, error: Error? = nil, now: Date = Date()) throws -> URL {
        let q = try BatchExportCore.quarantineCorruptFile(at: url, in: url.deletingLastPathComponent(), now: now)
        NSLog("Quarantined corrupt batch job from %@ to %@ (%@)", url.lastPathComponent, q.lastPathComponent, error.map { String(describing: $0) } ?? "corrupt entry")
        lastQuarantinedURL = q; return q
    }
    private func relocateOwnedFiles(_ original: BatchExportJob) -> BatchExportJob {
        let root = directory.appendingPathComponent(original.id.uuidString, isDirectory: true)
        func rel(_ url: URL) -> URL {
            let p = url.deletingLastPathComponent()
            if p.lastPathComponent == "inputs" && p.deletingLastPathComponent().lastPathComponent == original.id.uuidString {
                return root.appendingPathComponent("inputs", isDirectory: true).appendingPathComponent(url.lastPathComponent)
            }
            return p.lastPathComponent == original.id.uuidString ? root.appendingPathComponent(url.lastPathComponent) : url
        }
        var job = original
        job.source.sourceFile = job.source.sourceFile.withReadAccess { .externallyManaged(rel($0)) }
        job.source.lookURL = job.source.lookURL.map(rel)
        for i in job.targets.indices {
            job.targets[i].sourceURL = rel(job.targets[i].sourceURL)
            let look = job.targets[i].frozen?.lookURL.map(rel); job.targets[i].frozen?.lookURL = look
        }
        return job
    }
    public func removeOrphanedJobDirectories() {
        let entries = (try? FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: [.isDirectoryKey])) ?? []
        for entry in entries where UUID(uuidString: entry.lastPathComponent) != nil {
            guard (try? entry.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true else { continue }
            if !FileManager.default.fileExists(atPath: directory.appendingPathComponent("\(entry.lastPathComponent).json").path) { try? FileManager.default.removeItem(at: entry) }
        }
    }
    public func discard(id: UUID) throws {
        let rec = directory.appendingPathComponent("\(id.uuidString).json"), dir = directory.appendingPathComponent(id.uuidString, isDirectory: true)
        if FileManager.default.fileExists(atPath: dir.path) { try FileManager.default.removeItem(at: dir) }
        if FileManager.default.fileExists(atPath: rec.path) { try FileManager.default.removeItem(at: rec) }
        writtenFingerprints[id] = nil
    }
}

public enum BatchInputStore {
    public static func directory(for jobID: UUID, root: URL? = nil) throws -> URL {
        let base = root ?? BatchExportCore.appSupportSubdirectory("RawLab/BatchJobs")
        let dir = base.appendingPathComponent(jobID.uuidString, isDirectory: true).appendingPathComponent("inputs", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true); return dir
    }
    public static func copy(_ sourceURL: URL, identity: PhotoIdentity, jobID: UUID, root: URL? = nil, displayName: String? = nil) throws -> URL {
        let dir = try directory(for: jobID, root: root), dExt = displayName.map { ($0 as NSString).pathExtension } ?? ""
        let ext = !sourceURL.pathExtension.isEmpty ? sourceURL.pathExtension : (!dExt.isEmpty ? dExt : "raw")
        let dest = dir.appendingPathComponent(SHA256.hash(data: Data(identity.key.utf8)).map { String(format: "%02x", $0) }.joined() + "." + ext)
        if FileManager.default.fileExists(atPath: dest.path) { return dest }
        let acc = sourceURL.startAccessingSecurityScopedResource(); defer { if acc { sourceURL.stopAccessingSecurityScopedResource() } }
        let tmp = dir.appendingPathComponent(".copy-\(UUID().uuidString)"); defer { try? FileManager.default.removeItem(at: tmp) }
        try FileManager.default.copyItem(at: sourceURL, to: tmp); try FileManager.default.moveItem(at: tmp, to: dest); return dest
    }
    public static func prepare(_ job: inout BatchExportJob, look: URL?, root: URL? = nil) throws {
        job.source.sourceFile = try job.source.sourceFile.withReadAccess { .externallyManaged(try copy($0, identity: job.source.identity, jobID: job.id, root: root, displayName: job.source.displayName)) }
        if job.source.settings.requiresLUTFile {
            guard let look, FileManager.default.isReadableFile(atPath: look.path) else { throw BatchExportError.global(L10n.text("所选外观不可用，请重新选择外观。")) }
            let dest = try directory(for: job.id, root: root).deletingLastPathComponent().appendingPathComponent("look.\(look.pathExtension)")
            if look != dest && !FileManager.default.fileExists(atPath: dest.path) { try FileManager.default.copyItem(at: look, to: dest) }
            job.source.lookURL = dest
        }
    }
}

public enum BatchFileOutputStore {
    public static func root() -> URL {
        (FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first ?? FileManager.default.temporaryDirectory).appendingPathComponent("Exports", isDirectory: true)
    }
    public static func directory(for jobID: UUID) throws -> URL { try BatchExportCore.jobDirectory(root: root(), jobID: jobID) }
    public static func destination(jobID: UUID, outputName: String) -> URL { root().appendingPathComponent(jobID.uuidString, isDirectory: true).appendingPathComponent(outputName) }
    public static func temporaryURL(for jobID: UUID, outputName: String) -> URL { root().appendingPathComponent(jobID.uuidString, isDirectory: true).appendingPathComponent(".rawlab-\(UUID().uuidString)-\(outputName)") }
}

public enum BatchFileWriter {
    public static func write(file: URL, outputName: String, jobID: UUID, checkpoint: @escaping (String) throws -> Void) throws {
        guard FileManager.default.fileExists(atPath: file.path) else { throw BatchExportError.target(L10n.text("渲染型 DNG 未生成。")) }
        let dest = try BatchFileOutputStore.directory(for: jobID).appendingPathComponent(outputName)
        do {
            if FileManager.default.fileExists(atPath: dest.path) { _ = try FileManager.default.replaceItemAt(dest, withItemAt: file, backupItemName: nil, options: .usingNewMetadataOnly) }
            else { try FileManager.default.moveItem(at: file, to: dest) }
        } catch { throw BatchExportError.global(error.localizedDescription, underlying: error) }
        do { try checkpoint("file:\(dest.path)") }
        catch { throw BatchExportError.uncertain(L10n.text("DNG 已生成，但任务记录未更新，请先核对保存结果。"), underlying: error) }
    }
}

public enum OutputNameAllocator {
    public static func baseName(for displayName: String, suffix: String = "jpg") -> String {
        let base = URL(fileURLWithPath: displayName).deletingPathExtension().lastPathComponent
        return (base.isEmpty ? "RawLab" : base) + "." + suffix
    }
    public static func assignUniqueNames(_ targets: [BatchTarget], suffix: String = "jpg") -> [BatchTarget] {
        var used = Set<String>()
        return targets.map { target in
            let orig = URL(fileURLWithPath: target.outputName).deletingPathExtension().lastPathComponent
            let base = orig.isEmpty ? URL(fileURLWithPath: target.displayName).deletingPathExtension().lastPathComponent : orig
            let prefix = base.isEmpty ? "RawLab" : base; var candidate = prefix + "." + suffix, number = 2
            while used.contains(candidate.lowercased()) { candidate = "\(prefix)-\(number).\(suffix)"; number += 1 }
            used.insert(candidate.lowercased()); var u = target; u.outputName = candidate; return u
        }
    }
}

public struct BatchPipelineBudget: Sendable, Equatable {
    public static var recommendedConcurrencyProvider: (@Sendable (_ stageKind: UInt32) -> Int)?

    public let stage1Concurrency: Int
    public let stage2Concurrency: Int
    public let stage3Concurrency: Int
    public let maxInFlight: Int

    public init(
        stage1Concurrency: Int = 2,
        stage2Concurrency: Int = 1,
        stage3Concurrency: Int = 1,
        maxInFlight: Int = 4
    ) {
        self.stage1Concurrency = max(1, stage1Concurrency)
        self.stage2Concurrency = max(1, stage2Concurrency)
        self.stage3Concurrency = max(1, stage3Concurrency)
        self.maxInFlight = max(1, maxInFlight)
    }

    public static func fromCoreExecutor() -> BatchPipelineBudget {
        if let provider = recommendedConcurrencyProvider {
            let all = max(1, provider(0))
            let decode = max(1, min(4, provider(1)))
            let develop = max(1, provider(2))
            let encode = max(1, min(2, provider(3)))
            let inFlight = max(2, min(4, all))
            return BatchPipelineBudget(
                stage1Concurrency: decode,
                stage2Concurrency: develop,
                stage3Concurrency: min(1, encode),
                maxInFlight: inFlight
            )
        }
        return BatchPipelineBudget(stage1Concurrency: 2, stage2Concurrency: 1, stage3Concurrency: 1, maxInFlight: 4)
    }

    /// 按 Mac 准入预算（物理内存一半 × 0.65，与 #933 决策 7 一致）和单张最大像素数收紧批量导出引擎池大小。
    /// 实测 M3 Max 峰值（含 32 MiB 固定分带上限）：宿主内存约 42 B/px；
    /// 整幅常驻（RGB ≤ 1 GiB，即 ≤ ~89.5 MP）额外占约 48 B/px（共 90 B/px）；
    /// 分带路径（RGB > 1 GiB）最多 6 × 32 MiB = 192 MiB。像素数未知时保守退回 1。
    public static func recommendedMacPoolSize(
        eligibleCount: Int,
        coreStage1Concurrency: Int,
        maxPixelCount: UInt64?,
        physicalMemoryBytes: UInt64
    ) -> Int {
        guard eligibleCount > 1 else { return max(0, eligibleCount) }
        let corePoolCap = max(1, min(coreStage1Concurrency, 2)) + 1
        guard let pixels = maxPixelCount, pixels > 0, physicalMemoryBytes > 0 else { return 1 }

        let processBudgetBytes = UInt64(Double(physicalMemoryBytes / 2) * 0.65)
        let hostBytesPerPixel: UInt64 = 42
        let residentMetalBytesPerPixel: UInt64 = 48
        let rgbBytesPerPixel: UInt64 = 12
        let desktopResidentLimitBytes: UInt64 = 1024 * 1024 * 1024
        let desktopBandPoolBytes: UInt64 = 6 * 32 * 1024 * 1024

        let (rgbBytes, rgbOverflow) = pixels.multipliedReportingOverflow(by: rgbBytesPerPixel)
        let isResident = !rgbOverflow && rgbBytes <= desktopResidentLimitBytes
        let perEngineBytes: UInt64
        if isResident {
            let (bytes, overflow) = pixels.multipliedReportingOverflow(by: hostBytesPerPixel + residentMetalBytesPerPixel)
            perEngineBytes = overflow ? UInt64.max : max(1, bytes)
        } else {
            let (hostBytes, hostOverflow) = pixels.multipliedReportingOverflow(by: hostBytesPerPixel)
            let (totalBytes, totalOverflow) = hostBytes.addingReportingOverflow(desktopBandPoolBytes)
            perEngineBytes = (hostOverflow || totalOverflow) ? UInt64.max : max(1, totalBytes)
        }
        let memoryPoolCap = max(1, Int(min(processBudgetBytes / perEngineBytes, UInt64(Int.max))))
        return max(1, min(eligibleCount, corePoolCap, memoryPoolCap))
    }
}

public struct BatchExportRunner {
    public typealias Cancellation = () -> Bool
    public static func run<Payload>(job: BatchExportJob, journalStore: BatchJournalStore?,
                                    budget: BatchPipelineBudget? = nil,
                                    prepare: ((_ target: BatchTarget, _ settings: Adjustments) throws -> Void)? = nil,
                                    render: @escaping (_ target: BatchTarget, _ settings: Adjustments) throws -> Payload,
                                    write: @escaping (_ payload: Payload, _ outputName: String, _ target: BatchTarget, _ checkpoint: @escaping (String) throws -> Void) throws -> Void,
                                    cleanup: @escaping (_ payload: Payload) -> Void = { _ in }, shouldCancel: @escaping Cancellation = { false },
                                    didUpdate: @escaping (BatchExportJob) -> Void = { _ in }, onlyIDs: Set<String>? = nil,
                                    didFail: (_ error: Error, _ stage: String) -> Void = { _, _ in },
                                    resolveX3fMode: @escaping BatchExportJob.X3fModeResolver = BatchExportJob.resolveX3fMode) throws -> BatchExportJob {
        var job = job; try job.validate(); job.status = .running; job.globalError = nil; try journalStore?.save(job); didUpdate(job)
        let eligibleIndices = job.targets.indices.filter {
            [.pending, .failed, .cancelled].contains(job.targets[$0].status) && (onlyIDs == nil || onlyIDs!.contains(job.targets[$0].id))
        }
        guard !eligibleIndices.isEmpty else {
            if job.status != .cancelled && job.status != .failed {
                job.status = job.targets.contains { [.pending, .cancelled, .needsConfirmation].contains($0.status) } ? .interrupted : (job.targets.contains { $0.status == .failed } ? .partialFailure : .completed)
            }
            job.updatedAt = Date(); try journalStore?.save(job); didUpdate(job); return job
        }

        let resolvedBudget = budget ?? BatchPipelineBudget.fromCoreExecutor()
        let inFlightLimit = max(1, min(eligibleIndices.count, resolvedBudget.maxInFlight))
        let inFlightSem = DispatchSemaphore(value: inFlightLimit)
        let stage1Sem = DispatchSemaphore(value: resolvedBudget.stage1Concurrency)
        let stage2Sem = DispatchSemaphore(value: resolvedBudget.stage2Concurrency)
        let stage3Sem = DispatchSemaphore(value: resolvedBudget.stage3Concurrency)
        let stage1Queue = DispatchQueue(label: "com.rawlab.batch.ios.stage1", qos: .userInitiated, attributes: .concurrent)
        let stage2Queue = DispatchQueue(label: "com.rawlab.batch.ios.stage2", qos: .userInitiated, attributes: .concurrent)
        let stage3Queue = DispatchQueue(label: "com.rawlab.batch.ios.stage3", qos: .userInitiated, attributes: .concurrent)
        let stage1OrderGates = (0..<eligibleIndices.count).map { _ in DispatchSemaphore(value: 0) }
        stage1OrderGates[0].signal()
        let group = DispatchGroup()
        let stateLock = NSLock()

        var stopScheduling = false
        var terminalStatus: BatchJobStatus? = nil
        var journalSaveError: Error? = nil

        func saveLocked() throws {
            do {
                try journalStore?.save(job)
            } catch {
                if journalSaveError == nil { journalSaveError = error }
                throw error
            }
        }

        withoutActuallyEscaping(prepare ?? { _, _ in }) { escapingPrepare in
            withoutActuallyEscaping(didFail) { escapingDidFail in
            let handleErrorLocked: (Int, Error, String) -> Void = { idx, error, stage in
                if error is CancellationError {
                    let pub = job.targets[idx].outputAssetIdentifier != nil || job.targets[idx].outputFileURL != nil
                    job.targets[idx].status = pub ? .needsConfirmation : .cancelled
                    stopScheduling = true
                    if pub { terminalStatus = .interrupted }
                    else if terminalStatus == nil { terminalStatus = .cancelled }
                    return
                }
                escapingDidFail(error, stage)
                if let batchError = error as? BatchExportError {
                    switch batchError {
                    case .uncertain(let m, _):
                        job.targets[idx].status = .needsConfirmation
                        job.targets[idx].errorMessage = m
                        job.globalError = m
                        stopScheduling = true
                        terminalStatus = .interrupted
                    case .target(let m):
                        job.targets[idx].status = .failed
                        job.targets[idx].errorMessage = m
                    case .global(let m, _):
                        job.targets[idx].status = .failed
                        job.targets[idx].errorMessage = m
                        job.globalError = m
                        stopScheduling = true
                        terminalStatus = .failed
                    }
                } else {
                    job.targets[idx].status = .failed
                    job.targets[idx].errorMessage = error.localizedDescription
                }
            }

            var dispatchedPos = 0
            for pos in eligibleIndices.indices {
                let idx = eligibleIndices[pos]
                let cancelledNow = stateLock.withLock { () -> Bool in
                    if stopScheduling { return true }
                    if shouldCancel() {
                        stopScheduling = true
                        terminalStatus = .cancelled
                        markRemainingCancelled(&job, eligibleIndices: eligibleIndices, fromPosition: pos)
                        return true
                    }
                    return false
                }
                if cancelledNow { break }

                inFlightSem.wait()
                let abortedAfterWait = stateLock.withLock { () -> Bool in
                    if stopScheduling { return true }
                    if shouldCancel() {
                        stopScheduling = true
                        terminalStatus = .cancelled
                        markRemainingCancelled(&job, eligibleIndices: eligibleIndices, fromPosition: pos)
                        return true
                    }
                    return false
                }
                if abortedAfterWait {
                    inFlightSem.signal()
                    break
                }

                dispatchedPos = pos + 1
                group.enter()
                stage1Queue.async {
                    stage1Sem.wait()
                    let shouldAbortStage1 = stateLock.withLock { () -> Bool in
                        if stopScheduling {
                            if terminalStatus == .cancelled && [.pending, .processing].contains(job.targets[idx].status) {
                                job.targets[idx].status = .cancelled
                            }
                            return true
                        }
                        if shouldCancel() {
                            stopScheduling = true
                            terminalStatus = .cancelled
                            job.targets[idx].status = .cancelled
                            return true
                        }
                        job.targets[idx].status = .processing
                        job.targets[idx].errorMessage = nil
                        job.targets[idx].outputAssetIdentifier = nil
                        job.targets[idx].outputFileURL = nil
                        didUpdate(job)
                        return false
                    }
                    if shouldAbortStage1 {
                        stage1Sem.signal()
                        stage1OrderGates[pos].wait()
                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                        inFlightSem.signal()
                        group.leave()
                        return
                    }

                    let snapshot = stateLock.withLock { (job.targets[idx], job.settingsMode, job) }
                    let target = snapshot.0
                    let settingsMode = snapshot.1
                    let jobCopy = snapshot.2

                    let resolvedSettings: Adjustments
                    do {
                        if settingsMode == .perTargetFrozen {
                            try target.frozen!.verifyFiles(input: target.sourceURL)
                        }
                        resolvedSettings = try jobCopy.settings(for: target, resolveX3fMode: resolveX3fMode)
                        try escapingPrepare(target, resolvedSettings)
                    } catch {
                        stateLock.withLock {
                            handleErrorLocked(idx, error, "render")
                            job.updatedAt = Date()
                            try? saveLocked()
                            didUpdate(job)
                        }
                        stage1Sem.signal()
                        stage1OrderGates[pos].wait()
                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                        inFlightSem.signal()
                        group.leave()
                        return
                    }
                    stage1Sem.signal()
                    stage1OrderGates[pos].wait()

                    stage2Queue.async {
                        stage2Sem.wait()
                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                        let shouldAbortStage2 = stateLock.withLock { () -> Bool in
                            if stopScheduling {
                                if terminalStatus == .cancelled && [.pending, .processing].contains(job.targets[idx].status) {
                                    job.targets[idx].status = .cancelled
                                } else if job.targets[idx].status == .processing {
                                    job.targets[idx].status = .pending
                                }
                                return true
                            }
                            if shouldCancel() {
                                stopScheduling = true
                                terminalStatus = .cancelled
                                job.targets[idx].status = .cancelled
                                return true
                            }
                            return false
                        }
                        if shouldAbortStage2 {
                            stage2Sem.signal()
                            inFlightSem.signal()
                            group.leave()
                            return
                        }

                        let payload: Payload
                        do {
                            payload = try render(target, resolvedSettings)
                            if shouldCancel() {
                                cleanup(payload)
                                throw CancellationError()
                            }
                        } catch {
                            stateLock.withLock {
                                handleErrorLocked(idx, error, "render")
                                job.updatedAt = Date()
                                try? saveLocked()
                                didUpdate(job)
                            }
                            stage2Sem.signal()
                            inFlightSem.signal()
                            group.leave()
                            return
                        }
                        stage2Sem.signal()

                        stage3Queue.async {
                            stage3Sem.wait()
                            defer {
                                cleanup(payload)
                                stage3Sem.signal()
                                inFlightSem.signal()
                                group.leave()
                            }
                            let readyToPublish = stateLock.withLock { () -> Bool in
                                if stopScheduling {
                                    if terminalStatus == .cancelled && [.pending, .processing].contains(job.targets[idx].status) {
                                        job.targets[idx].status = .cancelled
                                    } else if job.targets[idx].status == .processing {
                                        job.targets[idx].status = .pending
                                    }
                                    return false
                                }
                                if shouldCancel() {
                                    stopScheduling = true
                                    terminalStatus = .cancelled
                                    job.targets[idx].status = .cancelled
                                    return false
                                }
                                job.targets[idx].status = .publishing
                                do {
                                    try saveLocked()
                                } catch {
                                    handleErrorLocked(idx, error, "publish")
                                    return false
                                }
                                didUpdate(job)
                                return true
                            }
                            guard readyToPublish else { return }

                            if shouldCancel() {
                                stateLock.withLock {
                                    handleErrorLocked(idx, CancellationError(), "publish")
                                    job.updatedAt = Date()
                                    try? saveLocked()
                                    didUpdate(job)
                                }
                                return
                            }

                            do {
                                let outputName = stateLock.withLock { job.targets[idx].outputName }
                                try write(payload, outputName, target) { id in
                                    try stateLock.withLock {
                                        if id.hasPrefix("file:") {
                                            job.targets[idx].outputFileURL = URL(fileURLWithPath: String(id.dropFirst(5)))
                                            job.targets[idx].outputAssetIdentifier = nil
                                        } else {
                                            job.targets[idx].outputAssetIdentifier = id
                                            job.targets[idx].outputFileURL = nil
                                        }
                                        // Checkpoint errors are handled by the caller/writer (e.g. BatchFileWriter -> .uncertain).
                                        try journalStore?.save(job)
                                        didUpdate(job)
                                    }
                                }
                                stateLock.withLock {
                                    job.targets[idx].status = .succeeded
                                    job.updatedAt = Date()
                                    try? saveLocked()
                                    didUpdate(job)
                                }
                            } catch {
                                stateLock.withLock {
                                    handleErrorLocked(idx, error, "publish")
                                    job.updatedAt = Date()
                                    try? saveLocked()
                                    didUpdate(job)
                                }
                            }
                        }
                    }
                }
            }
            if dispatchedPos < stage1OrderGates.count {
                for remaining in dispatchedPos..<stage1OrderGates.count {
                    stage1OrderGates[remaining].signal()
                }
            }
            group.wait()
            stage1Queue.sync(flags: .barrier) {}
            stage2Queue.sync(flags: .barrier) {}
            stage3Queue.sync(flags: .barrier) {}
        }
        }

        if let journalSaveError { throw journalSaveError }

        if let terminalStatus {
            if terminalStatus == .cancelled {
                for r in eligibleIndices where [.pending, .processing].contains(job.targets[r].status) {
                    job.targets[r].status = .cancelled
                }
            }
            job.status = terminalStatus
        } else if job.status != .cancelled && job.status != .failed {
            job.status = job.targets.contains { [.pending, .cancelled, .needsConfirmation].contains($0.status) } ? .interrupted : (job.targets.contains { $0.status == .failed } ? .partialFailure : .completed)
        }
        job.updatedAt = Date(); try journalStore?.save(job); didUpdate(job); return job
    }
    public static func retryFailed<Payload>(job: BatchExportJob, journalStore: BatchJournalStore?,
                                            render: @escaping (_ target: BatchTarget, _ settings: Adjustments) throws -> Payload,
                                            write: @escaping (_ payload: Payload, _ outputName: String, _ target: BatchTarget, _ checkpoint: @escaping (String) throws -> Void) throws -> Void,
                                            cleanup: @escaping (_ payload: Payload) -> Void = { _ in }, shouldCancel: @escaping Cancellation = { false },
                                            didUpdate: @escaping (BatchExportJob) -> Void = { _ in },
                                            resolveX3fMode: @escaping BatchExportJob.X3fModeResolver = BatchExportJob.resolveX3fMode) throws -> BatchExportJob {
        var retry = job; let failedIDs = Set(job.targets.filter { $0.status == .failed }.map(\.id))
        for i in retry.targets.indices where retry.targets[i].status == .failed { retry.targets[i].status = .pending; retry.targets[i].errorMessage = nil }
        retry.status = .draft
        return try run(job: retry, journalStore: journalStore, render: render, write: write, cleanup: cleanup, shouldCancel: shouldCancel, didUpdate: didUpdate, onlyIDs: failedIDs, resolveX3fMode: resolveX3fMode)
    }
    private static func markRemainingCancelled(_ job: inout BatchExportJob, eligibleIndices: [Int], fromPosition position: Int) {
        for pos in position..<eligibleIndices.count {
            let r = eligibleIndices[pos]
            if [.pending, .processing, .failed, .cancelled].contains(job.targets[r].status) {
                job.targets[r].status = .cancelled
            }
        }
    }
}

public struct MacBatchExportItem: Codable, Identifiable {
    public let id: UUID, input: URL, identity: OriginalFileIdentity
    public var selected = false, status = BatchItemStatus.waiting, output: URL?, completedIdentity: OriginalFileIdentity?
    public var error: String?, validationError: String?, noticeKey: String?, resolvedX3fMode: X3fMode?, frozen: MacBatchFrozenSettings?, resourceIdentifier: String?
    public init(url: URL) throws {
        id = UUID(); input = url.resolvingSymlinksInPath().standardizedFileURL
        identity = try OriginalFileIdentity(input); resourceIdentifier = try Self.resourceKey(input)
    }
    public static func resourceKey(_ url: URL) throws -> String {
        let path = url.resolvingSymlinksInPath().standardizedFileURL.path
        let attrs = try FileManager.default.attributesOfItem(atPath: path)
        guard let dev = attrs[.systemNumber] as? NSNumber, let ino = attrs[.systemFileNumber] as? NSNumber else { return path }
        return "\(dev.uint64Value):\(ino.uint64Value)"
    }
}

public struct MacBatchExportJob: Codable {
    public var version = 1
    public let id: UUID, source: URL, settings: Adjustments, lookName: String
    public var look: URL?, items: [MacBatchExportItem] = [], outputDirectory: URL?, png = false, outputFormat: ExportFormat?, longEdge: Int?, outputSharpening: OutputSharpening?
    public var tiffCompression: TiffCompression?, exportColorSpace: ExportColorSpace?, jpegQuality: Int?
    public var includeLocation: Bool?, includeSerialNumbers: Bool?
    public var started = false, interrupted = false, cancelled = false, failure: String?, settingsMode: BatchSettingsMode?
    public var effectiveOutputSharpening: OutputSharpening { format == .renderedDNG ? .off : (outputSharpening ?? .off) }
    public var effectiveTiffCompression: TiffCompression { format == .tiff ? (tiffCompression ?? .deflate) : .deflate }
    public var effectiveExportColorSpace: ExportColorSpace { format.supportsExportColorSpace ? (exportColorSpace ?? .sRGB) : .sRGB }
    public var effectiveJpegQuality: Int { format.supportsJpegQuality ? ExportJPEGQuality.normalized(jpegQuality) : ExportJPEGQuality.defaultQuality }
    public var effectiveIncludeLocation: Bool { format != .renderedDNG && (includeLocation ?? false) }
    public var effectiveIncludeSerialNumbers: Bool { format != .renderedDNG && (includeSerialNumbers ?? false) }
    public enum CodingKeys: String, CodingKey {
        case version, id, source, settings, look, lookName, items, outputDirectory, png, outputFormat, longEdge, started, interrupted, cancelled, failure
        case outputSharpening = "output_sharpening", settingsMode = "settings_mode"
        case tiffCompression = "tiff_compression", exportColorSpace = "color_space", jpegQuality = "jpeg_quality"
        case includeLocation = "include_location", includeSerialNumbers = "include_serial_numbers"
    }
    public var mode: BatchSettingsMode { settingsMode ?? .uniformFrozen }
    public var selectedCount: Int { items.filter(\.selected).count }
    public var succeededCount: Int { items.filter { $0.selected && $0.status == .succeeded }.count }
    public var failedCount: Int { items.filter { $0.selected && $0.status == .failed }.count }
    public var remainingCount: Int { selectedCount - succeededCount - failedCount }
    public var format: ExportFormat {
        get { outputFormat ?? (png ? .png : .jpeg) }
        set { outputFormat = newValue; png = newValue == .png; version = max(version, 2) }
    }
    public var suffix: String { format.suffix }

    public init(source: URL, settings: Adjustments, look: URL?, lookName: String) {
        self.id = UUID(); self.source = source; self.settings = settings; self.look = look; self.lookName = lookName
    }
    public func validate() throws {
        guard (1...BatchJournalVersionKey.job.maxSupportedVersion).contains(version),
              longEdge.map({ (1...65535).contains($0) }) ?? true,
              ExportJPEGQuality.isValid(jpegQuality) else { throw CocoaError(.fileReadCorruptFile) }
        try MacBatchFrozenSettings.validateSettings(settings)
        guard mode == .perTargetFrozen else { guard version < 3, items.allSatisfy({ $0.frozen == nil }) else { throw CocoaError(.fileReadCorruptFile) }; return }
        guard version == 3, !items.isEmpty, Set(items.map(\.id)).count == items.count,
              Set(items.map { $0.resourceIdentifier ?? $0.identity.path }).count == items.count,
              Set(items.map(\.input)).count == items.count else { throw CocoaError(.fileReadCorruptFile) }
        for (index, item) in items.enumerated() {
            guard let frozen = item.frozen, frozen.ordinal == index,
                  frozen.effectiveTiffCompression == effectiveTiffCompression,
                  frozen.effectiveExportColorSpace == effectiveExportColorSpace,
                  frozen.effectiveJpegQuality == effectiveJpegQuality,
                  frozen.effectiveIncludeLocation == effectiveIncludeLocation,
                  frozen.effectiveIncludeSerialNumbers == effectiveIncludeSerialNumbers else { throw CocoaError(.fileReadCorruptFile) }
            try frozen.validate()
        }
    }
    public typealias X3fModeResolver = (URL) throws -> X3fMode
    public static func x3fModeResolver(store: MacEditPersistence? = nil, directory: URL = MacEditPersistence.defaultDirectory,
                                      defaultMode: @escaping (URL) throws -> X3fMode = { try BatchExportEnvironment.defaultX3fMode($0) }) -> X3fModeResolver {
        { url in let p = try store ?? MacEditPersistence(directory: directory); return try p.state(for: url)?.settings.x3fMode ?? defaultMode(url) }
    }
    public static func resolveX3fMode(for input: URL) throws -> X3fMode { try x3fModeResolver()(input) }
    public func snapshot(for item: MacBatchExportItem, resolveX3fMode: X3fModeResolver = Self.resolveX3fMode(for:)) throws -> MacBatchFrozenSettings {
        if mode == .perTargetFrozen { guard let frozen = item.frozen else { throw CocoaError(.fileReadCorruptFile) }; try frozen.validate(); return frozen }
        return MacBatchFrozenSettings(ordinal: 0, settings: try settings(for: item.input, resolveX3fMode: resolveX3fMode),
                                      look: look, lookSHA256: nil, lookName: lookName, outputFormat: format, longEdge: longEdge, outputSharpening: effectiveOutputSharpening,
                                      tiffCompression: effectiveTiffCompression, exportColorSpace: effectiveExportColorSpace,
                                      jpegQuality: effectiveJpegQuality,
                                      includeLocation: effectiveIncludeLocation ? true : nil,
                                      includeSerialNumbers: effectiveIncludeSerialNumbers ? true : nil)
    }
    public func settings(for input: URL, resolveX3fMode: X3fModeResolver = Self.resolveX3fMode(for:)) throws -> Adjustments {
        if MacBatchExportEnvironment.isRasterInput(input) { return settings.resolvedForRaster }
        var resolved = settings
        if MacBatchExportEnvironment.isRasterInput(source), !MacBatchExportEnvironment.isRasterInput(input) {
            let recipeTint = resolved.masterRecipe != nil ? resolved.tint : nil
            resolved.exposureMode = Adjustments().exposureMode; resolved.resolveWhiteBalance(nil); resolved.resetWhiteBalance()
            if let recipeTint { resolved.tint = recipeTint }; resolved.rawNoiseReduction = 0; resolved.lensCorrection = resolved.lensCorrection?.defringeOnly
        }
        if MacBatchExportEnvironment.isX3fInput(input) { resolved.selectX3fMode(try resolveX3fMode(input)) }
        return resolved
    }
    fileprivate var pendingLookURLs: [URL] {
        (look.map { [$0] } ?? []) + items.filter { [.waiting, .running, .publishing].contains($0.status) }.compactMap { $0.frozen?.look }
    }
}

public final class MacBatchJournal {
    public static var defaultDirectory: URL { BatchExportCore.appSupportSubdirectory("RawLab/Batch") }
    public let directory: URL
    public private(set) var lastQuarantinedURL: URL?
    private var quarantinedError: Error?
    private var url: URL { directory.appendingPathComponent("job.json") }
    private struct FileFingerprint: Equatable { let size: Int; let modified: Date }
    private var writtenFingerprint: FileFingerprint?
    public private(set) var diskReloads = 0

    public init(directory: URL = MacBatchJournal.defaultDirectory) { self.directory = directory }
    public func consumeQuarantinedError() -> Error? { defer { quarantinedError = nil }; return quarantinedError }
    public func save(_ job: MacBatchExportJob) throws {
        quarantinedError = nil; try job.validate()
        let fp = Self.fingerprint(atPath: url.path)
        if writtenFingerprint == nil || writtenFingerprint != fp { diskReloads += 1; _ = try readJob() }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        try JSONEncoder().encode(job).write(to: url, options: .atomic)
        writtenFingerprint = Self.fingerprint(atPath: url.path)
    }
    public func snapshotLook(_ original: URL?, jobID: UUID, contentIdentifier: String?) throws -> URL? {
        guard let original else { return nil }
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let copy = directory.appendingPathComponent("\(jobID.uuidString)-\(contentIdentifier ?? UUID().uuidString).\(original.pathExtension)")
        if !FileManager.default.fileExists(atPath: copy.path) { try FileManager.default.copyItem(at: original, to: copy) }
        return copy
    }
    private func readJob() throws -> MacBatchExportJob? {
        quarantinedError = nil
        guard try BatchExportCore.itemType(atPath: directory.path) == .typeDirectory else {
            if (try? BatchExportCore.itemType(atPath: directory.path)) == nil { return nil }; throw CocoaError(.fileReadCorruptFile)
        }
        switch try BatchExportCore.itemType(atPath: url.path) { case nil: return nil; case .typeRegular?: break; default: throw CocoaError(.fileReadCorruptFile) }
        let data = try Data(contentsOf: url)
        do { let job = try JSONDecoder().decode(MacBatchExportJob.self, from: data); try job.validate(); return job }
        catch {
            if BatchExportCore.isUnsupportedFutureJournal(data) { throw error }
            lastQuarantinedURL = try BatchExportCore.quarantineCorruptFile(at: url, in: directory)
            quarantinedError = error; return nil
        }
    }
    private static func fingerprint(atPath path: String) -> FileFingerprint? {
        guard let v = try? FileManager.default.attributesOfItem(atPath: path), let s = v[.size] as? Int, let m = v[.modificationDate] as? Date else { return nil }
        return FileFingerprint(size: s, modified: m)
    }
    public func load() throws -> MacBatchExportJob? {
        quarantinedError = nil; guard var job = try readJob() else { return nil }
        for i in job.items.indices where [.running, .publishing].contains(job.items[i].status) {
            let item = job.items[i]
            if item.status == .publishing, let output = item.output, let expected = item.completedIdentity,
               let actual = try? OriginalFileIdentity(output), expected.matchesContent(actual) { job.items[i].status = .succeeded }
            else { job.items[i].status = .waiting; job.items[i].error = nil }
            job.interrupted = true; cleanup(job, item: item)
        }
        if job.started && job.remainingCount > 0 { job.interrupted = true }
        return job
    }
    public func discard(_ job: MacBatchExportJob) throws {
        quarantinedError = nil
        if try readJob() != nil { try FileManager.default.removeItem(at: url) }
        releaseResources(job)
    }
    public func releaseResources(_ job: MacBatchExportJob) {
        for item in job.items { cleanup(job, item: item) }
        let owned = { (stem: String, id: UUID) in stem == id.uuidString || stem.hasPrefix("\(job.id.uuidString)-") }
        let pairs: [(URL, UUID)] = (job.look.map { [($0, job.id)] } ?? []) + job.items.compactMap { i in i.frozen?.look.map { ($0, i.id) } }
        for (look, id) in pairs where look.deletingLastPathComponent().standardizedFileURL.path == directory.standardizedFileURL.path
            && owned(look.deletingPathExtension().lastPathComponent, id) { try? FileManager.default.removeItem(at: look) }
    }
    private func cleanup(_ job: MacBatchExportJob, item: MacBatchExportItem) {
        guard let directory = job.outputDirectory else { return }
        let suffix = job.mode == .perTargetFrozen ? (item.frozen?.outputFormat.suffix ?? job.format.suffix) : job.format.suffix
        try? FileManager.default.removeItem(at: directory.appendingPathComponent(".rawlab-\(job.id)-\(item.id).\(suffix)"))
    }
}

public extension OriginalFileIdentity {
    func matchesContent(_ other: OriginalFileIdentity) -> Bool { size == other.size && modified == other.modified && fileNumber == other.fileNumber }
}

public enum MacBatchExportRunner {
    public typealias Render = (URL, Adjustments, URL?, URL) throws -> Void
    public typealias RenderSnapshot = (URL, MacBatchFrozenSettings, URL) throws -> Void
    public typealias PrepareSnapshot = (URL, MacBatchFrozenSettings) throws -> Void
    private static func save(_ job: MacBatchExportJob, to journal: MacBatchJournal, onQuarantine: (Error) -> Void) throws {
        defer { if let q = journal.consumeQuarantinedError() { onQuarantine(q) } }
        try journal.save(job)
    }
    public static func run(job: inout MacBatchExportJob, journal: MacBatchJournal, scope: BatchRunScope,
                           resolveX3fMode: MacBatchExportJob.X3fModeResolver = MacBatchExportJob.resolveX3fMode(for:),
                           budget: BatchPipelineBudget? = nil,
                           shouldCancel: () -> Bool, didUpdate: (MacBatchExportJob) -> Void = { _ in },
                           onQuarantine: (Error) -> Void = { _ in }, render: Render) throws {
        try runSnapshots(job: &job, journal: journal, scope: scope, resolveX3fMode: resolveX3fMode, budget: budget, shouldCancel: shouldCancel, didUpdate: didUpdate, onQuarantine: onQuarantine) { try render($0, $1.settings, $1.look, $2) }
    }
    public static func runSnapshots(job: inout MacBatchExportJob, journal: MacBatchJournal, scope: BatchRunScope,
                                    resolveX3fMode: MacBatchExportJob.X3fModeResolver = MacBatchExportJob.resolveX3fMode(for:),
                                    budget: BatchPipelineBudget? = nil,
                                    prepare: PrepareSnapshot? = nil,
                                    shouldCancel: () -> Bool, didUpdate: (MacBatchExportJob) -> Void = { _ in },
                                    onQuarantine: (Error) -> Void = { _ in }, render: RenderSnapshot) throws {
        try job.validate()
        guard let directory = job.outputDirectory else { throw BatchExportFailure.destination }
        guard job.selectedCount > 0 else { throw BatchExportFailure.noSelection }
        if job.mode == .uniformFrozen, let look = job.look, !FileManager.default.isReadableFile(atPath: look.path) { throw BatchExportFailure.missingLook }
        try verifyDestination(directory)
        job.started = true; job.interrupted = false; job.cancelled = false; job.failure = nil
        try save(job, to: journal, onQuarantine: onQuarantine)

        let eligibleIndices = job.items.indices.filter { index in
            let item = job.items[index]
            return item.selected && item.status != .succeeded && (scope != .failed || item.status == .failed)
        }
        guard !eligibleIndices.isEmpty else {
            try save(job, to: journal, onQuarantine: onQuarantine); didUpdate(job); return
        }

        let resolvedBudget = budget ?? BatchPipelineBudget.fromCoreExecutor()
        let inFlightLimit = max(1, min(eligibleIndices.count, resolvedBudget.maxInFlight))
        let inFlightSem = DispatchSemaphore(value: inFlightLimit)
        let stage1Sem = DispatchSemaphore(value: resolvedBudget.stage1Concurrency)
        let stage2Sem = DispatchSemaphore(value: resolvedBudget.stage2Concurrency)
        let stage3Sem = DispatchSemaphore(value: resolvedBudget.stage3Concurrency)
        let stage1Queue = DispatchQueue(label: "com.rawlab.batch.mac.stage1", qos: .userInitiated, attributes: .concurrent)
        let stage2Queue = DispatchQueue(label: "com.rawlab.batch.mac.stage2", qos: .userInitiated, attributes: .concurrent)
        let stage3Queue = DispatchQueue(label: "com.rawlab.batch.mac.stage3", qos: .userInitiated, attributes: .concurrent)
        let stage1OrderGates = (0..<eligibleIndices.count).map { _ in DispatchSemaphore(value: 0) }
        stage1OrderGates[0].signal()
        let group = DispatchGroup()
        let stateLock = NSLock()

        var stopScheduling = false
        var cancelledTriggered = false
        var fatalError: Error? = nil
        var reservedOutputs = Set<URL>()
        var sharedJob = job

        withoutActuallyEscaping(resolveX3fMode) { escapingResolveX3fMode in
        withoutActuallyEscaping(prepare ?? { _, _ in }) { escapingPrepare in
            withoutActuallyEscaping(shouldCancel) { escapingShouldCancel in
                withoutActuallyEscaping(didUpdate) { escapingDidUpdate in
                    withoutActuallyEscaping(onQuarantine) { escapingOnQuarantine in
                        withoutActuallyEscaping(render) { escapingRender in
                            var dispatchedPos = 0
                            for pos in eligibleIndices.indices {
                                let index = eligibleIndices[pos]
                                let abortOuter = stateLock.withLock { () -> Bool in
                                    if stopScheduling { return true }
                                    if escapingShouldCancel() {
                                        stopScheduling = true
                                        cancelledTriggered = true
                                        return true
                                    }
                                    return false
                                }
                                if abortOuter { break }

                                inFlightSem.wait()
                                let abortAfterWait = stateLock.withLock { () -> Bool in
                                    if stopScheduling { return true }
                                    if escapingShouldCancel() {
                                        stopScheduling = true
                                        cancelledTriggered = true
                                        return true
                                    }
                                    return false
                                }
                                if abortAfterWait {
                                    inFlightSem.signal()
                                    break
                                }

                                dispatchedPos = pos + 1
                                group.enter()
                                stage1Queue.async {
                                    stage1Sem.wait()
                                    let writable = FileManager.default.isWritableFile(atPath: directory.path)
                                    let stage1Gate = stateLock.withLock { () -> (proceed: Bool, item: MacBatchExportItem, jobCopy: MacBatchExportJob)? in
                                        if stopScheduling { return nil }
                                        if escapingShouldCancel() {
                                            stopScheduling = true
                                            cancelledTriggered = true
                                            return nil
                                        }
                                        if !writable {
                                            stopScheduling = true
                                            fatalError = BatchExportFailure.destination
                                            return nil
                                        }
                                        sharedJob.items[index].status = .running
                                        sharedJob.items[index].error = nil
                                        do {
                                            try save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                        } catch {
                                            stopScheduling = true
                                            fatalError = error
                                            return nil
                                        }
                                        escapingDidUpdate(sharedJob)
                                        return (true, sharedJob.items[index], sharedJob)
                                    }
                                    guard let gate = stage1Gate else {
                                        stage1Sem.signal()
                                        stage1OrderGates[pos].wait()
                                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                                        inFlightSem.signal()
                                        group.leave()
                                        return
                                    }

                                    let item = gate.item
                                    let jobCopy = gate.jobCopy
                                    let snapshot: MacBatchFrozenSettings
                                    let resolvedX3f: X3fMode?
                                    do {
                                        guard try OriginalFileIdentity(item.input) == item.identity else {
                                            throw BatchExportFailure.changedInput
                                        }
                                        if jobCopy.mode == .perTargetFrozen {
                                            guard try MacBatchExportItem.resourceKey(item.input) == item.resourceIdentifier else {
                                                throw BatchExportFailure.changedInput
                                            }
                                        }
                                        snapshot = try jobCopy.snapshot(for: item, resolveX3fMode: escapingResolveX3fMode)
                                        if jobCopy.mode == .uniformFrozen {
                                            resolvedX3f = BatchExportEnvironment.isX3fInput(item.input) ? snapshot.settings.x3fMode : nil
                                        } else {
                                            resolvedX3f = nil
                                        }
                                        if jobCopy.mode == .perTargetFrozen {
                                            try snapshot.verifyLook()
                                        }
                                        try escapingPrepare(item.input, snapshot)
                                    } catch {
                                        stateLock.withLock {
                                            if BatchExportEnvironment.isAICancelledError(error) && escapingShouldCancel() {
                                                sharedJob.items[index].status = .waiting
                                                sharedJob.items[index].error = nil
                                                stopScheduling = true
                                                cancelledTriggered = true
                                                try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                escapingDidUpdate(sharedJob)
                                            } else {
                                                sharedJob.items[index].status = .failed
                                                sharedJob.items[index].error = error.localizedDescription
                                                try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                if isStorageFailure(error) {
                                                    stopScheduling = true
                                                    fatalError = error
                                                } else {
                                                    do { try verifyDestination(directory) }
                                                    catch let destErr {
                                                        stopScheduling = true
                                                        fatalError = destErr
                                                    }
                                                }
                                                escapingDidUpdate(sharedJob)
                                            }
                                        }
                                        stage1Sem.signal()
                                        stage1OrderGates[pos].wait()
                                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                                        inFlightSem.signal()
                                        group.leave()
                                        return
                                    }
                                    stage1Sem.signal()
                                    stage1OrderGates[pos].wait()

                                    stage2Queue.async {
                                        stage2Sem.wait()
                                        if pos + 1 < stage1OrderGates.count { stage1OrderGates[pos + 1].signal() }
                                        let stage2Abort = stateLock.withLock { () -> Bool in
                                            if stopScheduling {
                                                if sharedJob.items[index].status == .running {
                                                    sharedJob.items[index].status = .waiting
                                                    sharedJob.items[index].error = nil
                                                }
                                                return true
                                            }
                                            if escapingShouldCancel() {
                                                stopScheduling = true
                                                cancelledTriggered = true
                                                sharedJob.items[index].status = .waiting
                                                sharedJob.items[index].error = nil
                                                return true
                                            }
                                            if resolvedX3f != nil {
                                                sharedJob.items[index].resolvedX3fMode = resolvedX3f
                                            }
                                            return false
                                        }
                                        if stage2Abort {
                                            stage2Sem.signal()
                                            inFlightSem.signal()
                                            group.leave()
                                            return
                                        }

                                        let temp = directory.appendingPathComponent(".rawlab-\(jobCopy.id)-\(item.id).\(snapshot.outputFormat.suffix)")
                                        var cleanupTemp: URL? = temp
                                        do {
                                            try escapingRender(item.input, snapshot, temp)
                                        } catch {
                                            try? FileManager.default.removeItem(at: temp)
                                            cleanupTemp = nil
                                            stateLock.withLock {
                                                if BatchExportEnvironment.isAICancelledError(error) && escapingShouldCancel() {
                                                    sharedJob.items[index].status = .waiting
                                                    sharedJob.items[index].error = nil
                                                    stopScheduling = true
                                                    cancelledTriggered = true
                                                    try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                    escapingDidUpdate(sharedJob)
                                                } else {
                                                    sharedJob.items[index].status = .failed
                                                    sharedJob.items[index].error = error.localizedDescription
                                                    try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                    if isStorageFailure(error) {
                                                        stopScheduling = true
                                                        fatalError = error
                                                    } else {
                                                        do { try verifyDestination(directory) }
                                                        catch let destErr {
                                                            stopScheduling = true
                                                            fatalError = destErr
                                                        }
                                                    }
                                                    escapingDidUpdate(sharedJob)
                                                }
                                            }
                                            stage2Sem.signal()
                                            inFlightSem.signal()
                                            group.leave()
                                            return
                                        }
                                        stage2Sem.signal()

                                        stage3Queue.async {
                                            stage3Sem.wait()
                                            defer {
                                                if let cleanupTemp {
                                                    try? FileManager.default.removeItem(at: cleanupTemp)
                                                }
                                                stage3Sem.signal()
                                                inFlightSem.signal()
                                                group.leave()
                                            }

                                            let name = item.input.deletingPathExtension().lastPathComponent + "-" + safeName(snapshot.lookName ?? "")
                                            let output: URL? = stateLock.withLock {
                                                if fatalError != nil {
                                                    if sharedJob.items[index].status == .running {
                                                        sharedJob.items[index].status = .waiting
                                                        sharedJob.items[index].error = nil
                                                    }
                                                    return nil
                                                }
                                                let candidate = uniqueOutput(
                                                    directory: directory,
                                                    name: name,
                                                    suffix: snapshot.outputFormat.suffix,
                                                    reserved: &reservedOutputs
                                                )
                                                sharedJob.items[index].output = candidate
                                                sharedJob.items[index].completedIdentity = try? OriginalFileIdentity(temp)
                                                sharedJob.items[index].status = .publishing
                                                do {
                                                    try save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                } catch {
                                                    fatalError = error
                                                    stopScheduling = true
                                                    return nil
                                                }
                                                return candidate
                                            }
                                            guard let output else { return }

                                            do {
                                                try FileManager.default.moveItem(at: temp, to: output)
                                                cleanupTemp = nil
                                                stateLock.withLock {
                                                    sharedJob.items[index].status = .succeeded
                                                    sharedJob.items[index].error = nil
                                                    try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                    escapingDidUpdate(sharedJob)
                                                }
                                            } catch {
                                                stateLock.withLock {
                                                    sharedJob.items[index].status = .failed
                                                    sharedJob.items[index].error = error.localizedDescription
                                                    try? save(sharedJob, to: journal, onQuarantine: escapingOnQuarantine)
                                                    if isStorageFailure(error) {
                                                        stopScheduling = true
                                                        fatalError = error
                                                    }
                                                    escapingDidUpdate(sharedJob)
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if dispatchedPos < stage1OrderGates.count {
                                for remaining in dispatchedPos..<stage1OrderGates.count {
                                    stage1OrderGates[remaining].signal()
                                }
                            }
                            group.wait()
                            stage1Queue.sync(flags: .barrier) {}
                            stage2Queue.sync(flags: .barrier) {}
                            stage3Queue.sync(flags: .barrier) {}
                        }
                    }
                }
            }
        }
        }

        job = sharedJob
        if let fatalError {
            job.interrupted = true
            job.failure = fatalError.localizedDescription
            try? save(job, to: journal, onQuarantine: onQuarantine)
            didUpdate(job)
            throw fatalError
        }
        if cancelledTriggered {
            job.cancelled = true
        }
        try save(job, to: journal, onQuarantine: onQuarantine)
        didUpdate(job)
    }
    public static func uniqueOutput(directory: URL, name: String, suffix: String) -> URL {
        var empty = Set<URL>()
        return uniqueOutput(directory: directory, name: name, suffix: suffix, reserved: &empty)
    }
    private static func uniqueOutput(directory: URL, name: String, suffix: String, reserved: inout Set<URL>) -> URL {
        var number = 0
        while true {
            let url = directory.appendingPathComponent(name + (number == 0 ? "" : "-\(number)") + "." + suffix)
            let canonical = url.standardizedFileURL
            if !reserved.contains(canonical) && !FileManager.default.fileExists(atPath: url.path) {
                reserved.insert(canonical)
                return url
            }
            number += 1
        }
    }
    private static func safeName(_ name: String) -> String { String(name.components(separatedBy: CharacterSet(charactersIn: "/\\:\n\r")).joined(separator: "-").prefix(80)) }
    private static func verifyDestination(_ directory: URL) throws {
        let p = directory.appendingPathComponent(".rawlab-write-\(UUID().uuidString)")
        do { try Data([0]).write(to: p, options: .withoutOverwriting); try FileManager.default.removeItem(at: p) } catch { throw BatchExportFailure.destination }
    }
    private static func isStorageFailure(_ error: Error) -> Bool { BatchExportEnvironment.isOutputIOError(error) || BatchExportCore.isOutputIOFailure(error, directory: FileManager.default.temporaryDirectory) }
}
