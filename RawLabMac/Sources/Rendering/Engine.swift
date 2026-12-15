import RawLabKit
import RawLabNative
import RawLabNativeTypes
import AppKit
import ImageIO
import Foundation
import IOSurface
import UniformTypeIdentifiers

extension ExportFormat {
    static func available(isHDR: Bool) -> [ExportFormat] {
        let sdr: [ExportFormat] = [.jpeg, .png, .tiff, .renderedDNG]
        guard isHDR else { return sdr }
        return (HDRImage.heifExportAvailable ? [.hdrJPEG, .hdrHEIF] : [.hdrJPEG]) + [.jpeg, .png, .renderedDNG]
    }

    var nativeFormat: sony2fuji_output_format? {
        switch self {
        case .hdrJPEG, .hdrHEIF: return nil
        case .jpeg: return SONY2FUJI_OUTPUT_JPEG
        case .png: return SONY2FUJI_OUTPUT_PNG
        case .tiff: return SONY2FUJI_OUTPUT_TIFF
        case .renderedDNG: return SONY2FUJI_OUTPUT_DNG
        }
    }
}


struct RenderedImage {
    private final class ImageBox {
        private let lock = NSLock()
        private var materialized: CGImage?
        let surface: IOSurfaceFrame?
        let width: Int
        let height: Int

        init(image: CGImage) {
            self.materialized = image
            self.surface = nil
            self.width = image.width
            self.height = image.height
        }

        init(surface: IOSurfaceFrame) {
            self.materialized = nil
            self.surface = surface
            self.width = surface.width
            self.height = surface.height
        }

        var hasMaterializedCGImage: Bool {
            lock.withLock { materialized != nil }
        }

        var estimatedByteCount: Int {
            if let surface { return surface.byteCount }
            return lock.withLock {
                if let img = materialized { return img.bytesPerRow * img.height }
                return width * height * 4
            }
        }

        func resolvedCGImage() -> CGImage {
            lock.withLock {
                if let materialized { return materialized }
                if let surface, let made = IOSurfaceDisplaySupport.makeCGImage(from: surface) {
                    materialized = made
                    return made
                }
                let space = CGColorSpace(name: CGColorSpace.sRGB)!
                let fallback = CGContext(
                    data: nil,
                    width: 1,
                    height: 1,
                    bitsPerComponent: 8,
                    bytesPerRow: 4,
                    space: space,
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                )!.makeImage()!
                materialized = fallback
                return fallback
            }
        }
    }

    private let imageBox: ImageBox
    var image: CGImage { imageBox.resolvedCGImage() }
    var gpuSurface: IOSurfaceFrame? { imageBox.surface }
    var pixelWidth: Int { imageBox.width }
    var pixelHeight: Int { imageBox.height }
    var storageIdentity: AnyObject { imageBox }
    var estimatedByteCount: Int { imageBox.estimatedByteCount }
    var hasMaterializedCGImage: Bool { imageBox.hasMaterializedCGImage }
    let isFullResolution: Bool
    let clipping: CGImage?
    let histogram: [[Double]]
    let shadows: Double?
    let highlights: Double?
    let baselineEV: Double
    let metadataEV: Double
    let asShotWhiteBalance: WhiteBalance?
    let supportsRawNoiseReduction: Bool
    let supportsRawDetail: Bool
    var lensInfo: LensInfo? = nil
    var nativeWidth: Int? = nil
    var nativeHeight: Int? = nil
    var hdr: HDRPresentation? = nil

    init(
        image: CGImage,
        isFullResolution: Bool,
        clipping: CGImage?,
        histogram: [[Double]],
        shadows: Double?,
        highlights: Double?,
        baselineEV: Double,
        metadataEV: Double,
        asShotWhiteBalance: WhiteBalance?,
        supportsRawNoiseReduction: Bool,
        supportsRawDetail: Bool = false,
        lensInfo: LensInfo? = nil,
        nativeWidth: Int? = nil,
        nativeHeight: Int? = nil,
        hdr: HDRPresentation? = nil
    ) {
        self.imageBox = ImageBox(image: image)
        self.isFullResolution = isFullResolution
        self.clipping = clipping
        self.histogram = histogram
        self.shadows = shadows
        self.highlights = highlights
        self.baselineEV = baselineEV
        self.metadataEV = metadataEV
        self.asShotWhiteBalance = asShotWhiteBalance
        self.supportsRawNoiseReduction = supportsRawNoiseReduction
        self.supportsRawDetail = supportsRawDetail
        self.lensInfo = lensInfo
        self.nativeWidth = nativeWidth
        self.nativeHeight = nativeHeight
        self.hdr = hdr
    }

    init(
        gpuSurface: IOSurfaceFrame,
        isFullResolution: Bool,
        clipping: CGImage?,
        histogram: [[Double]],
        shadows: Double?,
        highlights: Double?,
        baselineEV: Double,
        metadataEV: Double,
        asShotWhiteBalance: WhiteBalance?,
        supportsRawNoiseReduction: Bool,
        supportsRawDetail: Bool = false,
        lensInfo: LensInfo? = nil,
        nativeWidth: Int? = nil,
        nativeHeight: Int? = nil,
        hdr: HDRPresentation? = nil
    ) {
        self.imageBox = ImageBox(surface: gpuSurface)
        self.isFullResolution = isFullResolution
        self.clipping = clipping
        self.histogram = histogram
        self.shadows = shadows
        self.highlights = highlights
        self.baselineEV = baselineEV
        self.metadataEV = metadataEV
        self.asShotWhiteBalance = asShotWhiteBalance
        self.supportsRawNoiseReduction = supportsRawNoiseReduction
        self.supportsRawDetail = supportsRawDetail
        self.lensInfo = lensInfo
        self.nativeWidth = nativeWidth
        self.nativeHeight = nativeHeight
        self.hdr = hdr
    }
}

struct PreviewStatistics {
    let histogram: [[Double]]
    let clipping: CGImage?
    let shadows: Double
    let highlights: Double

    private static func wrapClippingMask(_ mask: inout sony2fuji_buffer, width: Int, height: Int) -> CGImage? {
        guard let pixels = mask.data else { return nil }
        let maskSize = mask.size_bytes
        let maskStride = Int(mask.stride_bytes)
        let boxedMask = UnsafeMutablePointer<sony2fuji_buffer>.allocate(capacity: 1)
        boxedMask.initialize(to: mask)
        mask = sony2fuji_buffer()
        let data = Data(bytesNoCopy: pixels, count: maskSize, deallocator: .custom { _, _ in
            sony2fuji_release_buffer(boxedMask)
            boxedMask.deallocate()
        })
        guard let space = CGColorSpace(name: CGColorSpace.sRGB), let provider = CGDataProvider(data: data as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                bytesPerRow: maskStride, space: space,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue), provider: provider,
                decode: nil, shouldInterpolate: false, intent: .defaultIntent) else { return nil }
        return image
    }

    static func from(nativeStats stats: inout sony2fuji_image_stats_result_v1, includeClipping: Bool) -> PreviewStatistics? {
        defer { sony2fuji_release_buffer(&stats.clipping_mask) }
        let width = Int(stats.width), height = Int(stats.height), count = Double(width * height)
        guard width > 0, height > 0, count > 0 else { return nil }
        let histogram: [[Double]] = withUnsafeBytes(of: &stats.bins) { raw in
            let u32 = raw.bindMemory(to: UInt32.self)
            return (0..<3).map { channel in
                (0..<256).map { Double(u32[channel * 256 + $0]) }
            }
        }
        guard histogram.allSatisfy({ $0.reduce(0, +) == count }) else { return nil }
        var clippingImage: CGImage?
        if includeClipping {
            guard stats.clipping_computed != 0,
                  let wrapped = wrapClippingMask(&stats.clipping_mask, width: width, height: height) else {
                return nil
            }
            clippingImage = wrapped
        }
        return PreviewStatistics(
            histogram: histogram,
            clipping: clippingImage,
            shadows: Double(stats.shadows) / count,
            highlights: Double(stats.highlights) / count
        )
    }

    static func analyze(_ buffer: inout sony2fuji_buffer, includeClipping: Bool = true) -> PreviewStatistics? {
        var bins = [UInt32](repeating: 0, count: 768)
        var black: UInt32 = 0, white: UInt32 = 0
        var mask = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&mask) }
        // 显示像素已在 CPU；统计失败不改变照片渲染的 GPU 模式或丢弃照片。
        let status: sony2fuji_status
        if includeClipping {
            status = sony2fuji_analyze_image(&buffer, SONY2FUJI_GPU_OFF, &bins, &black, &white, &mask)
        } else {
            status = sony2fuji_analyze_image(&buffer, SONY2FUJI_GPU_OFF, &bins, &black, &white, nil)
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        let width = Int(buffer.width), height = Int(buffer.height), count = Double(width * height)
        let histogram = (0..<3).map { channel in (0..<256).map { Double(bins[channel * 256 + $0]) } }
        guard count > 0, histogram.allSatisfy({ $0.reduce(0, +) == count }) else { return nil }
        var clippingImage: CGImage?
        if includeClipping {
            guard let wrapped = wrapClippingMask(&mask, width: width, height: height) else { return nil }
            clippingImage = wrapped
        }
        return PreviewStatistics(histogram: histogram, clipping: clippingImage,
            shadows: Double(black) / count, highlights: Double(white) / count)
    }
}

struct RawWhiteBalanceCacheKey: Equatable {
    let file: URL
    let modified: Date?
    let size: UInt64?
    let fileNumber: UInt64

    init(_ url: URL) throws {
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        file = url.standardizedFileURL
        modified = attributes[.modificationDate] as? Date
        size = (attributes[.size] as? NSNumber)?.uint64Value
        fileNumber = (attributes[.systemFileNumber] as? NSNumber)?.uint64Value ?? 0
    }
}

final class AIPreparation {
    private let lock = NSLock()
    private var cancelled = false
    let progress: (Int, UInt64, UInt64) -> Void
    init(progress: @escaping (Int, UInt64, UInt64) -> Void) { self.progress = progress }
    func cancel() { lock.lock(); cancelled = true; lock.unlock() }
    var isCancelled: Bool { lock.lock(); defer { lock.unlock() }; return cancelled }
    func report(phase: Int, completed: UInt64, total: UInt64) -> Int32 {
        guard !isCancelled else { return 0 }
        progress(phase, completed, total)
        return isCancelled ? 0 : 1
    }
}

enum MacGPUModePreference: String, CaseIterable, Identifiable, Sendable {
    case auto
    case cpuOnly
    case forceGPU

    static let preferenceKey = "rendering.gpuMode"

    var id: String { rawValue }

    static func parse(_ raw: String?) -> Self {
        guard let trimmed = raw?.trimmingCharacters(in: .whitespacesAndNewlines), !trimmed.isEmpty else {
            return .auto
        }
        switch trimmed {
        case Self.auto.rawValue:
            return .auto
        case Self.cpuOnly.rawValue, "cpu", "off":
            return .cpuOnly
        case Self.forceGPU.rawValue, "force":
            return .forceGPU
        default:
            return .auto
        }
    }

    static func current(defaults: UserDefaults = .standard) -> Self {
        parse(defaults.string(forKey: preferenceKey))
    }

    var coreMode: sony2fuji_gpu_mode {
        switch self {
        case .auto: return SONY2FUJI_GPU_AUTO
        case .cpuOnly: return SONY2FUJI_GPU_OFF
        case .forceGPU: return SONY2FUJI_GPU_FORCE
        }
    }

    var title: String {
        switch self {
        case .auto: return L10n.text("GPU 自动")
        case .cpuOnly: return L10n.text("仅 CPU")
        case .forceGPU: return L10n.text("强制 GPU")
        }
    }
}

