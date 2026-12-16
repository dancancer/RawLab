import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

extension Sony2FujiProcessor {
    struct RGBHistogram: Equatable {
        let width: Int
        let height: Int
        let counts: [UInt32]
        let peak: UInt32

        init?(width: Int, height: Int, counts: [UInt32]) {
            guard width > 0, height > 0, width <= UInt32.max, height <= UInt32.max,
                  counts.count == 768 else { return nil }
            let pixels = UInt64(width) * UInt64(height)
            guard pixels <= UInt32.max, (0..<3).allSatisfy({ channel in
                counts[(channel * 256)..<((channel + 1) * 256)].reduce(UInt64(0)) { $0 + UInt64($1) } == pixels
            }) else { return nil }
            self.width = width
            self.height = height
            self.counts = counts
            peak = counts.max()!
        }

        struct Segment: Equatable {
            let lower: Double
            let upper: Double
            let channels: Int
        }

        func segments(at bin: Int) -> [Segment] {
            guard (0..<256).contains(bin) else { return [] }
            let heights = (0..<3).map { Double(counts[$0 * 256 + bin]) / Double(peak) }
            let thresholds = Set(heights.filter { $0 > 0 }).sorted()
            var lower = 0.0
            return thresholds.map { upper in
                let channels = (0..<3).reduce(0) { $0 | (heights[$1] >= upper ? 1 << $1 : 0) }
                defer { lower = upper }
                return Segment(lower: lower, upper: upper, channels: channels)
            }
        }
    }

    struct RawWhiteBalance: Codable, Equatable {
        let temperature: Double
        let tint: Double
        let isCalibrated: Bool
    }

