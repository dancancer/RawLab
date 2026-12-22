import RawLabKit
import RawLabNative
import RawLabNativeTypes
import Foundation
import ImageIO

extension RenderEngine {
    static func isRasterInput(_ url: URL?) -> Bool {
        PhotoInputClassification.isRasterInput(url)
    }

    static var x3fAvailable: Bool { sony2fuji_x3f_available() != 0 }
    static func isX3fInput(_ url: URL?) -> Bool {
        guard let url else { return false }
        let hasX3fExt = url.pathExtension.lowercased() == "x3f"
        if let detected = PhotoInputClassification.detect(url), detected.kind != .unknown {
            if detected.kind == .raster { return false }
            return detected.container == .x3f || hasX3fExt
        }
        return hasX3fExt
    }
    static func isNormalX3f(_ url: URL, settings: Adjustments) -> Bool {
        url.path.withCString { sony2fuji_is_normal_x3f($0, settings.x3fMode.core) != 0 }
    }

    static func defaultSettings(for url: URL,
                                probeHDRSource: HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) },
                                defaults: UserDefaults = .standard) throws -> Adjustments {
        try defaultSettings(for: url, sourceIsHDR: probeHDRSource(url, {}) != nil, defaults: defaults)
    }

    static func defaultSettings(for url: URL, sourceIsHDR: Bool, defaults: UserDefaults = .standard) throws -> Adjustments {
        var settings = Adjustments()
        let raster = isRasterInput(url)
        let x3f = isX3fInput(url)
        if raster { settings.exposureMode = .sensor }
        if x3f { settings.x3fMode = try x3fDefaultMode(for: url) }
        if !raster && !x3f && settings.processing == .v4 {
            settings.captureSharpening = CaptureSharpeningDefaults.load(from: defaults).initialSettings
        }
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
                    rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening)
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
                    rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening)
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

    func queryCaptureSharpeningReport(isRaster: Bool) -> CaptureSharpeningReport? {
        guard !isRaster, let session else { return nil }
        var native = sony2fuji_capture_sharpening_report_v1()
        native.version = UInt32(SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION)
        native.struct_size = UInt32(MemoryLayout<sony2fuji_capture_sharpening_report_v1>.size)
        guard sony2fuji_session_get_capture_sharpening_report(session, &native) == SONY2FUJI_STATUS_OK else {
            return nil
        }
        return CaptureSharpeningReport(native: native)
    }

    func renderCaptureSharpeningMaskPreview(
        _ url: URL,
        settings: Adjustments,
        lut: URL? = nil,
        normalizedRect: CGRect = CGRect(x: 0, y: 0, width: 1, height: 1),
        maxOutputLongEdge: Int = 1280,
        interactive: Bool = true
    ) throws -> CGImage? {
        guard !Self.isRasterInput(url),
              !Self.isX3fInput(url),
              settings.processing == .v4,
              !settings.activeAIDenoise,
              let session else {
            return nil
        }
        let clampedEdge = max(64, min(4096, maxOutputLongEdge))
        let applyStatus: sony2fuji_status
        if settings.isHDREditing {
            guard var hdr = settings.hdr, hdr.isValid else { return nil }
            hdr.geometry = settings.geometrySettings
            let camera = hdr.cameraDevelopmentSettings
            let profileURL = try camera.cameraProfile.map { try HDRCameraProfileAssetStore.url(for: $0) }
            let snapshot = try RFB1Snapshot.hdr(
                hdr,
                inputType: "raw",
                camera: camera,
                cameraProfileURL: profileURL,
                cameraProcessingVersion: settings.processing.version,
                useCameraAI: settings.hdrCameraAIEnabled,
                cameraRawDetail: settings.rawDetail,
                cameraCaptureSharpening: settings.captureSharpening
            )
            applyStatus = paramChannel.apply(snapshot) { ptr, count in
                sony2fuji_apply_params_binary(session, ptr, count)
            }
        } else {
            let hasAnalog = settings.opticalDiffusionSettings.enabled || settings.filmEmulsionSettings.enabled
            if interactive && !hasAnalog {
                let snapshot = try encodeSessionSnapshot(
                    settings,
                    isRaster: false,
                    lut: lut,
                    includeDenoise: true,
                    aiDenoiseBlend: 1.0
                )
                applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
            } else {
                let json = try encodeSessionState(
                    settings,
                    isRaster: false,
                    lut: lut,
                    includeDenoise: true,
                    aiDenoiseBlend: 1.0
                )
                paramChannel.invalidate()
                applyStatus = json.withCString { sony2fuji_apply_params_json(session, $0) }
            }
        }
        guard applyStatus == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(applyStatus, url: url, settings: settings, lut: lut, output: nil)
        }
        let x0 = Float(max(0, min(1, normalizedRect.minX)))
        let y0 = Float(max(0, min(1, normalizedRect.minY)))
        let x1 = Float(max(0, min(1, normalizedRect.maxX)))
        let y1 = Float(max(0, min(1, normalizedRect.maxY)))
        var buffer = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&buffer) }
        let status = url.path.withCString { path in
            sony2fuji_session_render_capture_sharpening_mask_preview(
                session, path, x0, y0, x1, y1, UInt32(clampedEdge), &buffer
            )
        }
        if status == SONY2FUJI_STATUS_UNSUPPORTED { return nil }
        guard status == SONY2FUJI_STATUS_OK else {
            throw makeProcessingError(status, url: url, settings: settings, lut: lut, output: nil)
        }
        return try Self.wrapRGBABuffer(&buffer)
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

    static func metalIOSurfaceSupported(gpuMode: sony2fuji_gpu_mode) -> Bool {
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

    func dimensionKeys(for url: URL, settings: Adjustments, edge: Int?, referenceLongEdge: Int?, viewportPreview: Bool) -> (dim: SurfaceDimensionKey, native: NativeGeometryKey)? {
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

    func predictedSurfaceSize(for url: URL, settings: Adjustments, dimKey: SurfaceDimensionKey, nativeKey: NativeGeometryKey, isRaster: Bool, edge: Int?, referenceLongEdge: Int?) -> (width: Int, height: Int)? {
        if let exact = surfaceSizeCache[dimKey] {
            return exact
        }
        guard !isRaster else { return nil }
        let native: (width: Int, height: Int)
        if let cached = nativeGeometrySizeCache[nativeKey] {
            native = cached
        } else if (edge != nil || referenceLongEdge != nil),
                  let probed = probeHeaderNativeSize(for: url, settings: settings) {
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

    static func probeExportNativeSize(for url: URL, settings: Adjustments) -> (width: Int, height: Int)? {
        if !settings.lensSettings.isEnabled, !isX3fInput(url),
           let source = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
           let props = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
           let rawW = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
           let rawH = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
           rawW > 0, rawH > 0 {
            let orientation = (props[kCGImagePropertyOrientation] as? NSNumber)?.intValue ?? 1
            let oriented = (5...8).contains(orientation)
                ? CGSize(width: rawH, height: rawW)
                : CGSize(width: rawW, height: rawH)
            if let native = try? hdrNativeGeometrySize(oriented, geometry: settings.geometrySettings),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
        }
        if let info = try? HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: settings.processing.core),
           info.native.width > 0, info.native.height > 0 {
            let oriented = CGSize(width: Int(info.native.width), height: Int(info.native.height))
            if let native = try? hdrNativeGeometrySize(oriented, geometry: settings.geometrySettings),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
            return (Int(info.native.width), Int(info.native.height))
        }
        return nil
    }
}