final class RenderEngine {
    private final class DisplayImage {
        var buffer = sony2fuji_buffer()
        var nativeSize: CGSize?
        var isProxy=false
        var isHDR = false
        init(_ url: URL,edge: Int?,sources: HDRSourceCache) throws {
            if let info=try HDRSourceInfo.probe(url) {
                let image: HDRImage
                if let edge { image=try sources.preview(url,info:info,longEdge:edge) }
                else { sources.clear(); image=try HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_FINAL) }
                let data=try HDRPresentation.makeSDRImage(image).dataProvider!.data!
                let count=CFDataGetLength(data)
                guard let owned=malloc(count) else { throw HDRDisplayFailure.invalidBuffer }
                memcpy(owned,CFDataGetBytePtr(data),count)
                buffer.data=owned
                buffer.width=UInt32(image.width); buffer.height=UInt32(image.height)
                buffer.stride_bytes=UInt32(image.width*4); buffer.size_bytes=count
                buffer.pixel_format=SONY2FUJI_PIXEL_RGBA8
                nativeSize=CGSize(width:image.nativeWidth,height:image.nativeHeight); isProxy=image.isProxy
                isHDR = true
                return
            }
            sources.clear()
            if let edge {
                var sourceWidth: UInt32 = 0, sourceHeight: UInt32 = 0
                let status = url.path.withCString {
                    sony2fuji_load_display_preview($0, UInt32(edge), &buffer, &sourceWidth, &sourceHeight)
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    throw RenderError.displayImage(status)
                }
                nativeSize = CGSize(width: Int(sourceWidth), height: Int(sourceHeight))
                isProxy = max(Int(sourceWidth), Int(sourceHeight)) > edge
                return
            }
            let status = url.path.withCString { sony2fuji_load_display_image($0, &buffer) }
            guard status == SONY2FUJI_STATUS_OK else {
                throw RenderError.displayImage(status)
            }
        }
        deinit { sony2fuji_release_buffer(&buffer) }
    }
    private var displayCache: (key: RawWhiteBalanceCacheKey, edge: Int?, image: DisplayImage)?
    private var thumbnailDisplayCache: (key: RawWhiteBalanceCacheKey, edge: Int, image: DisplayImage)?
    var cachedRasterBytes: Int { Int(displayCache?.image.buffer.size_bytes ?? 0) + Int(thumbnailDisplayCache?.image.buffer.size_bytes ?? 0) }
    private let hdrSources=HDRSourceCache.shared

    static func isRasterInput(_ url: URL?) -> Bool {
        PhotoInputClassification.isRasterInput(url)
    }

    private static func usesThumbnailDisplayCache(edge: Int?) -> Bool {
        guard let edge else { return false }
        return edge <= MasterRecipePreviewPlan.thumbnailLongEdge
    }

    private func activeDisplayImage(forPreviewEdge edge: Int?, intent: sony2fuji_intent) -> DisplayImage? {
        let previewEdge = intent == SONY2FUJI_INTENT_PREVIEW ? edge : nil
        if Self.usesThumbnailDisplayCache(edge: previewEdge) {
            return thumbnailDisplayCache?.image
        }
        return displayCache?.image
    }

    private func withInput(_ url: URL, options: inout sony2fuji_render_options_v1,
                           operation: (inout sony2fuji_render_options_v1) -> sony2fuji_status) throws -> sony2fuji_status {
        if Self.isRasterInput(url) {
            let key = try RawWhiteBalanceCacheKey(url)
            let edge=options.intent==SONY2FUJI_INTENT_PREVIEW && options.preview_long_edge>0 ? Int(options.preview_long_edge) : nil
            let resolvedImage: DisplayImage
            if let edge, Self.usesThumbnailDisplayCache(edge: edge) {
                if thumbnailDisplayCache?.key != key || thumbnailDisplayCache?.edge != edge {
                    thumbnailDisplayCache = (key, edge, try DisplayImage(url, edge: edge, sources: hdrSources))
                }
                resolvedImage = thumbnailDisplayCache!.image
            } else {
                if thumbnailDisplayCache?.key != key || edge == nil {
                    thumbnailDisplayCache = nil
                }
                if displayCache?.key != key || displayCache?.edge != edge {
                    displayCache = (key,edge,try DisplayImage(url,edge:edge,sources:hdrSources))
                }
                resolvedImage = displayCache!.image
            }
            if resolvedImage.isHDR == false { hdrSources.clear() }
            let image = resolvedImage.buffer
            options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
            options.input_pixels = image.data.map(UnsafeRawPointer.init)
            options.input_width = image.width
            options.input_height = image.height
            options.input_pixel_format = image.pixel_format
            options.input_color_space = SONY2FUJI_COLOR_SRGB
            options.input_is_linear = 0
        } else {
            thumbnailDisplayCache = nil
            hdrSources.clear()
        }
        return url.path.withCString { path in
            options.input_path = path
            return operation(&options)
        }
    }
    private var session: OpaquePointer?
    private let sessionHandleLock = NSLock()
    private let paramChannel = RFB1SessionChannelState()
    private let aiModelDirectory: URL?
    private let aiCacheDirectory: URL
    private let aiBackend: sony2fuji_ai_backend
    var currentAIModelDirectory: URL? { aiModelDirectory }
    static var aiAvailable: Bool { sony2fuji_ai_available() != 0 }
    static var aiHardwareAvailableProvider: () -> Bool = { sony2fuji_ai_hardware_available() != 0 }
    static var aiHardwareAvailable: Bool { aiHardwareAvailableProvider() }
    static var hdrCameraAIAvailable: Bool { sony2fuji_hdr_camera_ai_available() != 0 }
    static var bundledAIModel: URL? { Bundle.main.url(forResource: "DualDn", withExtension: nil, subdirectory: "AI") }
    static let aiModelAvailabilityDidChangeNotification = Notification.Name("RawLabMac.RenderEngine.aiModelAvailabilityDidChange")
    static var aiModelOverrideDirectory: URL? = nil
    static var aiModelStore: AIModelPackageStore = .shared
    static var aiModelDownloadSupported: Bool {
        #if arch(arm64)
        return aiAvailable && aiHardwareAvailable && aiModelStore.descriptor != nil
        #else
        return false
        #endif
    }
    static var resolvedAIModelOverride: URL? {
        if let explicit = aiModelOverrideDirectory { return explicit }
        if let env = ProcessInfo.processInfo.environment["RAWLAB_AI_MODEL_OVERRIDE"], !env.isEmpty {
            return URL(fileURLWithPath: env, isDirectory: true)
        }
        return nil
    }
    static var resolvedAIModelSource: AIModelDirectorySource? {
        aiModelStore.resolveModelDirectory(override: resolvedAIModelOverride, bundled: bundledAIModel)
    }
    static var resolvedAIModelDirectory: URL? { resolvedAIModelSource?.url }
    private struct SurfaceDimensionKey: Hashable {
        let path: String
        let modified: Date?
        let size: UInt64?
        let fileNumber: UInt64
        let geometrySignature: String
        let edge: Int?
        let referenceLongEdge: Int?
        let viewportPreview: Bool
    }
    private struct NativeGeometryKey: Hashable {
        let path: String
        let modified: Date?
        let size: UInt64?
        let fileNumber: UInt64
        let geometrySignature: String
    }

    private let gpuMode: sony2fuji_gpu_mode
    var currentGPUMode: sony2fuji_gpu_mode { gpuMode }
    private let statisticsProvider: (inout sony2fuji_buffer, Bool) -> PreviewStatistics?
    private let usesDefaultStatisticsProvider: Bool
    private var surfaceSizeCache: [SurfaceDimensionKey: (width: Int, height: Int)] = [:]
    private var nativeGeometrySizeCache: [NativeGeometryKey: (width: Int, height: Int)] = [:]
    static var x3fAvailable: Bool { sony2fuji_x3f_available() != 0 }
    static func isX3fInput(_ url: URL?) -> Bool { url?.pathExtension.lowercased() == "x3f" }
    static func isNormalX3f(_ url: URL, settings: Adjustments) -> Bool {
        url.path.withCString { sony2fuji_is_normal_x3f($0, settings.x3fMode.core) != 0 }
    }

    /// 覆盖保护复核：真实输出与原片或外观是同一文件（标准化同路径、符号链接或硬链接别名）时，
    /// 抛出与核心层拒绝覆盖一致的 INVALID_ARGUMENT 保护错误，绝不静默覆盖损毁原片。
    static func rejectSourceOverwrite(_ output: URL, input: URL, look: URL?) throws {
        if RenderError.aliases(input, output) || (look.map { RenderError.aliases($0, output) } ?? false) {
            throw RenderError.processing(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: input, look: look, output: output)
        }
    }

    /// 与核心层发布语义一致（output_file_mode.h + raw_processor.cpp）：覆盖已存在的普通文件时
    /// 保留目标文件原有 POSIX 权限位，并以单次 rename 原子发布；目标为符号链接时替换链接本身，
    /// 不跟随写穿；失败统一映射为 RenderError.outputIO，不留裸 CocoaError。
    static func publish(staging: URL, to output: URL) throws {
        // 与核心一致：跟随符号链接 stat；目标已是普通文件时把其权限位带到暂存文件再发布。
        if let attributes = try? FileManager.default.attributesOfItem(atPath: output.path),
           attributes[.type] as? FileAttributeType == .typeRegular,
           let mode = attributes[.posixPermissions] as? NSNumber {
            Darwin.chmod(staging.path, mode_t(mode.int32Value & 0o777))
        }
        guard Darwin.rename(staging.path, output.path) == 0 else { throw RenderError.outputIO }
    }

    static func defaultSettings(for url: URL,
                                probeHDRSource: HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) }) throws -> Adjustments {
        try defaultSettings(for: url, sourceIsHDR: probeHDRSource(url, {}) != nil)
    }
    static func defaultSettings(for url: URL, sourceIsHDR: Bool) throws -> Adjustments {
        var settings = Adjustments()
        if isRasterInput(url) { settings.exposureMode = .sensor }
        if isX3fInput(url) { settings.x3fMode = try x3fDefaultMode(for: url) }
        if sourceIsHDR { settings.hdr = HDRSettings() }
        return settings
    }
    static func x3fDefaultMode(for url: URL) throws -> X3fMode {
        var mode = SONY2FUJI_X3F_NORMAL
        let status = url.path.withCString { sony2fuji_x3f_default_mode($0, &mode) }
        guard status == SONY2FUJI_STATUS_OK else {
            if status == SONY2FUJI_STATUS_IO_ERROR {
                throw RenderError.processing(status, input: url, look: nil, output: nil)
            }
            throw RenderError.failed(L10n.format("无法正常显影 X3F：%@", String(cString: sony2fuji_status_message(status))))
        }
        return mode == SONY2FUJI_X3F_NORMAL ? .normal : .legacy
    }
    private let lensDatabaseURL: URL?
    private var pendingDefaultLensDatabaseURL: URL?
    private static let lensWarmupLock = NSLock()
    private static var warmedLensDatabasePaths: Set<String> = []

    static func warmDefaultLensDatabase() {
        guard let database = Bundle.main.url(forResource: "Lensfun", withExtension: nil) else { return }
        warmLensDatabaseIfNeeded(database)
    }

    private static func warmLensDatabaseIfNeeded(_ url: URL) {
        let path = url.standardizedFileURL.path
        let shouldWarm = lensWarmupLock.withLock { warmedLensDatabasePaths.insert(path).inserted }
        guard shouldWarm else { return }
        DispatchQueue.global(qos: .utility).async {
            var warmSession: OpaquePointer?
            guard sony2fuji_session_create(&warmSession) == SONY2FUJI_STATUS_OK, let warmSession else { return }
            defer { sony2fuji_session_destroy(warmSession) }
            _ = path.withCString { sony2fuji_session_set_lens_database(warmSession, $0) }
        }
    }

    private func ensureDefaultLensDatabaseConfigured() throws {
        guard let database = pendingDefaultLensDatabaseURL else { return }
        guard database.path.withCString({ sony2fuji_session_set_lens_database(session, $0) }) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("镜头数据库不可用"))
        }
        pendingDefaultLensDatabaseURL = nil
    }
    private struct LensCatalogKey: Equatable {
        let url: URL
        let modified: Date?
        let size: Int?
    }
    private var lensCatalogKey: LensCatalogKey?
    private var lensCandidates: [LensCandidate] = []
    private var usesCustomMetadataPreserver = false
    var metadataPreserver: (URL, URL, [CFString: Any]?) throws -> Void = { source, destination, fallback in
        try ExportMetadata.preserve(from: source, in: destination, fallbackSourceProperties: fallback)
    } {
        didSet { usesCustomMetadataPreserver = true }
    }
    init(gpuMode: sony2fuji_gpu_mode = SONY2FUJI_GPU_AUTO, lensDatabaseURL: URL? = nil,
         statisticsProviderWithClipping: ((inout sony2fuji_buffer, Bool) -> PreviewStatistics?)? = nil,
         aiModelDirectory: URL? = RenderEngine.resolvedAIModelDirectory, aiCacheDirectory: URL? = nil,
         aiBackend: sony2fuji_ai_backend = SONY2FUJI_AI_AUTO) throws {
        RawLabNativeBootstrap.registerAll()
        self.gpuMode = gpuMode
        if let customProvider = statisticsProviderWithClipping {
            self.usesDefaultStatisticsProvider = false
            self.statisticsProvider = customProvider
        } else {
            self.usesDefaultStatisticsProvider = true
            self.statisticsProvider = { buffer, includeClipping in
                PreviewStatistics.analyze(&buffer, includeClipping: includeClipping)
            }
        }
        self.lensDatabaseURL = lensDatabaseURL
        self.aiModelDirectory = aiModelDirectory
        self.aiBackend = aiBackend
        self.aiCacheDirectory = aiCacheDirectory ?? FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/DualDn", isDirectory: true)
        MacBatchExportEnvironment.defaultX3fMode = RenderEngine.x3fDefaultMode(for:)
        try resetSession()
    }

    convenience init(gpuMode: sony2fuji_gpu_mode = SONY2FUJI_GPU_AUTO, lensDatabaseURL: URL? = nil,
                     statisticsProvider: @escaping (inout sony2fuji_buffer) -> PreviewStatistics?,
                     aiModelDirectory: URL? = RenderEngine.resolvedAIModelDirectory, aiCacheDirectory: URL? = nil,
                     aiBackend: sony2fuji_ai_backend = SONY2FUJI_AI_AUTO) throws {
        try self.init(gpuMode: gpuMode, lensDatabaseURL: lensDatabaseURL,
                      statisticsProviderWithClipping: { buffer, _ in statisticsProvider(&buffer) },
                      aiModelDirectory: aiModelDirectory, aiCacheDirectory: aiCacheDirectory, aiBackend: aiBackend)
    }

    func recreateSession() throws {
        releaseSurfaceCaches()
        try resetSession()
    }

    func releaseSurfaceCaches() {
        surfaceSizeCache.removeAll()
        nativeGeometrySizeCache.removeAll()
        displayCache = nil
        thumbnailDisplayCache = nil
        hdrSources.clear()
    }

    private func resetSession() throws {
        AnalogBridge.restorePersistedLicenseIfNeeded()
        paramChannel.invalidate()
        let oldSession = sessionHandleLock.withLock { () -> OpaquePointer? in
            let old = session
            session = nil
            return old
        }
        sony2fuji_session_destroy(oldSession)
        lensCatalogKey = nil
        lensCandidates = []
        var createdSession: OpaquePointer?
        guard sony2fuji_session_create(&createdSession) == SONY2FUJI_STATUS_OK, let createdSession else {
            throw RenderError.failed(L10n.text("无法创建处理会话"))
        }
        var config = sony2fuji_gpu_config()
        config.version = SONY2FUJI_GPU_CONFIG_VERSION
        config.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_config>.size)
        config.mode = gpuMode
        _ = sony2fuji_session_set_gpu_config(createdSession, &config)
        pendingDefaultLensDatabaseURL = nil
        if let database = lensDatabaseURL {
            guard database.path.withCString({ sony2fuji_session_set_lens_database(createdSession, $0) }) == SONY2FUJI_STATUS_OK else {
                sony2fuji_session_destroy(createdSession)
                throw RenderError.failed(L10n.text("镜头数据库不可用"))
            }
        } else if let database = Bundle.main.url(forResource: "Lensfun", withExtension: nil) {
            // 默认内置 Lensfun 数据库在后台并行预热，按需（启用镜头校正或解码后查询镜头目录时）再挂载到会话，
            // 避免冷启动首图打开前主渲染队列白等 ~140ms XML 全库解析。
            pendingDefaultLensDatabaseURL = database
            Self.warmLensDatabaseIfNeeded(database)
        }
        sessionHandleLock.withLock {
            session = createdSession
        }
    }
    deinit {
        let oldSession = sessionHandleLock.withLock { () -> OpaquePointer? in
            let old = session
            session = nil
            return old
        }
        sony2fuji_session_destroy(oldSession)
    }

    func projectFocusPoint(
        _ info: FocusPointInfo,
        inputURL: URL?,
        geometry: GeometrySettings
    ) -> FocusPointProjection? {
        sessionHandleLock.withLock {
            FocusPointNative.project(
                session: session,
                inputURL: inputURL,
                info: info,
                geometry: geometry
            )
        }
    }

    var lastBackend: sony2fuji_render_backend { sony2fuji_session_get_last_backend(session) }
    var lastAIBackend: String { String(cString: sony2fuji_session_get_ai_backend(session)) }
    var rawDecodeCount: UInt64 { sony2fuji_session_get_raw_decode_count(session) }

    private func validationMessage(for error: CanonicalEditRecipeError) -> String {
        switch error {
        case .invalidToneCurve: return L10n.text("无效的曲线参数")
        case .invalidColorGrading: return L10n.text("无效的颜色分级参数")
        case .invalidToneControls: return L10n.text("无效的黑白场或鲜艳度参数")
        case .invalidAtmosphere: return L10n.text("无效的清晰度或去朦胧参数")
        case .invalidHSL: return L10n.text("无效的 HSL 参数")
        case .invalidGeometry: return L10n.text("无效的几何参数")
        case .invalidPhotoEffects: return L10n.text("无效的暗角或颗粒参数")
        case .invalidWaveletDenoise: return L10n.text("无效或不可用的降噪参数")
        case .invalidChromaDenoise: return L10n.text("无效或不可用的色度降噪模式")
        case .invalidRawNoiseReduction: return L10n.text("无效的 RAW 降噪档位")
        case .invalidWhiteBalance: return L10n.text("无效的白平衡参数")
        case .invalidCameraCalibration: return L10n.text("无效的相机校准参数")
        case .invalidPointColor, .invalidSelectiveColor, .invalidBwMixer:
            return L10n.text("无效的色彩调整参数")
        case .invalidSharpenV2: return L10n.text("无效的锐化参数")
        case .invalidFilmOptics: return L10n.text("无效的光学效果参数")
        case .invalidOpticalDiffusion: return L10n.text("无效的物理柔光镜参数")
        case .invalidFilmEmulsion: return L10n.text("无效的胶片显影参数")
        case .invalidLensCorrection: return L10n.text("无效或不可用的镜头校正设置")
        case .invalidLocalMasks: return L10n.text("无效的局部蒙版参数")
        case .invalidSpotHeal: return L10n.text("无效的污点修复参数")
        }
    }

    private func applyProcessingOnly(_ identity: ProcessingIdentity, aiDenoiseMode: AIDenoiseMode? = nil) throws {
        paramChannel.invalidate()
        let json = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: identity.version, aiDenoiseMode: aiDenoiseMode)
        guard json.withCString({ sony2fuji_apply_params(session, $0) }) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("不支持此处理版本，原有记录未被覆盖。"))
        }
    }

    var inputProfileDirectory: URL = CameraInputProfileStore.directory

    private func resolveInputProfile(for settings: Adjustments, isRaster: Bool, isExport: Bool) throws -> (path: String?, include: Bool) {
        guard !isRaster, !settings.isHDREditing, settings.processing.version == 4,
              let profile = settings.inputProfile, profile.isValid else {
            return (nil, false)
        }
        switch profile.source {
        case .dngEmbedded:
            return (nil, true)
        case .dcpFile:
            do {
                let url = try CameraInputProfileStore.verifiedURL(for: profile, in: inputProfileDirectory)
                return (url.path, true)
            } catch let error as CameraInputProfileStoreError {
                if isExport {
                    throw RenderError.failed(error.localizedMessage)
                }
                return (nil, false)
            } catch {
                if isExport {
                    throw RenderError.failed(CameraInputProfileStoreError.missingProfile.localizedMessage)
                }
                return (nil, false)
            }
        }
    }

    private func encodeSessionSnapshot(_ settings: Adjustments, isRaster: Bool, lut: URL?, includeDenoise: Bool,
                                       aiDenoiseBlend: Double? = nil,
                                       outputSharpening: OutputSharpening = .off,
                                       outputFormat: ExportFormat? = nil,
                                       tiffCompression: TiffCompression = .deflate,
                                       exportColorSpace: ExportColorSpace = .sRGB,
                                       isExport: Bool = false) throws -> RFB1Snapshot {
        let resolvedProfile = try resolveInputProfile(for: settings, isRaster: isRaster, isExport: isExport)
        do {
            return try RFB1Snapshot.sdr(
                settings,
                isRaster: isRaster,
                lutPath: lut?.path,
                includeDenoise: includeDenoise,
                aiDenoiseBlend: aiDenoiseBlend,
                outputSharpening: outputSharpening,
                outputFormat: outputFormat,
                tiffCompression: tiffCompression,
                exportColorSpace: exportColorSpace,
                inputProfilePath: resolvedProfile.path,
                includeInputProfile: resolvedProfile.include
            )
        } catch {
            throw RenderError.processing(SONY2FUJI_STATUS_INVALID_ARGUMENT)
        }
    }

    private func encodeSessionState(_ settings: Adjustments, isRaster: Bool, lut: URL?, includeDenoise: Bool,
                                    aiDenoiseBlend: Double? = nil,
                                    outputSharpening: OutputSharpening = .off,
                                    outputFormat: ExportFormat? = nil,
                                    tiffCompression: TiffCompression = .deflate,
                                    exportColorSpace: ExportColorSpace = .sRGB,
                                    isExport: Bool = false) throws -> String {
        let resolvedProfile = try resolveInputProfile(for: settings, isRaster: isRaster, isExport: isExport)
        do {
            return try settings.sdrSessionStateJSON(
                isRaster: isRaster,
                lutPath: lut?.path,
                includeDenoise: includeDenoise,
                aiDenoiseBlend: aiDenoiseBlend,
                outputSharpening: outputSharpening,
                outputFormat: outputFormat,
                tiffCompression: tiffCompression,
                exportColorSpace: exportColorSpace,
                inputProfilePath: resolvedProfile.path,
                includeInputProfile: resolvedProfile.include
            )
        } catch let error as CanonicalEditRecipeError {
            throw RenderError.failed(validationMessage(for: error))
        } catch is EncodingError {
            throw RenderError.processing(SONY2FUJI_STATUS_INVALID_ARGUMENT)
        }
    }

    static func validateAIInput(_ url: URL, settings: Adjustments) throws {
        if settings.isHDREditing {
            guard hdrCameraAIAvailable,
                  isHDRCameraAICandidate(info: try HDRSourceInfo.probeRAW(url, processing: settings.processing.core), settings: settings) else {
                throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
            }
            guard resolvedAIModelDirectory != nil else {
                throw RenderError.aiFailed(L10n.text(aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
            }
            return
        }
        guard !isRasterInput(url) else { throw RenderError.failed(L10n.text("AI 降噪仅支持 RAW 照片。")) }
        guard !isNormalX3f(url, settings: settings) else {
            throw RenderError.failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
        }
        guard aiAvailable else { throw RenderError.aiFailed(L10n.text("此构建未安装 AI 降噪模型。")) }
        guard aiHardwareAvailable else {
            throw RenderError.aiFailed(L10n.text("AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。"))
        }
        guard resolvedAIModelDirectory != nil else {
            throw RenderError.aiFailed(L10n.text(aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
        }
    }

    static func isHDRCameraAICandidate(info: HDRSourceInfo?, settings: Adjustments) -> Bool {
        info?.supportsBayerDevelopment == true &&
            settings.hdr?.cameraDevelopmentSettings.fbddLevel == 0 && settings.hdr?.cameraDevelopmentSettings.cameraProfile == nil
    }

    private func configureAI(enabled: Bool) throws {
        if enabled {
            if !Self.aiAvailable {
                throw RenderError.aiFailed(L10n.text("此构建未安装 AI 降噪模型。"))
            }
            if !Self.aiHardwareAvailable {
                throw RenderError.aiFailed(L10n.text("AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。"))
            }
            if aiModelDirectory == nil {
                throw RenderError.aiFailed(L10n.text(Self.aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
            }
        }
        var config = sony2fuji_ai_denoise_config()
        config.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION
        config.struct_size = UInt32(MemoryLayout<sony2fuji_ai_denoise_config>.size)
        config.enabled = enabled ? 1 : 0
        config.backend = aiBackend
        let status = (aiModelDirectory?.path ?? "").withCString { model in
            aiCacheDirectory.path.withCString { cache in
                config.model_directory = model; config.cache_directory = cache
                return sony2fuji_session_set_ai_denoise(session, &config)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
    }

    private func aiError(_ status: sony2fuji_status) -> RenderError {
        if status == SONY2FUJI_STATUS_CANCELLED { return .aiCancelled }
        let detail = String(cString: sony2fuji_session_get_ai_error(session))
        let message = detail.isEmpty ? String(cString: sony2fuji_status_message(status)) : detail
        if status == SONY2FUJI_STATUS_AI_NOT_READY {
            return .aiNotReady(L10n.text("请先完成此照片的 AI 降噪，再预览或导出。") + "\n" + message)
        }
        return .aiFailed(L10n.format("AI 降噪失败：%@", message))
    }

    private func withHDRCameraAI<T>(_ url: URL, settings: Adjustments, info: HDRSourceInfo?,
                                   operation: (String?) throws -> T) throws -> T {
        guard settings.hdrCameraAIEnabled else { return try operation(nil) }
        guard Self.hdrCameraAIAvailable, Self.isHDRCameraAICandidate(info: info, settings: settings) else {
            throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
        }
        try applyProcessingOnly(settings.processing, aiDenoiseMode: settings.aiDenoiseMode)
        try configureAI(enabled: true)
        do { return try operation(HDRImage.cameraAIKey(url, session: session)) }
        catch let error as HDRNativeError where error.reason == UInt32(SONY2FUJI_HDR_REASON_CAMERA_AI) {
            throw aiError(error.status)
        }
    }

    func prepareAI(_ url: URL, settings: Adjustments, progress: AIPreparation) throws {
        guard !progress.isCancelled else { throw RenderError.aiCancelled }
        if settings.isHDREditing {
            guard Self.hdrCameraAIAvailable,
                  Self.isHDRCameraAICandidate(info: try HDRSourceInfo.probeRAW(url, processing: settings.processing.core), settings: settings) else {
                throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
            }
            try applyProcessingOnly(settings.processing, aiDenoiseMode: settings.aiDenoiseMode)
            try configureAI(enabled: true)
            let context = Unmanaged.passUnretained(progress).toOpaque()
            _ = sony2fuji_session_set_cancellation_callback(session, { context in
                guard let context else { return 0 }
                return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue().isCancelled ? 1 : 0
            }, context)
            defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
            let status = url.path.withCString { path in
                sony2fuji_hdr_prepare_camera_raw_ai(session, path, { context, phase, done, total in
                    guard let context else { return 0 }
                    return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue()
                        .report(phase: Int(phase), completed: done, total: total)
                }, context, nil)
            }
            guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
            guard !progress.isCancelled else { throw RenderError.aiCancelled }
            return
        }
        guard !Self.isRasterInput(url) else { throw RenderError.failed(L10n.text("AI 降噪仅支持 RAW 照片。")) }
        guard !Self.isNormalX3f(url, settings: settings) else {
            throw RenderError.failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
        }
        let editStateJSON = try encodeSessionState(settings, isRaster: false, lut: nil, includeDenoise: false)
        try configureAI(enabled: true)
        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.intent = SONY2FUJI_INTENT_FINAL
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        options.output_target = SONY2FUJI_TARGET_BUFFER
        options.output_format = SONY2FUJI_OUTPUT_RGBA8
        options.jpeg_quality = 95
        let context = Unmanaged.passUnretained(progress).toOpaque()
        let status = url.path.withCString { path in
            options.input_path = path
            paramChannel.invalidate()
            return editStateJSON.withCString { json in
                sony2fuji_session_prepare_ai_json(session, &options, json, { context, phase, done, total in
                    guard let context else { return 0 }
                    return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue()
                        .report(phase: Int(phase), completed: done, total: total)
                }, context)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
        guard !progress.isCancelled else { throw RenderError.aiCancelled }
    }

    func autoExposure(_ url: URL, settings: Adjustments) throws -> Double {
        if let hdr = settings.hdr, hdr.mode == .hdr {
            guard gpuMode != SONY2FUJI_GPU_FORCE else {
                throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                    reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
            }
            let info = settings.hdrCameraAIEnabled ? try HDRSourceInfo.probeRAW(url, processing: settings.processing.core) : nil
            return try withHDRCameraAI(url, settings: settings, info: info) { key in
                try hdrSources.autoExposure(url, settings: hdr, proRAWDecodeVersion: settings.proRAWDecodeVersion,
                    session: session, lensDatabase: lensDatabaseURL, cameraAIKey: key, processing: settings.processing.core,
                    rawDetail: settings.rawDetail)
            }
        }
        let isRaster = Self.isRasterInput(url)
        let activeSettings = isRaster ? settings.resolvedForRaster : settings
        let blend = (!isRaster && activeSettings.aiDenoiseEnabled) ? (activeSettings.aiDenoiseStrength / 100.0) : 1.0
        let editStateJSON = try encodeSessionState(activeSettings, isRaster: isRaster, lut: nil,
                                                   includeDenoise: false, aiDenoiseBlend: blend)
        try configureAI(enabled: !isRaster && activeSettings.aiDenoiseEnabled)
        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.output_target = SONY2FUJI_TARGET_BUFFER
        options.output_format = SONY2FUJI_OUTPUT_RGBA8
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        // 栅格测光仅采样有限像素，HDR 双图解码前也需限制尺寸。
        if isRaster {
            options.intent = SONY2FUJI_INTENT_PREVIEW
            options.preview_long_edge = 1280
        } else {
            options.intent = SONY2FUJI_INTENT_FINAL
        }
        var ev: Float = 0
        let status = try withInput(url, options: &options) { input in
            paramChannel.invalidate()
            return editStateJSON.withCString { json in
                sony2fuji_session_estimate_auto_exposure_json(session, &input, json, &ev)
            }
        }
        if status == SONY2FUJI_STATUS_AI_NOT_READY { throw aiError(status) }
        if status == SONY2FUJI_STATUS_UNSUPPORTED,
           sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU {
            throw RenderError.processing(status, session: session)
        }
        if !isRaster && activeSettings.masterRecipe != nil && status == SONY2FUJI_STATUS_UNSUPPORTED {
            throw RenderError.failed(L10n.text("此 RAW 无法解析拍摄白平衡，不能应用配方色调。"))
        }
        guard status == SONY2FUJI_STATUS_OK else { throw RenderError.failed(L10n.format("无法自动调整曝光：%@", String(describing: String(cString: sony2fuji_status_message(status))))) }
        return Double(ev)
    }

    private final class CancellationProbe: @unchecked Sendable {
        let shouldCancel: () -> Bool
        init(_ shouldCancel: @escaping () -> Bool) { self.shouldCancel = shouldCancel }
    }

    /// 批量导出 Stage 1 预解码：使用与 `render(..., output:)` 一致的显影会话参数预热
    /// 本引擎的 RAW 缓存或栅格显示缓存，使 Stage 2 直接命中已解码帧，避免二次解码。
    /// 非取消错误留给 Stage 2 `render()` 产出权威错误诊断。
    func predecodeForBatch(_ url: URL, settings: Adjustments, exportFormat: ExportFormat? = nil,
                           shouldCancel: (() -> Bool)? = nil) throws {
        if shouldCancel?() == true { throw RenderError.aiCancelled }
        guard !settings.isHDREditing else { return }
        if let exportFormat, exportFormat.requiresHDR { return }

        if Self.isRasterInput(url) {
            do {
                let key = try RawWhiteBalanceCacheKey(url)
                if displayCache?.key != key || displayCache?.edge != nil {
                    displayCache = (key, nil, try DisplayImage(url, edge: nil, sources: hdrSources))
                }
            } catch {
                if shouldCancel?() == true { throw RenderError.aiCancelled }
            }
            return
        }

        let activeSettings = settings
        guard !activeSettings.aiDenoiseEnabled || !Self.isNormalX3f(url, settings: activeSettings) else {
            return
        }
        let editStateJSON: String
        do {
            let aiBlend = activeSettings.aiDenoiseEnabled ? (activeSettings.aiDenoiseStrength / 100.0) : 1.0
            editStateJSON = try encodeSessionState(
                activeSettings,
                isRaster: false,
                lut: nil,
                includeDenoise: true,
                aiDenoiseBlend: aiBlend
            )
            try configureAI(enabled: activeSettings.aiDenoiseEnabled)
        } catch {
            if shouldCancel?() == true { throw RenderError.aiCancelled }
            return
        }

        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.intent = SONY2FUJI_INTENT_FINAL
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        options.output_target = SONY2FUJI_TARGET_BUFFER
        options.output_format = SONY2FUJI_OUTPUT_RGBA8
        options.jpeg_quality = 95

        let probe = shouldCancel.map(CancellationProbe.init)
        if let probe {
            let context = Unmanaged.passUnretained(probe).toOpaque()
            _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
                guard let pointer else { return 0 }
                return Unmanaged<CancellationProbe>.fromOpaque(pointer).takeUnretainedValue().shouldCancel() ? 1 : 0
            }, context)
        }
        defer {
            if probe != nil {
                _ = sony2fuji_session_set_cancellation_callback(session, nil, nil)
            }
        }

        var ev: Float = 0
        let status = url.path.withCString { path in
            options.input_path = path
            paramChannel.invalidate()
            return editStateJSON.withCString { json in
                sony2fuji_session_estimate_auto_exposure_json(session, &options, json, &ev)
            }
        }
        if status == SONY2FUJI_STATUS_CANCELLED || shouldCancel?() == true {
            throw RenderError.aiCancelled
        }
    }

    func resolvedRenderSettings(_ url: URL, settings: Adjustments) throws -> ResolvedRenderSettings {
        if Self.isRasterInput(url) {
            // 批量可混合两类输入；相机专属状态不解释成普通图像的 RGB 白平衡或镜头参数。
            return ResolvedRenderSettings(settings: settings.resolvedForRaster, whiteBalance: nil)
        }
        guard settings.masterRecipe != nil else {
            return ResolvedRenderSettings(settings: settings, whiteBalance: nil)
        }
        var settings = settings
        var req = sony2fuji_recipe_wb_request()
        req.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION
        req.struct_size = UInt32(MemoryLayout<sony2fuji_recipe_wb_request>.size)
        req.processing_version = settings.processing.core
        req.x3f_mode = settings.x3fMode.core
        req.exposure_mode = settings.exposureMode.core
        req.recipe_active = 1
        req.recipe_strength = Float(settings.strength)
        req.custom_wb = settings.usesAsShotWhiteBalance ? 0 : 1
        req.temperature = Float(settings.temperature)
        req.tint = Float(settings.tint)
        var res = sony2fuji_recipe_wb_result()
        let status = url.path.withCString { pathPtr -> sony2fuji_status in
            req.input_path = pathPtr
            return sony2fuji_session_resolve_recipe_wb(session, &req, &res)
        }
        if status == SONY2FUJI_STATUS_UNSUPPORTED {
            throw RenderError.failed(L10n.text("此 RAW 无法解析拍摄白平衡，不能应用配方色调。"))
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw RenderError.processing(status, input: url, look: nil, output: nil)
        }
        if res.camera_calibrated != 0 {
            settings.resolveWhiteBalance(
                WhiteBalance(temperature: Double(res.camera_temperature), tint: Double(res.camera_tint))
            )
        }
        let whiteBalance = ResolvedNativeWhiteBalance(
            wbMode: res.wb_mode,
            temperature: res.wb_mode == SONY2FUJI_WB_TEMPERATURE ? res.temperature : 6500,
            tint: res.wb_mode == SONY2FUJI_WB_TEMPERATURE ? res.tint : 0
        )
        return ResolvedRenderSettings(settings: settings, whiteBalance: whiteBalance)
    }

    func resolvedSettings(_ url: URL, settings: Adjustments) throws -> Adjustments {
        try resolvedRenderSettings(url, settings: settings).settings
    }

    private func photoRenderPlan(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, output: URL?,
                                 interactive: Bool, exportLongEdge: Int?, viewportPreview: Bool,
                                 referenceLongEdge: Int? = nil,
                                 exportFormat: ExportFormat? = nil,
                                 outputSharpening: OutputSharpening = .off,
                                 tiffCompression: TiffCompression = .deflate,
                                 exportColorSpace: ExportColorSpace = .sRGB) throws -> (settings: Adjustments, options: sony2fuji_render_options_v1, editStateJSON: String) {
        if let exportLongEdge, !(1...65535).contains(exportLongEdge) {
            throw RenderError.failed(L10n.text("导出长边必须为 1-65535 像素。"))
        }
        let isRaster = Self.isRasterInput(url)
        let activeSettings = isRaster ? settings.resolvedForRaster : settings
        if activeSettings.aiDenoiseEnabled && isRaster {
            throw RenderError.failed(L10n.text("AI 降噪仅支持 RAW 照片。"))
        }
        if activeSettings.aiDenoiseEnabled && Self.isNormalX3f(url, settings: activeSettings) {
            throw RenderError.failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
        }
        let resolvedFormat = exportFormat ?? output.map { ExportFormat.forOutput($0) }
        let effectiveSharpening: OutputSharpening = (output != nil && resolvedFormat != .renderedDNG)
            ? outputSharpening : .off
        let effectiveCompression: TiffCompression = (output != nil && resolvedFormat == .tiff)
            ? tiffCompression : .deflate
        let effectiveColorSpace: ExportColorSpace = (output != nil && (resolvedFormat?.supportsExportColorSpace ?? true))
            ? exportColorSpace : .sRGB
        let aiBlend = activeSettings.aiDenoiseEnabled ? (activeSettings.aiDenoiseStrength / 100.0) : 1.0
        let editStateJSON = try encodeSessionState(activeSettings, isRaster: isRaster, lut: lut,
                                                   includeDenoise: true, aiDenoiseBlend: aiBlend,
                                                   outputSharpening: effectiveSharpening,
                                                   outputFormat: output == nil ? nil : resolvedFormat,
                                                   tiffCompression: effectiveCompression,
                                                   exportColorSpace: effectiveColorSpace,
                                                   isExport: output != nil)
        try configureAI(enabled: activeSettings.aiDenoiseEnabled)
        if activeSettings.lensSettings.isEnabled {
            try ensureDefaultLensDatabaseConfigured()
        }
        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.intent = edge == nil ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        if output != nil, let exportLongEdge {
            options.intent = SONY2FUJI_INTENT_FINAL
            options.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE
            options.long_edge = UInt32(exportLongEdge)
        }
        // Q8：中性参考帧只按长边上限降采样、绝不放大（SIZE_LIMIT_LONG_EDGE），
        // 但它仍是编辑器内部预览对照帧（output == nil），使用 PREVIEW 意图（preview_long_edge = 0、
        // interactive_preview = 0、viewport_preview = 0），避免核心层在 >10.67 MP 原片
        // 渲染结束后清空 rawCache / rawProcessor / Metal GPU 纹理导致紧随其后的 neutral/result 重复全尺寸解码。
        if edge == nil, let referenceLongEdge {
            guard output == nil, (1...65535).contains(referenceLongEdge) else {
                throw RenderError.failed(L10n.text("导出长边必须为 1-65535 像素。"))
            }
            options.intent = SONY2FUJI_INTENT_PREVIEW
            options.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE
            options.long_edge = UInt32(referenceLongEdge)
        }
        if let edge { options.preview_long_edge = UInt32(edge) }
        // Core enforces full-resolution RAW decode whenever geometry/atmosphere is active
        // while keeping the WB matrix shortcut on warm full-res RAW caches.
        options.interactive_preview = interactive && output == nil ? 1 : 0
        options.viewport_preview = viewportPreview && edge != nil && output == nil ? 1 : 0
        options.output_target = output == nil ? SONY2FUJI_TARGET_BUFFER : SONY2FUJI_TARGET_FILE
        if let output {
            let format = resolvedFormat ?? ExportFormat.forOutput(output)
            guard let nativeFormat = format.nativeFormat else { throw RenderError.failed(format.hdrRequiredMessage) }
            options.output_format = nativeFormat
        } else {
            options.output_format = SONY2FUJI_OUTPUT_RGBA8
        }
        options.jpeg_quality = 95
        return (activeSettings, options, editStateJSON)
    }

    func sampleHSL(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, interactive: Bool,
                   revision: HSLTargetRevision, point: CGPoint) throws -> HSLTargetSample {
        if settings.isHDREditing {
            guard gpuMode != SONY2FUJI_GPU_FORCE else {
                throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                    reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
            }
            guard let session, let record = settings.hdr,
                  let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: settings.processing.core) else {
                throw HDRSettings.ModeError.unsupportedSource
            }
            if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(settings.proRAWDecodeVersion) }
            let previewEdge = edge ?? 2000
            let source = try withHDRCameraAI(url, settings: settings, info: info) { key in
                try hdrSources.preview(url, info: info, longEdge: previewEdge, session: session,
                    camera: record.cameraDevelopmentSettings, lensDatabase: lensDatabaseURL, cameraAIKey: key,
                    rawDetail: settings.rawDetail)
            }
            var options = try HDRImage.makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: previewEdge)
            if interactive {
                let snapshot: RFB1Snapshot
                do {
                    snapshot = try RFB1Snapshot.hdr(record)
                } catch {
                    throw HDRNativeError.invalidSettings
                }
                let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
                guard applyStatus == SONY2FUJI_STATUS_OK else {
                    throw HDRNativeError(status: applyStatus, reason: 0, field: 0)
                }
                return source.withPair {
                    HSLTargetSample.captureCommitted(session: session, pair: $0, options: &options,
                                                     revision: revision, x: point.x, y: point.y)
                }
            }
            paramChannel.invalidate()
            let editStateJSON = try HDRImage.hdrEditStateJSON(settings: record)
            return source.withPair {
                HSLTargetSample.capture(session: session, pair: $0, options: &options, editStateJSON: editStateJSON,
                                        revision: revision, x: point.x, y: point.y)
            }
        }
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: edge, output: nil,
            interactive: interactive, exportLongEdge: nil, viewportPreview: edge != nil)
        var options = plan.options
        var sample: HSLTargetSample?
        let hasAnalog = plan.settings.opticalDiffusionSettings.enabled || plan.settings.filmEmulsionSettings.enabled
        if interactive && !hasAnalog {
            let isRaster = Self.isRasterInput(url)
            let aiBlend = plan.settings.aiDenoiseEnabled ? (plan.settings.aiDenoiseStrength / 100.0) : 1.0
            let snapshot = try encodeSessionSnapshot(plan.settings, isRaster: isRaster, lut: lut,
                                                     includeDenoise: true, aiDenoiseBlend: aiBlend)
            _ = try withInput(url, options: &options) { input in
                guard let session else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
                let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
                guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                sample = HSLTargetSample.captureCommitted(session: session, options: &input,
                    revision: revision, x: point.x, y: point.y)
                return SONY2FUJI_STATUS_OK
            }
        } else {
            _ = try withInput(url, options: &options) { input in
                if let session {
                    paramChannel.invalidate()
                    sample = HSLTargetSample.capture(session: session, options: &input, editStateJSON: plan.editStateJSON,
                        revision: revision, x: point.x, y: point.y)
                }
                return SONY2FUJI_STATUS_OK
            }
        }
        guard let sample else { throw RenderError.failed(L10n.text("无法创建处理会话")) }
        return sample
    }

    struct WBProbeSample {
        let availability: sony2fuji_wb_probe_availability
        let temperature: Double
        let tint: Double
        let validPixelCount: Int
    }

    /// `probeEdge` 是整张图此刻的显示长边：核心按它把 3x3 吸管窗口换算成屏幕上同样大小的一块。
    /// 渲染计划和栅格解码仍按 `edge` 复用当前预览，只在交给核心前改写取样尺寸；栅格因此仍在已解码的预览图上取样。
    func sampleWBProbe(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, probeEdge: Int? = nil,
                       interactive: Bool, point: CGPoint) throws -> WBProbeSample {
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: edge, output: nil,
            interactive: interactive, exportLongEdge: nil, viewportPreview: edge != nil)
        var options = plan.options
        var query = sony2fuji_wb_probe_query()
        query.version = UInt32(SONY2FUJI_WB_PROBE_VERSION)
        query.struct_size = UInt32(MemoryLayout<sony2fuji_wb_probe_query>.size)
        query.norm_x = Float(point.x)
        query.norm_y = Float(point.y)
        query.window_size = 3
        query.reserved = 0
        var result = sony2fuji_wb_probe_result()
        result.version = UInt32(SONY2FUJI_WB_PROBE_VERSION)
        result.struct_size = UInt32(MemoryLayout<sony2fuji_wb_probe_result>.size)
        let status = try withInput(url, options: &options) { input in
            guard let session else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            paramChannel.invalidate()
            if let probeEdge, input.intent == SONY2FUJI_INTENT_PREVIEW {
                input.preview_long_edge = UInt32(min(65535, max(1, probeEdge)))
            }
            return plan.editStateJSON.withCString { json in
                sony2fuji_session_sample_wb_probe_json(session, &input, json, &query, &result)
            }
        }
        if status == SONY2FUJI_STATUS_AI_NOT_READY { throw aiError(status) }
        if !Self.isRasterInput(url) && plan.settings.masterRecipe != nil && status == SONY2FUJI_STATUS_UNSUPPORTED &&
            sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE {
            throw RenderError.failed(L10n.text("此 RAW 无法解析拍摄白平衡，不能应用配方色调。"))
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw RenderError.processing(status, input: url, look: lut, output: nil, session: session)
        }
        return WBProbeSample(
            availability: result.availability,
            temperature: Double(result.temperature),
            tint: Double(result.tint),
            validPixelCount: Int(result.valid_pixel_count)
        )
    }

    func renderMaskOverlay(
        _ url: URL,
        settings: Adjustments,
        lut: URL?,
        edge: Int?,
        layerIndex: Int32,
        layerID: String?,
        opacity: Float = 0.55,
        interactive: Bool = false
    ) throws -> CGImage? {
        guard !settings.isHDREditing, !settings.localMaskSettings.isEmpty else { return nil }
        let plan = try photoRenderPlan(
            url,
            settings: settings,
            lut: lut,
            edge: edge,
            output: nil,
            interactive: interactive,
            exportLongEdge: nil,
            viewportPreview: edge != nil
        )
        var options = plan.options
        let isRaster = Self.isRasterInput(url)
        let aiBlend = plan.settings.aiDenoiseEnabled ? (plan.settings.aiDenoiseStrength / 100.0) : 1.0
        // RFB1 不携带 Analog 字段，完整快照提交会清空会话里的柔光/胶片状态；
        // 与预览路径一致，启用 Analog 时改走 JSON 通道，叠层才能看到 Hook 1 之后的像素。
        let hasAnalog = plan.settings.opticalDiffusionSettings.enabled || plan.settings.filmEmulsionSettings.enabled
        let snapshot: RFB1Snapshot? = hasAnalog ? nil : try encodeSessionSnapshot(
            plan.settings,
            isRaster: isRaster,
            lut: lut,
            includeDenoise: true,
            aiDenoiseBlend: aiBlend
        )
        let overlayOptions = MaskOverlayRenderOptions(
            layerIndex: layerIndex,
            layerID: layerID,
            opacity: opacity,
            tintR: 1.0,
            tintG: 0.15,
            tintB: 0.75,
            applyGeometry: true
        )
        var renderedImage: CGImage?
        var renderError: Error?
        let status = try withInput(url, options: &options) { inputOptions in
            guard let session else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            let applyStatus: sony2fuji_status
            if let snapshot {
                applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
            } else {
                paramChannel.invalidate()
                applyStatus = plan.editStateJSON.withCString { sony2fuji_apply_params_json(session, $0) }
            }
            guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
            do {
                renderedImage = try CoreMaskOverlayBackend.renderOverlay(
                    session: session,
                    renderOptions: inputOptions,
                    overlayOptions: overlayOptions
                ).image
                return SONY2FUJI_STATUS_OK
            } catch {
                renderError = error
                return SONY2FUJI_STATUS_PROCESSING_ERROR
            }
        }
        if let renderError { throw renderError }
        guard status == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(status, url: url, settings: plan.settings, lut: lut, output: nil)
        }
        return renderedImage
    }

    func sampleStage4Range(
        _ url: URL,
        settings: Adjustments,
        edge: Int?,
        outputPoint: CGPoint
    ) throws -> Stage4RangeSample? {
        guard !settings.isHDREditing else { return nil }
        let plan = try photoRenderPlan(
            url,
            settings: settings,
            lut: nil,
            edge: edge,
            output: nil,
            interactive: false,
            exportLongEdge: nil,
            viewportPreview: edge != nil
        )
        var options = plan.options
        let isRaster = Self.isRasterInput(url)
        var sampled: Stage4RangeSample?
        var sampleError: Error?
        let status = try withInput(url, options: &options) { inputOptions in
            guard let session else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            paramChannel.invalidate()
            var opts = inputOptions
            do {
                sampled = try CoreLocalMaskRangeSampler.sample(
                    session: session,
                    options: &opts,
                    settings: plan.settings,
                    isRaster: isRaster,
                    includeDenoise: true,
                    outputX: Double(outputPoint.x),
                    outputY: Double(outputPoint.y)
                )
                return SONY2FUJI_STATUS_OK
            } catch {
                sampleError = error
                return SONY2FUJI_STATUS_PROCESSING_ERROR
            }
        }
        if let sampleError { throw sampleError }
        guard status == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(status, url: url, settings: plan.settings, lut: nil, output: nil)
        }
        return sampled
    }

    func migrateProcessing(_ url: URL, settings: Adjustments, lut: URL?,
                           cancellation: ProcessingMigrationCancellation) throws -> ProcessingMigrationOutcome {
        guard !settings.isHDREditing, !settings.activeAIDenoise, settings.masterRecipeID == nil else {
            throw RenderError.failed(L10n.text("此照片的调整保留原处理版本。"))
        }
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: nil, output: nil,
            interactive: false, exportLongEdge: nil, viewportPreview: false)
        var options = plan.options
        let context = Unmanaged.passUnretained(cancellation).toOpaque()
        _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
            guard let pointer else { return 0 }
            return Unmanaged<ProcessingMigrationCancellation>.fromOpaque(pointer).takeUnretainedValue().isCancelled ? 1 : 0
        }, context)
        defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
        var native = sony2fuji_processing_migration_result()
        let status = try withInput(url, options: &options) { input in
            paramChannel.invalidate()
            return plan.editStateJSON.withCString { json in
                sony2fuji_session_migrate_processing_json(session, &input, json, &native)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            if status == SONY2FUJI_STATUS_UNSUPPORTED,
               sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU {
                throw RenderError.processing(status, session: session)
            }
            throw RenderError.failed(String(cString: sony2fuji_status_message(status)))
        }
        return ProcessingMigrationOutcome(native)
    }

    private static func metalIOSurfaceSupported(gpuMode: sony2fuji_gpu_mode) -> Bool {
        guard gpuMode != SONY2FUJI_GPU_OFF else { return false }
        var caps = sony2fuji_gpu_surface_caps_v1()
        caps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION
        caps.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_surface_caps_v1>.size)
        guard sony2fuji_gpu_query_surface_caps(UInt32(gpuMode.rawValue), &caps) == SONY2FUJI_STATUS_OK else {
            return false
        }
        return (caps.supported_surface_kinds & (1 << SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE.rawValue)) != 0
    }

    private static func scaleEdgeHalfUp(_ src: Int, num: Int, den: Int) -> Int? {
        guard src > 0, num > 0, den > 0 else { return nil }
        let scaled = (UInt64(src) * UInt64(num) + UInt64(den / 2)) / UInt64(den)
        guard scaled <= UInt64(Int.max) else { return nil }
        return max(1, Int(scaled))
    }

    private func dimensionKeys(for url: URL, settings: Adjustments, edge: Int?, referenceLongEdge: Int?, viewportPreview: Bool) -> (dim: SurfaceDimensionKey, native: NativeGeometryKey)? {
        guard let fileKey = try? RawWhiteBalanceCacheKey(url) else { return nil }
        let geomSig = "\(settings.geometrySettings)|\(settings.lensSettings)|\(settings.x3fMode)"
        let dim = SurfaceDimensionKey(
            path: fileKey.file.path,
            modified: fileKey.modified,
            size: fileKey.size,
            fileNumber: fileKey.fileNumber,
            geometrySignature: geomSig,
            edge: edge,
            referenceLongEdge: referenceLongEdge,
            viewportPreview: viewportPreview
        )
        let native = NativeGeometryKey(
            path: fileKey.file.path,
            modified: fileKey.modified,
            size: fileKey.size,
            fileNumber: fileKey.fileNumber,
            geometrySignature: geomSig
        )
        return (dim, native)
    }

    private func probeHeaderNativeSize(for url: URL, settings: Adjustments) -> (width: Int, height: Int)? {
        guard !settings.lensSettings.isEnabled, !Self.isX3fInput(url) else { return nil }
        guard let source = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
              let props = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
              let rawW = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
              let rawH = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
              rawW > 0, rawH > 0 else {
            return nil
        }
        let orientation = (props[kCGImagePropertyOrientation] as? NSNumber)?.intValue ?? 1
        let oriented = (5...8).contains(orientation)
            ? CGSize(width: rawH, height: rawW)
            : CGSize(width: rawW, height: rawH)
        guard let native = try? hdrNativeGeometrySize(oriented, geometry: settings.geometrySettings),
              native.width > 0, native.height > 0 else {
            return nil
        }
        return (Int(native.width), Int(native.height))
    }

    private func predictedSurfaceSize(for url: URL, settings: Adjustments, dimKey: SurfaceDimensionKey, nativeKey: NativeGeometryKey, isRaster: Bool, edge: Int?, referenceLongEdge: Int?) -> (width: Int, height: Int)? {
        if let exact = surfaceSizeCache[dimKey] {
            return exact
        }
        guard !isRaster else { return nil }
        let native: (width: Int, height: Int)
        if let cached = nativeGeometrySizeCache[nativeKey] {
            native = cached
        } else if (edge != nil || referenceLongEdge != nil),
                  let probed = probeHeaderNativeSize(for: url, settings: settings) {
            // 首帧预览用轻量头信息预测尺寸以直接走零拷贝 Metal IOSurface + GPU 直方图；
            // 若与 LibRaw 实际裁剪尺寸有偏差，core 会返回 UNSUPPORTED 并保留 rawCache 无痛回退 CPU 路径。
            native = probed
        } else {
            return nil
        }
        let maxEdge = max(native.width, native.height)
        guard maxEdge > 0 else { return nil }
        if let edge {
            guard let w = Self.scaleEdgeHalfUp(native.width, num: edge, den: maxEdge),
                  let h = Self.scaleEdgeHalfUp(native.height, num: edge, den: maxEdge) else {
                return nil
            }
            return (w, h)
        }
        if let ref = referenceLongEdge {
            if ref >= maxEdge { return native }
            guard let w = Self.scaleEdgeHalfUp(native.width, num: ref, den: maxEdge),
                  let h = Self.scaleEdgeHalfUp(native.height, num: ref, den: maxEdge) else {
                return nil
            }
            return (w, h)
        }
        return native
    }

    private func makeProcessingError(_ status: sony2fuji_status, url: URL, settings: Adjustments, lut: URL?, output: URL?) -> Error {
        let x3fError = String(cString: sony2fuji_session_x3f_error(session))
        if !x3fError.isEmpty {
            return RenderError.failed(L10n.format("无法正常显影 X3F：%@", x3fError))
        }
        if status == SONY2FUJI_STATUS_AI_NOT_READY ||
            (settings.aiDenoiseEnabled && sony2fuji_session_get_ai_error(session).pointee != 0) {
            return aiError(status)
        }
        if !Self.isRasterInput(url) && settings.masterRecipe != nil && status == SONY2FUJI_STATUS_UNSUPPORTED &&
            sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_NONE {
            return RenderError.failed(L10n.text("此 RAW 无法解析拍摄白平衡，不能应用配方色调。"))
        }
        return RenderError.processing(status, input: url, look: lut, output: output, session: session)
    }

    private static func wrapRGBABuffer(_ buffer: inout sony2fuji_buffer) throws -> CGImage {
        guard let pointer = buffer.data else { throw RenderError.failed(L10n.text("处理结果为空")) }
        let width = Int(buffer.width), height = Int(buffer.height)
        let bufferSize = buffer.size_bytes
        let strideBytes = Int(buffer.stride_bytes)
        let boxedBuffer = UnsafeMutablePointer<sony2fuji_buffer>.allocate(capacity: 1)
        boxedBuffer.initialize(to: buffer)
        buffer = sony2fuji_buffer()
        let data = Data(bytesNoCopy: pointer, count: bufferSize, deallocator: .custom { _, _ in
            sony2fuji_release_buffer(boxedBuffer)
            boxedBuffer.deallocate()
        })
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let bitmap = CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)
        guard let provider = CGDataProvider(data: data as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8,
                bitsPerPixel: 32, bytesPerRow: strideBytes, space: space,
                bitmapInfo: bitmap, provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
        else { throw RenderError.failed(L10n.text("无法显示处理结果")) }
        return image
    }

    /// `referenceLongEdge` 仅用于 `edge == nil` 的中性基准帧：使用 `PREVIEW` 意图
    /// （`preview_long_edge = 0`、`interactive_preview = 0`、`viewport_preview = 0`）加
    /// 「只降不放大」的 `SIZE_LIMIT_LONG_EDGE` 长边封顶（Q8），在 >10.67 MP 原片上保留核内 RAW 缓存；
    /// `edge != nil` 的按需预览不受影响。
    func render(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, output: URL? = nil, stageOutput: Bool = true, interactive: Bool = false, exportLongEdge: Int? = nil, viewportPreview: Bool = false, referenceLongEdge: Int? = nil, exportFormat: ExportFormat? = nil, outputSharpening: OutputSharpening = .off, tiffCompression: TiffCompression = .deflate, exportColorSpace: ExportColorSpace = .sRGB, includeStatistics: Bool = true, includeClipping: Bool = true) throws -> RenderedImage? {
        if settings.isHDREditing {
            return try renderHDR(url, settings: settings, edge: edge, output: output, longEdge: exportLongEdge,
                                 format: exportFormat, outputSharpening: outputSharpening, interactive: interactive)
        }
        if let exportFormat, exportFormat.requiresHDR {
            throw RenderError.failed(exportFormat.hdrRequiredMessage)
        }
        let resolvedFormat = exportFormat ?? output.map { ExportFormat.forOutput($0) }
        let effectiveSharpening: OutputSharpening = (output != nil && resolvedFormat != .renderedDNG) ? outputSharpening : .off
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: edge, output: output,
            interactive: interactive, exportLongEdge: exportLongEdge, viewportPreview: viewportPreview,
            referenceLongEdge: referenceLongEdge, exportFormat: resolvedFormat, outputSharpening: effectiveSharpening,
            tiffCompression: tiffCompression, exportColorSpace: exportColorSpace)
        var options = plan.options
        var buffer = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&buffer) }
        var stagingURL: URL?
        var destinationURL = output
        if let output, stageOutput, (resolvedFormat ?? ExportFormat.forOutput(output)) != .renderedDNG {
            // 核心层的覆盖保护检查的是真实输出；暂存重定向后它只会看到全新暂存文件，
            // 因此创建暂存前先在真实目标上复核「目标已存在且与原片/外观是同一路径或别名」，
            // 命中时映射到与核心一致的 INVALID_ARGUMENT 覆盖保护错误。
            try Self.rejectSourceOverwrite(output, input: url, look: lut)
            if let ip = plan.settings.inputProfile, ip.source == .dcpFile,
               let dcpURL = CameraInputProfileStore.resolveURLIfValid(for: ip, in: inputProfileDirectory) {
                try Self.rejectSourceOverwrite(output, input: dcpURL, look: nil)
            }
            let directory = output.deletingLastPathComponent()
            let suffix = output.pathExtension.isEmpty ? ExportFormat.forOutput(output).suffix : output.pathExtension
            let staging = directory.appendingPathComponent(".rawlab-\(UUID().uuidString).\(suffix)")
            stagingURL = staging
            destinationURL = staging
        }
        var cleanupStaging: URL? = stagingURL
        defer {
            if let cleanupStaging {
                try? FileManager.default.removeItem(at: cleanupStaging)
            }
        }
        let hasAnalog = plan.settings.opticalDiffusionSettings.enabled || plan.settings.filmEmulsionSettings.enabled
        let useBinaryChannel = interactive && output == nil && !hasAnalog
        let binarySnapshot: RFB1Snapshot? = useBinaryChannel
            ? try encodeSessionSnapshot(plan.settings, isRaster: Self.isRasterInput(url), lut: lut,
                                        includeDenoise: true,
                                        aiDenoiseBlend: plan.settings.aiDenoiseEnabled ? (plan.settings.aiDenoiseStrength / 100.0) : 1.0,
                                        outputSharpening: effectiveSharpening)
            : nil
        let raster = Self.isRasterInput(url)
        let dimKeys = output == nil ? dimensionKeys(for: url, settings: plan.settings, edge: edge, referenceLongEdge: referenceLongEdge, viewportPreview: viewportPreview) : nil

        if output == nil,
           usesDefaultStatisticsProvider,
           let dimKeys,
           Self.metalIOSurfaceSupported(gpuMode: gpuMode),
           let targetSize = predictedSurfaceSize(for: url, settings: plan.settings, dimKey: dimKeys.dim, nativeKey: dimKeys.native, isRaster: raster, edge: edge, referenceLongEdge: referenceLongEdge),
           let surfaceFrame = IOSurfaceDisplaySupport.makeSurfaceFrame(
               width: targetSize.width,
               height: targetSize.height,
               pixelFormatCode: IOSurfaceDisplaySupport.bgra8PixelFormatCode,
               corePixelFormat: SONY2FUJI_PIXEL_BGRA8.rawValue
           ) {
            var surfaceOptions = options
            surfaceOptions.output_target = SONY2FUJI_TARGET_GPU_SURFACE
            var surfaceDesc = sony2fuji_gpu_surface_desc_v1()
            surfaceDesc.version = UInt32(SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION)
            surfaceDesc.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_surface_desc_v1>.size)
            surfaceDesc.surface_kind = UInt32(SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE.rawValue)
            surfaceDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8.rawValue
            surfaceDesc.width = UInt32(surfaceFrame.width)
            surfaceDesc.height = UInt32(surfaceFrame.height)
            surfaceDesc.stride_bytes = UInt32(surfaceFrame.bytesPerRow)
            surfaceDesc.native_handle = Unmanaged.passUnretained(surfaceFrame.surface).toOpaque()

            var nativeStats = sony2fuji_image_stats_result_v1()
            nativeStats.version = UInt32(SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION)
            nativeStats.struct_size = UInt32(MemoryLayout<sony2fuji_image_stats_result_v1>.size)
            nativeStats.flags = UInt32(SONY2FUJI_STATS_HISTOGRAM.rawValue) |
                (includeClipping ? UInt32(SONY2FUJI_STATS_CLIPPING.rawValue) : 0)
            defer { sony2fuji_release_buffer(&nativeStats.clipping_mask) }

            let surfaceStatus = try withInput(url, options: &surfaceOptions) { inputOptions in
                if let binarySnapshot, let session {
                    let applyStatus = paramChannel.apply(binarySnapshot) { ptr, count in
                        sony2fuji_apply_params_binary(session, ptr, count)
                    }
                    guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                    if includeStatistics {
                        return sony2fuji_session_render_surface_committed(session, &inputOptions, &surfaceDesc, &nativeStats, nil)
                    }
                    return sony2fuji_session_render_surface_committed(session, &inputOptions, &surfaceDesc, nil, nil)
                }
                paramChannel.invalidate()
                return plan.editStateJSON.withCString { json in
                    if includeStatistics {
                        return sony2fuji_session_render_surface(session, &inputOptions, json, &surfaceDesc, &nativeStats, nil)
                    }
                    return sony2fuji_session_render_surface(session, &inputOptions, json, &surfaceDesc, nil, nil)
                }
            }
            if surfaceStatus == SONY2FUJI_STATUS_OK {
                var baseline: Float = 0, metadata: Float = 0
                guard raster || sony2fuji_session_get_raw_exposure(session, &baseline, &metadata) == SONY2FUJI_STATUS_OK else {
                    throw RenderError.failed(L10n.text("无法读取基础曝光"))
                }
                var temperature: Float = 0, tint: Float = 0
                let calibrated = !raster && sony2fuji_session_get_effective_raw_white_balance(session, &temperature, &tint) == SONY2FUJI_STATUS_OK
                var noiseReductionSupported: Int32 = 0
                var rawDetailSupported = false
                if !raster {
                    _ = sony2fuji_session_get_raw_noise_reduction_support(session, &noiseReductionSupported)
                    var sourceInfo = sony2fuji_raw_source_info_v1()
                    sourceInfo.version = UInt32(SONY2FUJI_RAW_SOURCE_INFO_VERSION)
                    sourceInfo.struct_size = UInt32(MemoryLayout<sony2fuji_raw_source_info_v1>.size)
                    if sony2fuji_session_get_raw_source_info(session, &sourceInfo) == SONY2FUJI_STATUS_OK {
                        rawDetailSupported = (sourceInfo.capabilities & UInt32(SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING)) != 0
                    }
                }
                let cameraWhiteBalance = calibrated ? WhiteBalance(temperature: Double(temperature), tint: Double(tint)) : nil
                var nativeWidth: UInt32 = 0, nativeHeight: UInt32 = 0
                guard sony2fuji_session_get_geometry_size(session, &nativeWidth, &nativeHeight) == SONY2FUJI_STATUS_OK else {
                    throw RenderError.failed(L10n.text("无效的几何参数"))
                }
                if raster, let cached = activeDisplayImage(forPreviewEdge: edge, intent: plan.options.intent),
                   cached.isProxy, let sourceSize = cached.nativeSize {
                    let native = try hdrNativeGeometrySize(sourceSize, geometry: settings.geometrySettings)
                    nativeWidth = UInt32(native.width); nativeHeight = UInt32(native.height)
                }
                let statistics = includeStatistics ? PreviewStatistics.from(nativeStats: &nativeStats, includeClipping: includeClipping) : nil
                if !includeStatistics || statistics != nil {
                    surfaceSizeCache[dimKeys.dim] = (width: surfaceFrame.width, height: surfaceFrame.height)
                    if !raster && nativeWidth > 0 && nativeHeight > 0 {
                        if nativeGeometrySizeCache.count >= 64 { nativeGeometrySizeCache.removeAll(keepingCapacity: true) }
                        nativeGeometrySizeCache[dimKeys.native] = (width: Int(nativeWidth), height: Int(nativeHeight))
                    }
                    let nativeLongEdge = max(Int(nativeWidth), Int(nativeHeight))
                    let referenceDownsampled = edge == nil && referenceLongEdge.map { nativeLongEdge > $0 } == true
                    return RenderedImage(
                        gpuSurface: surfaceFrame,
                        isFullResolution: edge == nil && !referenceDownsampled,
                        clipping: statistics?.clipping,
                        histogram: statistics?.histogram ?? [],
                        shadows: statistics?.shadows,
                        highlights: statistics?.highlights,
                        baselineEV: Double(baseline),
                        metadataEV: Double(metadata),
                        asShotWhiteBalance: cameraWhiteBalance,
                        supportsRawNoiseReduction: noiseReductionSupported == 1,
                        supportsRawDetail: rawDetailSupported,
                        lensInfo: raster ? nil : lensInfo(for: url),
                        nativeWidth: Int(nativeWidth),
                        nativeHeight: Int(nativeHeight)
                    )
                }
            } else if surfaceStatus == SONY2FUJI_STATUS_UNSUPPORTED {
                surfaceSizeCache.removeValue(forKey: dimKeys.dim)
                paramChannel.invalidate()
            } else {
                throw makeProcessingError(surfaceStatus, url: url, settings: plan.settings, lut: lut, output: output)
            }
        }

        let status = try withInput(url, options: &options) { inputOptions in
            (destinationURL?.path ?? "").withCString { destination in
                inputOptions.output_path = destinationURL == nil ? nil : destination
                if let binarySnapshot, let session {
                    let applyStatus = paramChannel.apply(binarySnapshot) { ptr, count in
                        sony2fuji_apply_params_binary(session, ptr, count)
                    }
                    guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                    return sony2fuji_session_render_committed(session, &inputOptions, &buffer, nil)
                }
                paramChannel.invalidate()
                return plan.editStateJSON.withCString { json in
                    sony2fuji_session_render(session, &inputOptions, json, &buffer, nil)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(status, url: url, settings: plan.settings, lut: lut, output: output)
        }
        if let output {
            let targetURL = destinationURL ?? output
            let finalFormat = resolvedFormat ?? ExportFormat.forOutput(targetURL)
            if finalFormat != .renderedDNG && finalFormat != .tiff {
                // 核心已成功解码；ImageIO 不识别的 RAW 仍写入输出尺寸和方向，不捏造拍摄 EXIF。
                let fallback: [CFString: Any]? = Self.isRasterInput(url) ? nil : [:]
                let colorSpace: ExportColorSpace = finalFormat.supportsExportColorSpace ? exportColorSpace : .sRGB
                if usesCustomMetadataPreserver {
                    try metadataPreserver(url, targetURL, fallback)
                } else {
                    try ExportMetadata.preserve(from: url, in: targetURL, fallbackSourceProperties: fallback, exportColorSpace: colorSpace)
                }
            }
            if let stagingURL {
                // 发布前复核（TOCTOU）：元数据补写期间真实目标可能被换成原片/外观的别名，不得静默覆盖。
                try Self.rejectSourceOverwrite(output, input: url, look: lut)
                if let ip = plan.settings.inputProfile, ip.source == .dcpFile,
                   let dcpURL = CameraInputProfileStore.resolveURLIfValid(for: ip, in: inputProfileDirectory) {
                    try Self.rejectSourceOverwrite(output, input: dcpURL, look: nil)
                }
                try Self.publish(staging: stagingURL, to: output)
                cleanupStaging = nil
            }
            return nil
        }
        var baseline: Float = 0, metadata: Float = 0
        guard raster || sony2fuji_session_get_raw_exposure(session, &baseline, &metadata) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("无法读取基础曝光"))
        }
        var temperature: Float = 0, tint: Float = 0
        let calibrated = !raster && sony2fuji_session_get_effective_raw_white_balance(session, &temperature, &tint) == SONY2FUJI_STATUS_OK
        var noiseReductionSupported: Int32 = 0
        var rawDetailSupported = false
        if !raster {
            _ = sony2fuji_session_get_raw_noise_reduction_support(session, &noiseReductionSupported)
            var sourceInfo = sony2fuji_raw_source_info_v1()
            sourceInfo.version = UInt32(SONY2FUJI_RAW_SOURCE_INFO_VERSION)
            sourceInfo.struct_size = UInt32(MemoryLayout<sony2fuji_raw_source_info_v1>.size)
            if sony2fuji_session_get_raw_source_info(session, &sourceInfo) == SONY2FUJI_STATUS_OK {
                rawDetailSupported = (sourceInfo.capabilities & UInt32(SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING)) != 0
            }
        }
        let cameraWhiteBalance = calibrated ? WhiteBalance(temperature: Double(temperature), tint: Double(tint)) : nil
        let width = Int(buffer.width), height = Int(buffer.height)
        var nativeWidth: UInt32 = 0, nativeHeight: UInt32 = 0
        guard sony2fuji_session_get_geometry_size(session, &nativeWidth, &nativeHeight) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("无效的几何参数"))
        }
        if raster, let cached = activeDisplayImage(forPreviewEdge: edge, intent: plan.options.intent),
           cached.isProxy, let sourceSize = cached.nativeSize {
            let native = try hdrNativeGeometrySize(sourceSize, geometry: settings.geometrySettings)
            nativeWidth = UInt32(native.width); nativeHeight = UInt32(native.height)
        }
        if let dimKeys {
            if surfaceSizeCache.count >= 64 { surfaceSizeCache.removeAll(keepingCapacity: true) }
            surfaceSizeCache[dimKeys.dim] = (width: width, height: height)
            if !raster && nativeWidth > 0 && nativeHeight > 0 {
                if nativeGeometrySizeCache.count >= 64 { nativeGeometrySizeCache.removeAll(keepingCapacity: true) }
                nativeGeometrySizeCache[dimKeys.native] = (width: Int(nativeWidth), height: Int(nativeHeight))
            }
        }
        let statistics = includeStatistics ? statisticsProvider(&buffer, includeClipping) : nil
        let image = try Self.wrapRGBABuffer(&buffer)
        // Q8：被长边上限降过样的参考帧如实标记为非原生帧；参考缓存的键不含面板
        // 尺寸（见 EditorModel+Rendering），面板变化直接命中封顶基准，不靠此标志兜底。
        let nativeLongEdge = max(Int(nativeWidth), Int(nativeHeight))
        let referenceDownsampled = edge == nil && referenceLongEdge.map { nativeLongEdge > $0 } == true
        return RenderedImage(image: image, isFullResolution: edge == nil && !referenceDownsampled, clipping: statistics?.clipping, histogram: statistics?.histogram ?? [],
            shadows: statistics?.shadows, highlights: statistics?.highlights,
            baselineEV: Double(baseline), metadataEV: Double(metadata), asShotWhiteBalance: cameraWhiteBalance,
            supportsRawNoiseReduction: noiseReductionSupported == 1, supportsRawDetail: rawDetailSupported,
            lensInfo: raster ? nil : lensInfo(for: url),
            nativeWidth: Int(nativeWidth), nativeHeight: Int(nativeHeight))
    }

    func renderViewportTile(_ url: URL, settings: Adjustments, lut: URL?, normalizedRect: CGRect, maxOutputLongEdge: Int) throws -> (image: CGImage, normalizedRect: CGRect, fullNativeSize: CGSize) {
        let clampedEdge = max(64, maxOutputLongEdge)
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: clampedEdge, output: nil,
            interactive: false, exportLongEdge: nil, viewportPreview: true)
        var options = plan.options
        var roi = sony2fuji_viewport_roi()
        roi.struct_size = UInt32(MemoryLayout<sony2fuji_viewport_roi>.size)
        roi.enabled = 1
        roi.norm_x0 = Double(max(0, min(1, normalizedRect.minX)))
        roi.norm_y0 = Double(max(0, min(1, normalizedRect.minY)))
        roi.norm_x1 = Double(max(0, min(1, normalizedRect.maxX)))
        roi.norm_y1 = Double(max(0, min(1, normalizedRect.maxY)))
        roi.max_output_long_edge = UInt32(clampedEdge)

        var outRoi = sony2fuji_viewport_roi_result()
        outRoi.struct_size = UInt32(MemoryLayout<sony2fuji_viewport_roi_result>.size)
        var buffer = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&buffer) }

        let status = try withInput(url, options: &options) { inputOptions in
            paramChannel.invalidate()
            return withUnsafePointer(to: &roi) { roiPtr in
                inputOptions.viewport_roi = roiPtr
                return plan.editStateJSON.withCString { json in
                    sony2fuji_session_render(session, &inputOptions, json, &buffer, &outRoi)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(status, url: url, settings: plan.settings, lut: lut, output: nil)
        }
        guard outRoi.active != 0,
              outRoi.full_native_width > 0, outRoi.full_native_height > 0,
              outRoi.native_x1 > outRoi.native_x0, outRoi.native_y1 > outRoi.native_y0 else {
            throw RenderError.failed(L10n.text("无法显示处理结果"))
        }
        let image = try Self.wrapRGBABuffer(&buffer)
        let fullW = CGFloat(outRoi.full_native_width)
        let fullH = CGFloat(outRoi.full_native_height)
        let actualNorm = CGRect(
            x: CGFloat(outRoi.native_x0) / fullW,
            y: CGFloat(outRoi.native_y0) / fullH,
            width: CGFloat(outRoi.native_x1 - outRoi.native_x0) / fullW,
            height: CGFloat(outRoi.native_y1 - outRoi.native_y0) / fullH
        )
        return (image, actualNorm, CGSize(width: fullW, height: fullH))
    }

    private func renderHDR(_ url: URL,settings: Adjustments,edge: Int?,output: URL?,longEdge: Int?,format: ExportFormat?,outputSharpening: OutputSharpening = .off, interactive: Bool = false) throws -> RenderedImage? {
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status:SONY2FUJI_STATUS_UNSUPPORTED,reason:UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU),field:UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        guard let session,let record=settings.hdr,record.isValid,
              let info=try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: settings.processing.core) else {
            throw RenderError.failed(L10n.text("此照片没有可编辑的 HDR 增益图。"))
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(settings.proRAWDecodeVersion) }
        displayCache=nil
        thumbnailDisplayCache=nil
        let previewEdge = edge ?? (info.isDevelopedRAW && output == nil ? 2000 : nil)
        let final = previewEdge == nil
        if final && info.isDevelopedRAW { hdrSources.clear() }
        let selected = output.map { format ?? (ExportFormat.forOutput($0) == .jpeg ? .hdrJPEG : ExportFormat.forOutput($0)) }
        let effectiveSharpening: OutputSharpening = (output != nil && selected != .renderedDNG) ? outputSharpening : .off
        if selected == .tiff {
            throw RenderError.failed(L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"))
        }
        if selected == .hdrHEIF && !HDRImage.heifExportAvailable {
            throw RenderError.failed(L10n.text("不支持此 HDR 格式或颜色描述。"))
        }
        if info.isProRAW, !settings.hdrCameraAIEnabled, let output, let selected {
            if selected == .hdrJPEG || selected == .jpeg {
                try HDRImage.exportProRAWStream(url: url, info: info, settings: record, output: output,
                    longEdge: longEdge, outputSharpening: effectiveSharpening,
                    keepHDR: selected == .hdrJPEG, session: session)
                return nil
            }
        }
        let source = try withHDRCameraAI(url, settings: settings, info: info) { key in
            if final {
                return try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_FINAL, session: session,
                    camera: record.cameraDevelopmentSettings, cameraAIKey: key, rawDetail: settings.rawDetail)
            }
            return try hdrSources.preview(url, info: info, longEdge: previewEdge!, session: session,
                camera: record.cameraDevelopmentSettings, lensDatabase: lensDatabaseURL, cameraAIKey: key,
                rawDetail: settings.rawDetail)
        }
        let rendered: HDRImage
        if record==HDRSettings() && longEdge==nil && effectiveSharpening == .off {
            rendered=source
        } else {
            let hdrChannel = (interactive && output == nil) ? paramChannel : nil
            if hdrChannel == nil { paramChannel.invalidate() }
            rendered=try source.rendered(session:session,settings:record,
                intent:final ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW,
                longEdge:final ? longEdge : previewEdge,
                outputSharpening: effectiveSharpening,
                paramChannel: hdrChannel)
        }
        if let output, let selected {
            switch selected {
            case .hdrJPEG: try rendered.exportJPEG(to:output)
            case .hdrHEIF: try rendered.exportHEIF(to:output)
            default:
                guard let native = selected.nativeFormat else { throw RenderError.failed(selected.hdrRequiredMessage) }
                try rendered.exportSDR(to:output,format:native)
            }
            return nil
        }
        let presentation=try HDRPresentation(rendered)
        return RenderedImage(image:presentation.sdrImage,isFullResolution:final,clipping:nil,histogram:[],
            shadows:nil,highlights:Double(presentation.statistics.aboveWhite)/Double(presentation.statistics.pixels),
            baselineEV:0,metadataEV:0,asShotWhiteBalance:nil,supportsRawNoiseReduction:false,
            supportsRawDetail:info.isCameraRAW && info.supportsRawDetail,
            nativeWidth:rendered.outputNativeWidth,nativeHeight:rendered.outputNativeHeight,hdr:presentation)
    }

    private func lensInfo(for url: URL) -> LensInfo? {
        try? ensureDefaultLensDatabaseConfigured()
        let values = try? url.resourceValues(forKeys: [.contentModificationDateKey, .fileSizeKey])
        let key = LensCatalogKey(url: url.standardizedFileURL, modified: values?.contentModificationDate, size: values?.fileSize)
        if lensCatalogKey != key {
            var inspection = sony2fuji_lens_report_v2()
            var count: UInt32 = 0
            var profiles = [sony2fuji_lens_profile_v2](repeating: sony2fuji_lens_profile_v2(), count: 256)
            var status = url.path.withCString { input in
                profiles.withUnsafeMutableBufferPointer { storage in
                    sony2fuji_session_inspect_lens_v2(session, input, &inspection, storage.baseAddress, UInt32(storage.count), &count)
                }
            }
            if status == SONY2FUJI_STATUS_INVALID_ARGUMENT && Int(count) > profiles.count {
                profiles = [sony2fuji_lens_profile_v2](repeating: sony2fuji_lens_profile_v2(), count: Int(count))
                status = url.path.withCString { input in
                    profiles.withUnsafeMutableBufferPointer { storage in
                        sony2fuji_session_inspect_lens_v2(session, input, &inspection, storage.baseAddress, count, &count)
                    }
                }
            }
            guard status == SONY2FUJI_STATUS_OK else { return nil }
            lensCandidates = profiles.prefix(Int(count)).map { LensCandidate(id: nativeText($0.base.id), maker: nativeText($0.base.maker),
                model: nativeText($0.base.model), hasDistortion: $0.base.has_distortion != 0,
                hasTCA: $0.base.has_tca != 0, isMatch: $0.base.is_match != 0, hasVignetting: $0.has_vignetting != 0) }
            lensCatalogKey = key
        }
        var extended = sony2fuji_lens_report_v2()
        var report = sony2fuji_lens_report()
        guard sony2fuji_session_get_lens_report_v2(session, &extended) == SONY2FUJI_STATUS_OK else { return nil }
        report = extended.base
        return LensInfo(state: report.state, detectedLens: nativeText(report.lens_model),
            selectedLens: nativeText(report.profile.model), focalLength: report.focal_length,
            appliedDistortion: report.applied_distortion != 0, appliedTCA: report.applied_tca != 0,
            cropScale: report.crop_scale, candidates: lensCandidates, appliedVignetting: extended.applied_vignetting != 0)
    }

    static func extractRGBA8Preview(from image: CGImage, maxEdge: Int = 1024) -> (width: Int, height: Int, data: Data)? {
        let srcW = image.width, srcH = image.height
        guard srcW > 0, srcH > 0 else { return nil }
        let longest = max(srcW, srcH)
        let scale = longest > maxEdge ? Double(maxEdge) / Double(longest) : 1.0
        let dstW = max(1, Int((Double(srcW) * scale).rounded()))
        let dstH = max(1, Int((Double(srcH) * scale).rounded()))
        let stride = dstW * 4
        var data = Data(count: stride * dstH)
        let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
        let bitmapInfo = CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue)
        let drawn = data.withUnsafeMutableBytes { raw -> Bool in
            guard let base = raw.baseAddress,
                  let ctx = CGContext(data: base, width: dstW, height: dstH, bitsPerComponent: 8,
                                      bytesPerRow: stride, space: colorSpace, bitmapInfo: bitmapInfo.rawValue) else {
                return false
            }
            ctx.interpolationQuality = .medium
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: dstW, height: dstH))
            return true
        }
        return drawn ? (dstW, dstH, data) : nil
    }

    static func renderSharpenMaskPreview(fromRGBA8 data: Data, width: Int, height: Int,
                                         radius: Double, masking: Double) -> CGImage? {
        guard width > 0, height > 0, data.count >= width * height * 4 else { return nil }
        var outBuffer = sony2fuji_buffer()
        let status: sony2fuji_status = data.withUnsafeBytes { raw in
            guard let ptr = raw.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            var src = sony2fuji_buffer()
            src.data = UnsafeMutableRawPointer(mutating: ptr)
            src.size_bytes = data.count
            src.width = UInt32(width)
            src.height = UInt32(height)
            src.stride_bytes = UInt32(width * 4)
            src.pixel_format = SONY2FUJI_PIXEL_RGBA8
            return sony2fuji_render_sharpen_mask_preview(&src, Float(radius), Float(masking), &outBuffer)
        }
        defer { sony2fuji_release_buffer(&outBuffer) }
        guard status == SONY2FUJI_STATUS_OK,
              let outPtr = outBuffer.data,
              outBuffer.width > 0, outBuffer.height > 0, outBuffer.size_bytes > 0 else { return nil }
        let outData = Data(bytes: outPtr, count: outBuffer.size_bytes)
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let bitmap = CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue)
        guard let provider = CGDataProvider(data: outData as CFData) else { return nil }
        return CGImage(width: Int(outBuffer.width), height: Int(outBuffer.height),
                       bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: Int(outBuffer.stride_bytes),
                       space: space, bitmapInfo: bitmap, provider: provider,
                       decode: nil, shouldInterpolate: true, intent: .defaultIntent)
    }
}

private func nativeText<T>(_ value: T) -> String {
    var copy = value
    return withUnsafeBytes(of: &copy) { bytes in String(decoding: bytes.prefix { $0 != 0 }, as: UTF8.self) }
}