    func autoExposure(url: URL?, buffer: Buffer?, settings: RawSettings) throws -> Double {
        if let hdr = settings.hdr, hdr.mode == .hdr {
            guard let url else { throw HDRSettings.ModeError.unsupportedSource }
            guard gpuMode != SONY2FUJI_GPU_FORCE else {
                throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                    reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
            }
            return try withRawSession(reuse: false) { session in
                try hdrSources.autoExposure(url, settings: hdr, proRAWDecodeVersion: settings.proRAWDecodeVersion,
                    session: session, lensDatabase: lensDatabaseURL, processing: settings.processing.core,
                    rawDetail: settings.rawDetail)
            }
        }
        let inputType: sony2fuji_input_type
        if url != nil {
            inputType = SONY2FUJI_INPUT_RAW
        } else if let buffer {
            inputType = semanticInputType(for: buffer)
        } else {
            throw ProcessorError.rasterDecodeFailed
        }
        return try withRawSession(reuse: false, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: nil)
            var options = makeRenderOptions(inputType: inputType)
            var ev: Float = 0
            let status: sony2fuji_status
            if let url {
                status = url.path.withCString { path in
                    options.input_path = path
                    return editStateJSON.withCString { json in
                        sony2fuji_session_estimate_auto_exposure_json(session, &options, json, &ev)
                    }
                }
            } else if let buffer {
                options.input_width = UInt32(buffer.width)
                options.input_height = UInt32(buffer.height)
                options.input_pixel_format = buffer.pixelFormat
                options.input_color_space = SONY2FUJI_COLOR_SRGB
                options.input_is_linear = 0
                status = buffer.data.withUnsafeBytes { bytes in
                    options.input_pixels = bytes.baseAddress
                    return editStateJSON.withCString { json in
                        sony2fuji_session_estimate_auto_exposure_json(session, &options, json, &ev)
                    }
                }
            } else { throw ProcessorError.rasterDecodeFailed }
            guard status == SONY2FUJI_STATUS_OK else {
                if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: inputType, session: session) {
                    throw failure
                }
                if status == SONY2FUJI_STATUS_UNSUPPORTED,
                   sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU {
                    throw processingFailure(status, session: session)
                }
                let detail = sony2fuji_session_x3f_error(session).map { String(cString: $0) } ?? ""
                throw ProcessorError.processFailed(L10n.format("无法自动调整曝光：%@", detail.isEmpty ? statusMessage(status) : detail))
            }
            return Double(ev)
        }
    }

    func sampleHSL(url: URL?, buffer: Buffer?, settings: RawSettings, previewLongEdge: CGFloat,
                   lutURL: URL?, interactive: Bool, revision: HSLTargetRevision, point: CGPoint) throws -> HSLTargetSample {
        let inputType: sony2fuji_input_type
        let width: UInt32, height: UInt32
        if let url {
            // 仅确认源文件可读，原生尺寸由单次解包的 sony2fuji_session_render 自行读取。
            _ = try url.checkResourceIsReachable()
            inputType = SONY2FUJI_INPUT_RAW
            width = 0; height = 0
        } else if let buffer {
            inputType = semanticInputType(for: buffer)
            width = UInt32(buffer.width); height = UInt32(buffer.height)
        } else { throw ProcessorError.rasterDecodeFailed }
        return try withRawSessionChannel(reuse: url != nil, inputType: inputType) { session, paramChannel in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: settings.lensSettings)
            var options = makeRenderOptions(
                inputType: inputType,
                width: width,
                height: height,
                previewLongEdge: previewLongEdge,
                exportLongEdge: nil,
                interactive: interactive,
                viewportPreview: true
            )
            let hasAnalog = settings.opticalDiffusionSettings.enabled || settings.filmEmulsionSettings.enabled
            if interactive && !hasAnalog {
                let snapshot = try encodeSessionSnapshot(settings, inputType: inputType, lutPath: lutURL?.path)
                let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
                guard applyStatus == SONY2FUJI_STATUS_OK else {
                    return HSLTargetSample(revision: revision, availability: .failed, rgb: [], weights: [], preview: true)
                }
                if let url {
                    return url.path.withCString { path in
                        options.input_path = path
                        return HSLTargetSample.captureCommitted(session: session, options: &options,
                                                                revision: revision, x: point.x, y: point.y)
                    }
                }
                guard let buffer else {
                    return HSLTargetSample(revision: revision, availability: .failed, rgb: [], weights: [], preview: true)
                }
                options.input_width = UInt32(buffer.width); options.input_height = UInt32(buffer.height)
                options.input_pixel_format = buffer.pixelFormat; options.input_color_space = SONY2FUJI_COLOR_SRGB
                return buffer.data.withUnsafeBytes { bytes in
                    options.input_pixels = bytes.baseAddress
                    return HSLTargetSample.captureCommitted(session: session, options: &options,
                                                            revision: revision, x: point.x, y: point.y)
                }
            }
            paramChannel.invalidate()
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
            if let url {
                return url.path.withCString { path in
                    options.input_path = path
                    return HSLTargetSample.capture(session: session, options: &options, editStateJSON: editStateJSON,
                                                   revision: revision, x: point.x, y: point.y)
                }
            }
            guard let buffer else {
                return HSLTargetSample(revision: revision, availability: .failed, rgb: [], weights: [], preview: true)
            }
            options.input_width = UInt32(buffer.width); options.input_height = UInt32(buffer.height)
            options.input_pixel_format = buffer.pixelFormat; options.input_color_space = SONY2FUJI_COLOR_SRGB
            return buffer.data.withUnsafeBytes { bytes in
                options.input_pixels = bytes.baseAddress
                return HSLTargetSample.capture(session: session, options: &options, editStateJSON: editStateJSON,
                                               revision: revision, x: point.x, y: point.y)
            }
        }
    }

    func sampleWBProbe(url: URL?, buffer: Buffer?, settings: RawSettings, previewLongEdge: CGFloat,
                       lutURL: URL?, interactive: Bool, point: CGPoint) throws -> (availability: sony2fuji_wb_probe_availability, temperature: Double, tint: Double) {
        let inputType: sony2fuji_input_type
        let width: UInt32, height: UInt32
        if let url {
            _ = try url.checkResourceIsReachable()
            inputType = SONY2FUJI_INPUT_RAW
            width = 0; height = 0
        } else if let buffer {
            inputType = semanticInputType(for: buffer)
            width = UInt32(buffer.width); height = UInt32(buffer.height)
        } else { throw ProcessorError.rasterDecodeFailed }
        return try withRawSession(reuse: url != nil, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
            var options = makeRenderOptions(
                inputType: inputType,
                width: width,
                height: height,
                previewLongEdge: previewLongEdge,
                exportLongEdge: nil,
                interactive: interactive,
                viewportPreview: true
            )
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
            let status: sony2fuji_status = editStateJSON.withCString { json in
                if let url {
                    return url.path.withCString { path in
                        options.input_path = path
                        return sony2fuji_session_sample_wb_probe_json(session, &options, json, &query, &result)
                    }
                }
                guard let buffer else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
                options.input_width = UInt32(buffer.width); options.input_height = UInt32(buffer.height)
                options.input_pixel_format = buffer.pixelFormat; options.input_color_space = SONY2FUJI_COLOR_SRGB
                return buffer.data.withUnsafeBytes { bytes in
                    options.input_pixels = bytes.baseAddress
                    return sony2fuji_session_sample_wb_probe_json(session, &options, json, &query, &result)
                }
            }
            if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: inputType, session: session) {
                throw failure
            }
            guard status == SONY2FUJI_STATUS_OK else { throw processingFailure(status, session: session) }
            return (result.availability, Double(result.temperature), Double(result.tint))
        }
    }

    func migrateProcessing(url: URL, isRaw: Bool, settings: RawSettings, lutURL: URL?,
                           cancellation: ProcessingMigrationCancellation) throws -> ProcessingMigrationOutcome {
        guard !settings.isHDREditing, settings.masterRecipeID == nil, (1...2).contains(settings.processing.version) else {
            throw ProcessorError.processFailed(L10n.text("此照片的调整保留原处理版本。"))
        }
        let raster = isRaw ? nil : try loadRasterBuffer(url: url, applyingOrientation: true).buffer
        let inputType = raster.map { semanticInputType(for: $0) } ?? SONY2FUJI_INPUT_RAW
        return try withRawSession(reuse: false, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: raster?.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
            var options = makeRenderOptions(inputType: inputType, interactive: false, viewportPreview: false)
            let context = Unmanaged.passUnretained(cancellation).toOpaque()
            _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
                guard let pointer else { return 0 }
                return Unmanaged<ProcessingMigrationCancellation>.fromOpaque(pointer).takeUnretainedValue().isCancelled ? 1 : 0
            }, context)
            defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
            var native = sony2fuji_processing_migration_result()
            let status = editStateJSON.withCString { json in
                if let raster {
                    options.input_width = UInt32(raster.width); options.input_height = UInt32(raster.height)
                    options.input_pixel_format = raster.pixelFormat
                    options.input_color_space = SONY2FUJI_COLOR_SRGB
                    options.input_is_linear = 0
                    return raster.data.withUnsafeBytes { bytes in
                        options.input_pixels = bytes.baseAddress
                        return sony2fuji_session_migrate_processing_json(session, &options, json, &native)
                    }
                }
                return url.path.withCString { path in
                    options.input_path = path
                    return sony2fuji_session_migrate_processing_json(session, &options, json, &native)
                }
            }
            guard status == SONY2FUJI_STATUS_OK else { throw processingFailure(status, input: url, look: lutURL, session: session) }
            return ProcessingMigrationOutcome(native)
        }
    }

    func histogramFromNativeStats(_ stats: sony2fuji_image_stats_result_v1) -> RGBHistogram? {
        let w = Int(stats.width), h = Int(stats.height)
        guard w > 0, h > 0 else { return nil }
        let counts: [UInt32] = withUnsafeBytes(of: stats.bins) { raw in
            Array(raw.bindMemory(to: UInt32.self).prefix(768))
        }
        return RGBHistogram(width: w, height: h, counts: counts)
    }

    func computeRGBHistogram(from buffer: Buffer) -> RGBHistogram? {
        guard buffer.width > 0, buffer.height > 0, buffer.stride > 0,
              buffer.width <= UInt32.max, buffer.height <= UInt32.max,
              buffer.stride <= UInt32.max else { return nil }
        var counts = [UInt32](repeating: 0, count: 768)
        var shadows: UInt32 = 0, highlights: UInt32 = 0
        // Data 在闭包内持有显示像素；统计独立于照片 GPU 模式，不上传或读取截图。
        let status = buffer.withCBuffer { cBuffer in
            counts.withUnsafeMutableBufferPointer { pointer in
                sony2fuji_analyze_image(&cBuffer, SONY2FUJI_GPU_OFF, pointer.baseAddress,
                                       &shadows, &highlights, nil)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return RGBHistogram(width: buffer.width, height: buffer.height, counts: counts)
    }
}
