import RawLabKit
import RawLabNativeTypes
import Foundation

extension HDRImage {
    private static func privacyPolicyFlags(includeLocation: Bool, includeSerialNumbers: Bool) -> UInt32 {
        (includeLocation ? UInt32(SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION) : 0) |
        (includeSerialNumbers ? UInt32(SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS) : 0)
    }

    func exportJPEG(to output: URL, baseColor: HDRRecipe.BaseColor = .displayP3,
                    jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                    includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                    session: OpaquePointer? = nil, cancelled: (() -> Bool)? = nil,
                    progress: ((Double) -> Void)? = nil) throws {
        try exportGainMap(to: output, baseColor: baseColor, heif: false, jpegQuality: jpegQuality,
                          includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                          session: session, cancelled: cancelled, progress: progress)
    }

    static var heifExportAvailable: Bool { sony2fuji_hdr_heif_export_available() != 0 }

    func exportHEIF(to output: URL, baseColor: HDRRecipe.BaseColor = .displayP3,
                    jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                    includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                    session: OpaquePointer? = nil, cancelled: (() -> Bool)? = nil,
                    progress: ((Double) -> Void)? = nil) throws {
        try exportGainMap(to: output, baseColor: baseColor, heif: true, jpegQuality: jpegQuality,
                          includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                          session: session, cancelled: cancelled, progress: progress)
    }

