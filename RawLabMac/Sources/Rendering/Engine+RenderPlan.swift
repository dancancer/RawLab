import RawLabKit
import RawLabNative
import RawLabNativeTypes
import AppKit
import Foundation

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
    let histogramCurves: HistogramCurves
    let shadows: Double?
    let highlights: Double?
    let baselineEV: Double
    let metadataEV: Double
    let asShotWhiteBalance: WhiteBalance?
    let supportsRawNoiseReduction: Bool
    let supportsRawDetail: Bool
    var captureSharpeningReport: CaptureSharpeningReport? = nil
    var lensInfo: LensInfo? = nil
    var nativeWidth: Int? = nil
    var nativeHeight: Int? = nil
    var hdr: HDRPresentation? = nil
    /// 相机白平衡在这张 X3F 里没有校准数据时，实际换用了哪一种；只写进诊断记录。
    var x3fNotice = ""

    func noting(x3f notice: String) -> RenderedImage {
        var frame = self
        frame.x3fNotice = notice
        return frame
    }

    private init(imageBox: ImageBox, isFullResolution: Bool, clipping: CGImage?, histogram: [[Double]],
                 shadows: Double?, highlights: Double?, baselineEV: Double, metadataEV: Double,
                 asShotWhiteBalance: WhiteBalance?, supportsRawNoiseReduction: Bool,
                 supportsRawDetail: Bool, captureSharpeningReport: CaptureSharpeningReport?,
                 lensInfo: LensInfo?, nativeWidth: Int?, nativeHeight: Int?, hdr: HDRPresentation?) {
        self.imageBox = imageBox; self.isFullResolution = isFullResolution; self.clipping = clipping
        self.histogram = histogram; self.histogramCurves = HistogramCurves(bins: histogram)
        self.shadows = shadows; self.highlights = highlights
        self.baselineEV = baselineEV; self.metadataEV = metadataEV; self.asShotWhiteBalance = asShotWhiteBalance
        self.supportsRawNoiseReduction = supportsRawNoiseReduction; self.supportsRawDetail = supportsRawDetail
        self.captureSharpeningReport = captureSharpeningReport; self.lensInfo = lensInfo
        self.nativeWidth = nativeWidth; self.nativeHeight = nativeHeight; self.hdr = hdr
    }

    init(image: CGImage, isFullResolution: Bool, clipping: CGImage?, histogram: [[Double]],
         shadows: Double?, highlights: Double?, baselineEV: Double, metadataEV: Double,
         asShotWhiteBalance: WhiteBalance?, supportsRawNoiseReduction: Bool,
         supportsRawDetail: Bool = false, captureSharpeningReport: CaptureSharpeningReport? = nil,
         lensInfo: LensInfo? = nil, nativeWidth: Int? = nil, nativeHeight: Int? = nil, hdr: HDRPresentation? = nil) {
        self.init(imageBox: ImageBox(image: image), isFullResolution: isFullResolution, clipping: clipping,
                  histogram: histogram, shadows: shadows, highlights: highlights, baselineEV: baselineEV,
                  metadataEV: metadataEV, asShotWhiteBalance: asShotWhiteBalance,
                  supportsRawNoiseReduction: supportsRawNoiseReduction, supportsRawDetail: supportsRawDetail,
                  captureSharpeningReport: captureSharpeningReport, lensInfo: lensInfo,
                  nativeWidth: nativeWidth, nativeHeight: nativeHeight, hdr: hdr)
    }

    init(gpuSurface: IOSurfaceFrame, isFullResolution: Bool, clipping: CGImage?, histogram: [[Double]],
         shadows: Double?, highlights: Double?, baselineEV: Double, metadataEV: Double,
         asShotWhiteBalance: WhiteBalance?, supportsRawNoiseReduction: Bool,
         supportsRawDetail: Bool = false, captureSharpeningReport: CaptureSharpeningReport? = nil,
         lensInfo: LensInfo? = nil, nativeWidth: Int? = nil, nativeHeight: Int? = nil, hdr: HDRPresentation? = nil) {
        self.init(imageBox: ImageBox(surface: gpuSurface), isFullResolution: isFullResolution, clipping: clipping,
                  histogram: histogram, shadows: shadows, highlights: highlights, baselineEV: baselineEV,
                  metadataEV: metadataEV, asShotWhiteBalance: asShotWhiteBalance,
                  supportsRawNoiseReduction: supportsRawNoiseReduction, supportsRawDetail: supportsRawDetail,
                  captureSharpeningReport: captureSharpeningReport, lensInfo: lensInfo,
                  nativeWidth: nativeWidth, nativeHeight: nativeHeight, hdr: hdr)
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

extension RenderEngine {
    static func rejectSourceOverwrite(_ output: URL, input: URL, look: URL?) throws {
        if RenderError.aliases(input, output) || (look.map { RenderError.aliases($0, output) } ?? false) {
            throw RenderError.processing(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: input, look: look, output: output)
        }
    }

    static func publish(staging: URL, to output: URL) throws {
        if let attributes = try? FileManager.default.attributesOfItem(atPath: output.path),
           attributes[.type] as? FileAttributeType == .typeRegular,
           let mode = attributes[.posixPermissions] as? NSNumber {
            Darwin.chmod(staging.path, mode_t(mode.int32Value & 0o777))
        }
        guard Darwin.rename(staging.path, output.path) == 0 else { throw RenderError.outputIO }
    }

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
        case .invalidCaptureSharpening: return L10n.text("无效的捕获锐化参数")
        case .invalidFilmOptics: return L10n.text("无效的光学效果参数")
        case .invalidOpticalDiffusion: return L10n.text("无效的物理柔光镜参数")
        case .invalidFilmEmulsion: return L10n.text("无效的胶片显影参数")
        case .invalidLensCorrection: return L10n.text("无效或不可用的镜头校正设置")
        case .invalidLocalMasks: return L10n.text("无效的局部蒙版参数")
        case .invalidSpotHeal: return L10n.text("无效的污点修复参数")
        }
    }

    func applyProcessingOnly(_ identity: ProcessingIdentity, aiDenoiseMode: AIDenoiseMode? = nil) throws {
        paramChannel.invalidate()
        let json = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: identity.version, aiDenoiseMode: aiDenoiseMode)
        guard json.withCString({ sony2fuji_apply_params(session, $0) }) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("不支持此处理版本，原有记录未被覆盖。"))
        }
    }

    private func resolveInputProfile(for settings: Adjustments, isRaster: Bool, isExport: Bool) throws -> (path: String?, include: Bool) {
        guard !isRaster, !settings.isHDREditing, settings.processing.supportsRawFrontEndV4,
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

    func encodeSessionSnapshot(_ settings: Adjustments, isRaster: Bool, lut: URL?, includeDenoise: Bool,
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

    func encodeSessionState(_ settings: Adjustments, isRaster: Bool, lut: URL?, includeDenoise: Bool,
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

    private final class CancellationProbe: @unchecked Sendable {
        let shouldCancel: () -> Bool
        init(_ shouldCancel: @escaping () -> Bool) { self.shouldCancel = shouldCancel }
    }

    func withCancellationCallback<T>(_ shouldCancel: (() -> Bool)?, _ body: () throws -> T) rethrows -> T {
        guard let shouldCancel, let session else {
            return try body()
        }
        let probe = CancellationProbe(shouldCancel)
        let context = Unmanaged.passUnretained(probe).toOpaque()
        _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
            guard let pointer else { return 0 }
            return Unmanaged<CancellationProbe>.fromOpaque(pointer).takeUnretainedValue().shouldCancel() ? 1 : 0
        }, context)
        defer {
            _ = sony2fuji_session_set_cancellation_callback(session, nil, nil)
        }
        return try body()
    }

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
        options.jpeg_quality = UInt32(ExportJPEGQuality.defaultQuality)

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

    func photoRenderPlan(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, output: URL?,
                         interactive: Bool, exportLongEdge: Int?, viewportPreview: Bool,
                         referenceLongEdge: Int? = nil,
                         exportFormat: ExportFormat? = nil,
                         outputSharpening: OutputSharpening = .off,
                         tiffCompression: TiffCompression = .deflate,
                         exportColorSpace: ExportColorSpace = .sRGB,
                         jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                         includeLocation: Bool = false,
                         includeSerialNumbers: Bool = false) throws -> (settings: Adjustments, options: sony2fuji_render_options_v1, editStateJSON: String) {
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
        if edge == nil, let referenceLongEdge {
            guard output == nil, (1...65535).contains(referenceLongEdge) else {
                throw RenderError.failed(L10n.text("导出长边必须为 1-65535 像素。"))
            }
            options.intent = SONY2FUJI_INTENT_PREVIEW
            options.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE
            options.long_edge = UInt32(referenceLongEdge)
        }
        if let edge { options.preview_long_edge = UInt32(edge) }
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
        options.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        if output != nil {
            var privacyFlags: UInt32 = UInt32(SONY2FUJI_METADATA_PRIVACY_NONE.rawValue)
            if includeLocation {
                privacyFlags |= UInt32(SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION.rawValue)
            }
            if includeSerialNumbers {
                privacyFlags |= UInt32(SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS.rawValue)
            }
            options.metadata_privacy_flags = privacyFlags
        }
        return (activeSettings, options, editStateJSON)
    }

    /// 渲染失败时是原因；成功时为空，或是换用白平衡的说明。
    var sessionX3fText: String { String(cString: sony2fuji_session_x3f_error(session)) }

    func makeProcessingError(_ status: sony2fuji_status, url: URL, settings: Adjustments, lut: URL?, output: URL?) -> Error {
        let x3fError = sessionX3fText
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

    static func wrapRGBABuffer(_ buffer: inout sony2fuji_buffer) throws -> CGImage {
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

    func renderHDR(_ url: URL, settings: Adjustments, edge: Int?, output: URL?, longEdge: Int?, format: ExportFormat?, outputSharpening: OutputSharpening = .off, jpegQuality: Int = ExportJPEGQuality.defaultQuality, includeLocation: Bool = false, includeSerialNumbers: Bool = false, interactive: Bool = false) throws -> RenderedImage? {
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED, reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        guard let session, let record = settings.hdr, record.isValid,
              let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: settings.processing.core) else {
            throw RenderError.failed(L10n.text("此照片没有可编辑的 HDR 增益图。"))
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(settings.proRAWDecodeVersion) }
        displayCache = nil
        thumbnailDisplayCache = nil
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
        let quality = ExportJPEGQuality.clamped(jpegQuality)
        if info.isProRAW, !settings.hdrCameraAIEnabled, let output, let selected {
            if selected == .hdrJPEG || selected == .jpeg {
                try HDRImage.exportProRAWStream(url: url, info: info, settings: record, output: output,
                    longEdge: longEdge, outputSharpening: effectiveSharpening,
                    keepHDR: selected == .hdrJPEG,
                    jpegQuality: quality,
                    includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                    session: session)
                return nil
            }
        }
        if let output, final, selected == .hdrJPEG, !info.isDevelopedRAW {
            let isIdentity = record == HDRSettings() && longEdge == nil && effectiveSharpening == .off
            do {
                let source = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_FINAL, session: session,
                    camera: record.cameraDevelopmentSettings, rawDetail: settings.rawDetail,
                    captureSharpening: settings.captureSharpening)
                if !isIdentity { paramChannel.invalidate() }
                if isIdentity {
                    try source.exportJPEG(to: output, jpegQuality: quality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, session: session)
                } else {
                    try source.renderAndExportJPEG(session: session, settings: record, intent: SONY2FUJI_INTENT_FINAL, longEdge: longEdge,
                        outputSharpening: effectiveSharpening, to: output, jpegQuality: quality,
                        includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
                }
                return nil
            } catch let error as HDRNativeError where error.status == SONY2FUJI_STATUS_OUT_OF_MEMORY || error.reason == UInt32(SONY2FUJI_HDR_REASON_OUT_OF_MEMORY) {
                hdrSources.clear()
                paramChannel.invalidate()
                _ = try HDRImage.exportRasterStream(url: url, info: info, settings: record, output: output,
                    longEdge: longEdge, outputSharpening: effectiveSharpening,
                    keepHDR: true, jpegQuality: quality,
                    includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                    session: session)
                return nil
            }
        }
        let source = try withHDRCameraAI(url, settings: settings, info: info) { key in
            if final {
                return try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_FINAL, session: session,
                    camera: record.cameraDevelopmentSettings, cameraAIKey: key, rawDetail: settings.rawDetail,
                    captureSharpening: settings.captureSharpening,
                    deferSdr: output != nil && info.isCameraRAW && !info.isProRAW)
            }
            return try hdrSources.preview(url, info: info, longEdge: previewEdge!, session: session,
                camera: record.cameraDevelopmentSettings, lensDatabase: lensDatabaseURL, cameraAIKey: key,
                rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening)
        }
        let isIdentity = record == HDRSettings() && longEdge == nil && effectiveSharpening == .off
        if let output, let selected {
            let exportIntent = final ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW
            let exportEdge = final ? longEdge : previewEdge
            if !isIdentity { paramChannel.invalidate() }
            switch selected {
            case .hdrJPEG:
                if isIdentity {
                    try source.exportJPEG(to: output, jpegQuality: quality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, session: session)
                } else {
                    try source.renderAndExportJPEG(session: session, settings: record, intent: exportIntent, longEdge: exportEdge,
                        outputSharpening: effectiveSharpening, to: output, jpegQuality: quality,
                        includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
                }
            case .hdrHEIF:
                if isIdentity {
                    try source.exportHEIF(to: output, jpegQuality: quality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, session: session)
                } else {
                    try source.renderAndExportHEIF(session: session, settings: record, intent: exportIntent, longEdge: exportEdge,
                        outputSharpening: effectiveSharpening, to: output, jpegQuality: quality,
                        includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
                }
            default:
                guard let native = selected.nativeFormat else { throw RenderError.failed(selected.hdrRequiredMessage) }
                if isIdentity {
                    try source.exportSDR(to: output, format: native, jpegQuality: quality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, session: session)
                } else {
                    try source.renderAndExportSDR(session: session, settings: record, intent: exportIntent, longEdge: exportEdge,
                        outputSharpening: effectiveSharpening, to: output, format: native, jpegQuality: quality,
                        includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
                }
            }
            return nil
        }
        let rendered: HDRImage
        if isIdentity {
            rendered = source
        } else {
            let hdrChannel = (interactive && output == nil) ? paramChannel : nil
            if hdrChannel == nil { paramChannel.invalidate() }
            rendered = try source.rendered(session: session, settings: record,
                intent: final ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW,
                longEdge: final ? longEdge : previewEdge,
                outputSharpening: effectiveSharpening,
                paramChannel: hdrChannel)
        }
        let presentation = try HDRPresentation(rendered)
        return RenderedImage(image: presentation.sdrImage, isFullResolution: final, clipping: nil, histogram: [],
            shadows: nil, highlights: Double(presentation.statistics.aboveWhite) / Double(presentation.statistics.pixels),
            baselineEV: 0, metadataEV: 0, asShotWhiteBalance: nil, supportsRawNoiseReduction: false,
            supportsRawDetail: info.isCameraRAW && info.supportsRawDetail,
            captureSharpeningReport: info.isCameraRAW ? queryCaptureSharpeningReport(isRaster: false) : nil,
            nativeWidth: rendered.outputNativeWidth, nativeHeight: rendered.outputNativeHeight, hdr: presentation)
    }
}
