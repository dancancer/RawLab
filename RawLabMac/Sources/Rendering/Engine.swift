import RawLabKit
import RawLabNative
import RawLabNativeTypes
import AppKit
import ImageIO
import Foundation
import IOSurface
import UniformTypeIdentifiers

final class RenderEngine {
    var displayCache: (key: RawWhiteBalanceCacheKey, edge: Int?, image: DisplayImage)?
    var thumbnailDisplayCache: (key: RawWhiteBalanceCacheKey, edge: Int, image: DisplayImage)?
    var cachedRasterBytes: Int { Int(displayCache?.image.buffer.size_bytes ?? 0) + Int(thumbnailDisplayCache?.image.buffer.size_bytes ?? 0) }
    let hdrSources = HDRSourceCache.shared

    var session: OpaquePointer?
    let sessionHandleLock = NSLock()
    let paramChannel = RFB1SessionChannelState()
    let aiModelDirectory: URL?
    let aiCacheDirectory: URL
    let aiBackend: sony2fuji_ai_backend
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

    struct SurfaceDimensionKey: Hashable {
        let path: String
        let modified: Date?
        let size: UInt64?
        let fileNumber: UInt64
        let geometrySignature: String
        let edge: Int?
        let referenceLongEdge: Int?
        let viewportPreview: Bool
    }

    struct NativeGeometryKey: Hashable {
        let path: String
        let modified: Date?
        let size: UInt64?
        let fileNumber: UInt64
        let geometrySignature: String
    }

    let gpuMode: sony2fuji_gpu_mode
    var currentGPUMode: sony2fuji_gpu_mode { gpuMode }
    let statisticsProvider: (inout sony2fuji_buffer, Bool) -> PreviewStatistics?
    let usesDefaultStatisticsProvider: Bool
    var surfaceSizeCache: [SurfaceDimensionKey: (width: Int, height: Int)] = [:]
    var nativeGeometrySizeCache: [NativeGeometryKey: (width: Int, height: Int)] = [:]

    let lensDatabaseURL: URL?
    var pendingDefaultLensDatabaseURL: URL?
    static let lensWarmupLock = NSLock()
    static var warmedLensDatabasePaths: Set<String> = []

    struct LensCatalogKey: Equatable {
        let url: URL
        let modified: Date?
        let size: Int?
    }

    var lensCatalogKey: LensCatalogKey?
    var lensCandidates: [LensCandidate] = []
    private var usesCustomMetadataPreserver = false
    var metadataPreserver: (URL, URL, [CFString: Any]?) throws -> Void = { source, destination, fallback in
        try ExportMetadata.preserve(from: source, in: destination, fallbackSourceProperties: fallback)
    } {
        didSet { usesCustomMetadataPreserver = true }
    }
    var inputProfileDirectory: URL = CameraInputProfileStore.directory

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

    deinit {
        let oldSession = sessionHandleLock.withLock { () -> OpaquePointer? in
            let old = session
            session = nil
            return old
        }
        sony2fuji_session_destroy(oldSession)
    }

    /// `referenceLongEdge` 仅用于 `edge == nil` 的中性基准帧：使用 `PREVIEW` 意图
    /// （`preview_long_edge = 0`、`interactive_preview = 0`、`viewport_preview = 0`）加
    /// 「只降不放大」的 `SIZE_LIMIT_LONG_EDGE` 长边封顶（Q8），在 >10.67 MP 原片上保留核内 RAW 缓存；
    /// `edge != nil` 的按需预览不受影响。
    func render(_ url: URL, settings: Adjustments, lut: URL?, edge: Int?, output: URL? = nil, stageOutput: Bool = true, interactive: Bool = false, exportLongEdge: Int? = nil, viewportPreview: Bool = false, referenceLongEdge: Int? = nil, exportFormat: ExportFormat? = nil, outputSharpening: OutputSharpening = .off, tiffCompression: TiffCompression = .deflate, exportColorSpace: ExportColorSpace = .sRGB, includeLocation: Bool = false, includeSerialNumbers: Bool = false, includeStatistics: Bool = true, includeClipping: Bool = true) throws -> RenderedImage? {
        if settings.isHDREditing {
            return try renderHDR(url, settings: settings, edge: edge, output: output, longEdge: exportLongEdge,
                                 format: exportFormat, outputSharpening: outputSharpening,
                                 includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                 interactive: interactive)
        }
        if let exportFormat, exportFormat.requiresHDR {
            throw RenderError.failed(exportFormat.hdrRequiredMessage)
        }
        let resolvedFormat = exportFormat ?? output.map { ExportFormat.forOutput($0) }
        let effectiveSharpening: OutputSharpening = (output != nil && resolvedFormat != .renderedDNG) ? outputSharpening : .off
        let plan = try photoRenderPlan(url, settings: settings, lut: lut, edge: edge, output: output,
            interactive: interactive, exportLongEdge: exportLongEdge, viewportPreview: viewportPreview,
            referenceLongEdge: referenceLongEdge, exportFormat: resolvedFormat, outputSharpening: effectiveSharpening,
            tiffCompression: tiffCompression, exportColorSpace: exportColorSpace,
            includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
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
                    try ExportMetadata.preserve(
                        from: url,
                        in: targetURL,
                        fallbackSourceProperties: fallback,
                        exportColorSpace: colorSpace,
                        includeLocation: includeLocation,
                        includeSerialNumbers: includeSerialNumbers
                    )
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

    private func renderHDR(_ url: URL,settings: Adjustments,edge: Int?,output: URL?,longEdge: Int?,format: ExportFormat?,outputSharpening: OutputSharpening = .off, includeLocation: Bool = false, includeSerialNumbers: Bool = false, interactive: Bool = false) throws -> RenderedImage? {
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
                    keepHDR: selected == .hdrJPEG,
                    includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                    session: session)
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
            case .hdrJPEG:
                try rendered.exportJPEG(to: output, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
            case .hdrHEIF:
                try rendered.exportHEIF(to: output, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
            default:
                guard let native = selected.nativeFormat else { throw RenderError.failed(selected.hdrRequiredMessage) }
                try rendered.exportSDR(to: output, format: native, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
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
}