    @discardableResult
    static func exportTiled(_ url: URL, info: HDRSourceInfo, settings: HDRSettings, output: URL,
                           longEdge: Int?, outputSharpening: OutputSharpening = .off, format: UInt32,
                           jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                           includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                           session: OpaquePointer,
                           rawDetail: Bool = true,
                           captureSharpening: CaptureSharpeningSettings? = nil,
                           cancelled: () -> Bool = { false },
                           progress: ((Double) -> Void)? = nil) throws -> sony2fuji_hdr_stream_result_v1 {
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_FINAL, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
        return try withoutActuallyEscaping(cancelled) { predicate in
            if predicate() || Task.isCancelled { throw CancellationError() }
            let decodeWeight = info.isCameraRAW ? 0.35 : 0.0
            let source = info.isCameraRAW ? try decode(
                url, info: info, intent: SONY2FUJI_INTENT_FINAL,
                session: session, camera: settings.cameraDevelopmentSettings,
                rawDetail: rawDetail,
                captureSharpening: captureSharpening,
                deferSdr: !info.isProRAW,
                progress: progress.map { report in { report($0 * decodeWeight) } },
                cancelled: predicate
            ) : nil
            if info.isCameraRAW, (try? HDRSourceInfo.CameraStamp(url)) != info.cameraStamp {
                throw HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    reason: UInt32(SONY2FUJI_HDR_REASON_SOURCE_CHANGED), field: UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
            }
            var config = sony2fuji_hdr_export_config_v1()
            config.version = 1; config.struct_size = UInt32(MemoryLayout.size(ofValue: config))
            config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality)); config.base_color = UInt32(SONY2FUJI_HDR_COLOR_DISPLAY_P3)
            config.metadata_policy = UInt32(SONY2FUJI_HDR_METADATA_ISO) |
                Self.privacyPolicyFlags(includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
            config.source_sha256 = info.native.source_sha256
            var result = sony2fuji_hdr_stream_result_v1()
            result.version = 1; result.struct_size = UInt32(MemoryLayout.size(ofValue: result))
            var diagnostic = emptyDiagnostic()
            let tiledProgress: ((Double) -> Void)? = progress.map { report in
                { fraction in report(decodeWeight + fraction * (1.0 - decodeWeight)) }
            }
            let status = try withSessionCallbacks(session, cancelled: predicate, progress: tiledProgress) {
                url.path.withCString { original in output.path.withCString { destination in
                    FileManager.default.temporaryDirectory.path.withCString { temporary in
                        config.metadata_source_path = info.isCameraRAW ? nil : original
                        let perform = { (pair: UnsafePointer<sony2fuji_hdr_image_pair_v1>?) in
                            editStateJSON.withCString { json in
                                sony2fuji_hdr_export_tiled_json(session, pair, nil, original, &options, json, &config, format,
                                    temporary, destination, &result, &diagnostic)
                            }
                        }
                        return source.map { $0.withPair { perform($0) } } ?? perform(nil)
                    }
                } }
            }
            if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
            guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
            return result
        }
    }

    @discardableResult
    static func exportProRAWStream(
        url: URL,
        info: HDRSourceInfo,
        settings: HDRSettings,
        output: URL,
        longEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        keepHDR: Bool,
        jpegQuality: Int = ExportJPEGQuality.defaultQuality,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false,
        session: OpaquePointer,
        temporaryRoot: URL = FileManager.default.temporaryDirectory,
        cancelled: () -> Bool = { false },
        progress: ((Double) -> Void)? = nil
    ) throws -> sony2fuji_hdr_stream_result_v1 {
        guard info.isProRAW, settings.cameraDevelopmentSettings.isDefault else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_FINAL, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
        var config = sony2fuji_hdr_export_config_v1()
        config.version = 1
        config.struct_size = UInt32(MemoryLayout.size(ofValue: config))
        config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.base_color = UInt32(SONY2FUJI_HDR_COLOR_DISPLAY_P3)
        config.metadata_policy = UInt32(SONY2FUJI_HDR_METADATA_ISO_XMP) |
            Self.privacyPolicyFlags(includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        config.source_sha256 = info.native.source_sha256
        var result = sony2fuji_hdr_stream_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout.size(ofValue: result))
        var diagnostic = emptyDiagnostic()
        let status = try withoutActuallyEscaping(cancelled) { cancelFn in
            try withSessionCallbacks(session, cancelled: cancelFn, progress: progress) {
                url.path.withCString { sourcePath in
                    output.path.withCString { outputPath in
                        temporaryRoot.path.withCString { temporaryPath in
                            editStateJSON.withCString { json in
                                config.metadata_source_path = sourcePath
                                return sony2fuji_hdr_export_apple_proraw_json(
                                    session, sourcePath, &options, json, &config,
                                    keepHDR ? 1 : 0, temporaryPath, outputPath,
                                    &result, &diagnostic
                                )
                            }
                        }
                    }
                }
            }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return result
    }

    @discardableResult
    static func exportRasterStream(
        url: URL,
        info: HDRSourceInfo,
        settings: HDRSettings,
        output: URL,
        longEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        keepHDR: Bool = true,
        baseColor: HDRRecipe.BaseColor = .displayP3,
        jpegQuality: Int = ExportJPEGQuality.defaultQuality,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false,
        session: OpaquePointer,
        temporaryRoot: URL = FileManager.default.temporaryDirectory,
        cancelled: () -> Bool = { false },
        progress: ((Double) -> Void)? = nil
    ) throws -> sony2fuji_hdr_stream_result_v1 {
        guard !info.isCameraRAW, !info.isProRAW else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_FINAL, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
        var config = sony2fuji_hdr_export_config_v1()
        config.version = 1
        config.struct_size = UInt32(MemoryLayout.size(ofValue: config))
        config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.base_color = UInt32(baseColor == .displayP3 ? SONY2FUJI_HDR_COLOR_DISPLAY_P3 : SONY2FUJI_HDR_COLOR_SRGB)
        config.metadata_policy = UInt32(SONY2FUJI_HDR_METADATA_ISO_XMP) |
            Self.privacyPolicyFlags(includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        config.source_sha256 = info.native.source_sha256
        var result = sony2fuji_hdr_stream_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout.size(ofValue: result))
        var diagnostic = emptyDiagnostic()
        let status = try withoutActuallyEscaping(cancelled) { cancelFn in
            try withSessionCallbacks(session, cancelled: cancelFn, progress: progress) {
                url.path.withCString { sourcePath in
                    output.path.withCString { outputPath in
                        temporaryRoot.path.withCString { temporaryPath in
                            editStateJSON.withCString { json in
                                config.metadata_source_path = sourcePath
                                return sony2fuji_hdr_export_raster_stream_json(
                                    session, sourcePath, &options, json, &config,
                                    keepHDR ? 1 : 0, temporaryPath, outputPath,
                                    &result, &diagnostic
                                )
                            }
                        }
                    }
                }
            }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return result
    }

    private func makeExportConfig(baseColor: HDRRecipe.BaseColor, heif: Bool,
                                  jpegQuality: Int, includeLocation: Bool, includeSerialNumbers: Bool) -> sony2fuji_hdr_export_config_v1 {
        var config = sony2fuji_hdr_export_config_v1()
        config.version = 1
        config.struct_size = UInt32(MemoryLayout.size(ofValue: config))
        config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.base_color = UInt32(baseColor == .displayP3 ? SONY2FUJI_HDR_COLOR_DISPLAY_P3 : SONY2FUJI_HDR_COLOR_SRGB)
        config.metadata_policy = UInt32(heif ? SONY2FUJI_HDR_METADATA_ISO : SONY2FUJI_HDR_METADATA_ISO_XMP) |
            Self.privacyPolicyFlags(includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        config.source_sha256 = storage.source_sha256
        return config
    }

    private func makeSDRExportConfig(format: sony2fuji_output_format, jpegQuality: Int,
                                     includeLocation: Bool, includeSerialNumbers: Bool) -> sony2fuji_hdr_sdr_export_config_v2 {
        var config = sony2fuji_hdr_sdr_export_config_v2()
        config.base.version = UInt32(SONY2FUJI_HDR_VERSION)
        config.base.struct_size = UInt32(MemoryLayout.size(ofValue: config))
        config.base.output_format = UInt32(format.rawValue)
        config.base.quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.base.source_sha256 = storage.source_sha256
        config.metadata_policy = Self.privacyPolicyFlags(includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        return config
    }

    private func exportGainMap(to output: URL, baseColor: HDRRecipe.BaseColor, heif: Bool,
                               jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                               includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                               session: OpaquePointer? = nil, cancelled: (() -> Bool)? = nil,
                               progress: ((Double) -> Void)? = nil) throws {
        var config = makeExportConfig(baseColor: baseColor, heif: heif, jpegQuality: jpegQuality,
                                      includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        var diagnostic=Self.emptyDiagnostic()
        let status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
            sourceURL.path.withCString { source in output.path.withCString { destination in
                config.metadata_source_path = sourceInfo.isCameraRAW ? nil : source
                return withPair {
                    heif ? sony2fuji_hdr_export_heif_with_session(session, $0, &config, destination, &diagnostic)
                        : sony2fuji_hdr_export_jpeg_with_session(session, $0, &config, destination, &diagnostic)
                }
            } }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status==SONY2FUJI_STATUS_OK else { throw Self.failure(status,diagnostic) }
    }

    func renderAndExportJPEG(session: OpaquePointer, settings: HDRSettings, intent: sony2fuji_intent = SONY2FUJI_INTENT_FINAL,
                             longEdge: Int? = nil, outputSharpening: OutputSharpening = .off,
                             to output: URL, baseColor: HDRRecipe.BaseColor = .displayP3,
                             jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                             includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                             cancelled: (() -> Bool)? = nil,
                             progress: ((Double) -> Void)? = nil) throws {
        try renderAndExportGainMap(session: session, settings: settings, intent: intent, longEdge: longEdge,
                                   outputSharpening: outputSharpening, to: output, baseColor: baseColor, heif: false,
                                   jpegQuality: jpegQuality, includeLocation: includeLocation,
                                   includeSerialNumbers: includeSerialNumbers, cancelled: cancelled, progress: progress)
    }

    func renderAndExportHEIF(session: OpaquePointer, settings: HDRSettings, intent: sony2fuji_intent = SONY2FUJI_INTENT_FINAL,
                             longEdge: Int? = nil, outputSharpening: OutputSharpening = .off,
                             to output: URL, baseColor: HDRRecipe.BaseColor = .displayP3,
                             jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                             includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                             cancelled: (() -> Bool)? = nil,
                             progress: ((Double) -> Void)? = nil) throws {
        try renderAndExportGainMap(session: session, settings: settings, intent: intent, longEdge: longEdge,
                                   outputSharpening: outputSharpening, to: output, baseColor: baseColor, heif: true,
                                   jpegQuality: jpegQuality, includeLocation: includeLocation,
                                   includeSerialNumbers: includeSerialNumbers, cancelled: cancelled, progress: progress)
    }

    private func renderAndExportGainMap(session: OpaquePointer, settings: HDRSettings, intent: sony2fuji_intent,
                                        longEdge: Int?, outputSharpening: OutputSharpening,
                                        to output: URL, baseColor: HDRRecipe.BaseColor, heif: Bool,
                                        jpegQuality: Int, includeLocation: Bool, includeSerialNumbers: Bool,
                                        cancelled: (() -> Bool)?, progress: ((Double) -> Void)?) throws {
        var options = try Self.makeRenderOptions(intent: intent, longEdge: longEdge)
        let editStateJSON = try Self.hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
        var config = makeExportConfig(baseColor: baseColor, heif: heif, jpegQuality: jpegQuality,
                                      includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        var diagnostic = Self.emptyDiagnostic()
        let status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
            sourceURL.path.withCString { source in output.path.withCString { destination in
                config.metadata_source_path = sourceInfo.isCameraRAW ? nil : source
                return withPair { pair in
                    editStateJSON.withCString { json in
                        heif
                            ? sony2fuji_hdr_render_export_heif_json(session, pair, &options, json, &config, destination, nil, &diagnostic)
                            : sony2fuji_hdr_render_export_jpeg_json(session, pair, &options, json, &config, destination, nil, &diagnostic)
                    }
                }
            } }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status == SONY2FUJI_STATUS_OK else { throw Self.failure(status, diagnostic) }
    }

    func renderAndExportSDR(session: OpaquePointer, settings: HDRSettings, intent: sony2fuji_intent = SONY2FUJI_INTENT_FINAL,
                            longEdge: Int? = nil, outputSharpening: OutputSharpening = .off,
                            to output: URL, format: sony2fuji_output_format,
                            jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                            includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                            cancelled: (() -> Bool)? = nil,
                            progress: ((Double) -> Void)? = nil) throws {
        var options = try Self.makeRenderOptions(intent: intent, longEdge: longEdge)
        let editStateJSON = try Self.hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
        var config = makeSDRExportConfig(format: format, jpegQuality: jpegQuality,
                                         includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        var diagnostic = Self.emptyDiagnostic()
        let status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
            sourceURL.path.withCString { source in output.path.withCString { destination in
                config.base.metadata_source_path = sourceInfo.isCameraRAW || format == SONY2FUJI_OUTPUT_DNG && sourceInfo.isProRAW ? nil : source
                return withUnsafePointer(to: config) { ptr in
                    ptr.withMemoryRebound(to: sony2fuji_hdr_sdr_export_config_v1.self, capacity: 1) { basePtr in
                        withPair { pair in
                            editStateJSON.withCString { json in
                                sony2fuji_hdr_render_export_sdr_json(session, pair, &options, json, basePtr, destination, &diagnostic)
                            }
                        }
                    }
                }
            } }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status == SONY2FUJI_STATUS_OK else { throw Self.failure(status, diagnostic) }
    }

    func exportSDR(to output: URL, format: sony2fuji_output_format,
                   jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                   includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                   session: OpaquePointer? = nil, cancelled: (() -> Bool)? = nil,
                   progress: ((Double) -> Void)? = nil) throws {
        var config = makeSDRExportConfig(format: format, jpegQuality: jpegQuality,
                                         includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers)
        var diagnostic=Self.emptyDiagnostic()
        let status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
            sourceURL.path.withCString { source in output.path.withCString { destination in
                config.base.metadata_source_path = sourceInfo.isCameraRAW || format == SONY2FUJI_OUTPUT_DNG && sourceInfo.isProRAW ? nil : source
                return withUnsafePointer(to: config) { ptr in
                    ptr.withMemoryRebound(to: sony2fuji_hdr_sdr_export_config_v1.self, capacity: 1) { basePtr in
                        withPair { sony2fuji_hdr_export_sdr_with_session(session, $0, basePtr, destination, &diagnostic) }
                    }
                }
            } }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status==SONY2FUJI_STATUS_OK else { throw Self.failure(status,diagnostic) }
    }

}
