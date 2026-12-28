import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

extension Sony2FujiProcessor {
    enum HDRPhotoFormat { case sdrJPEG, sdrPNG, sdrTIFF, hdrJPEG, hdrHEIF }

    func exportHDR(url: URL, settings: HDRSettings, output: URL, longEdge: Int? = nil,
                   outputSharpening: OutputSharpening = .off,
                   processing: ProcessingIdentity = .current,
                   rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
                   proRAWDecodeVersion: Int? = nil, format: HDRPhotoFormat,
                   jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                   includeLocation: Bool = false,
                   includeSerialNumbers: Bool = false,
                   progress: ((Double) -> Void)? = nil,
                   cancelled: () -> Bool = { false }) throws {
        if format == .sdrTIFF {
            throw ProcessorError.unsupportedHDRTIFF
        }
        guard settings.mode == .hdr, settings.isValid else { throw HDRNativeError.invalidSettings }
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        let quality = ExportJPEGQuality.clamped(jpegQuality)
        if format == .hdrHEIF {
            try exportTiledHDR(url: url, settings: settings, output: output, longEdge: longEdge,
                outputSharpening: outputSharpening, processing: processing, rawDetail: rawDetail, captureSharpening: captureSharpening,
                proRAWDecodeVersion: proRAWDecodeVersion, format: UInt32(SONY2FUJI_HDR_TILED_HEIF),
                jpegQuality: quality,
                includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                progress: progress, cancelled: cancelled)
            return
        }
        if (format == .sdrJPEG || format == .hdrJPEG), url.pathExtension.lowercased() == "dng",
           let info = try HDRSourceInfo.probeRAW(url, processing: processing.core), info.isProRAW {
            try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion)
            hdrSources.clear()
            try withRawSession(reuse: false, inputType: SONY2FUJI_INPUT_DISPLAY_BUFFER) { session in
                _ = try HDRImage.exportProRAWStream(url: url, info: info, settings: settings, output: output,
                    longEdge: longEdge, outputSharpening: outputSharpening,
                    keepHDR: format == .hdrJPEG,
                    jpegQuality: quality,
                    includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                    session: session,
                    cancelled: cancelled, progress: progress)
            }
            return
        }
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing.core) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        if info.isProRAW {
            try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion)
            hdrSources.clear()
        }
        let inputType = info.isCameraRAW ? SONY2FUJI_INPUT_RAW : SONY2FUJI_INPUT_DISPLAY_BUFFER
        try withoutActuallyEscaping(cancelled) { cancelled in
            try withRawSession(reuse: false, inputType: inputType) { session in
                let decodeWeight = 0.4
                let isIdentity = settings.isIdentity && longEdge == nil && outputSharpening == .off
                let exportProgress: ((Double) -> Void)? = progress.map { report in
                    { report(decodeWeight + $0 * (1.0 - decodeWeight)) }
                }
                if format == .hdrJPEG && !info.isCameraRAW && !info.isProRAW {
                    do {
                        let source = try HDRImage.decode(
                            url, info: info, intent: SONY2FUJI_INTENT_FINAL,
                            session: session, camera: settings.cameraDevelopmentSettings,
                            rawDetail: rawDetail, captureSharpening: captureSharpening,
                            progress: progress.map { report in { report($0 * decodeWeight) } },
                            cancelled: cancelled
                        )
                        if cancelled() { throw CancellationError() }
                        if isIdentity {
                            try source.exportJPEG(to: output,
                                                  jpegQuality: quality,
                                                  includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                  session: session, cancelled: cancelled, progress: exportProgress)
                        } else {
                            try source.renderAndExportJPEG(session: session, settings: settings, longEdge: longEdge,
                                                           outputSharpening: outputSharpening, to: output,
                                                           jpegQuality: quality,
                                                           includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                           cancelled: cancelled, progress: exportProgress)
                        }
                        return
                    } catch let error as HDRNativeError where error.status == SONY2FUJI_STATUS_OUT_OF_MEMORY || error.reason == UInt32(SONY2FUJI_HDR_REASON_OUT_OF_MEMORY) {
                        hdrSources.clear()
                        _ = try HDRImage.exportRasterStream(
                            url: url, info: info, settings: settings, output: output,
                            longEdge: longEdge, outputSharpening: outputSharpening,
                            keepHDR: true, jpegQuality: quality,
                            includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                            session: session, cancelled: cancelled, progress: progress
                        )
                        return
                    }
                }
                let source = try HDRImage.decode(
                    url, info: info, intent: SONY2FUJI_INTENT_FINAL,
                    session: session, camera: settings.cameraDevelopmentSettings,
                    rawDetail: rawDetail, captureSharpening: captureSharpening,
                    deferSdr: info.isCameraRAW && !info.isProRAW,
                    progress: progress.map { report in { report($0 * decodeWeight) } },
                    cancelled: cancelled
                )
                if cancelled() { throw CancellationError() }
                switch format {
                case .sdrJPEG:
                    if isIdentity {
                        try source.exportSDR(to: output, format: SONY2FUJI_OUTPUT_JPEG,
                                             jpegQuality: quality,
                                             includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                             session: session, cancelled: cancelled, progress: exportProgress)
                    } else {
                        try source.renderAndExportSDR(session: session, settings: settings, longEdge: longEdge,
                                                      outputSharpening: outputSharpening, to: output,
                                                      format: SONY2FUJI_OUTPUT_JPEG, jpegQuality: quality,
                                                      includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                      cancelled: cancelled, progress: exportProgress)
                    }
                case .sdrPNG:
                    if isIdentity {
                        try source.exportSDR(to: output, format: SONY2FUJI_OUTPUT_PNG,
                                             includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                             session: session, cancelled: cancelled, progress: exportProgress)
                    } else {
                        try source.renderAndExportSDR(session: session, settings: settings, longEdge: longEdge,
                                                      outputSharpening: outputSharpening, to: output,
                                                      format: SONY2FUJI_OUTPUT_PNG,
                                                      includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                      cancelled: cancelled, progress: exportProgress)
                    }
                case .sdrTIFF:
                    throw ProcessorError.unsupportedHDRTIFF
                case .hdrJPEG:
                    if isIdentity {
                        try source.exportJPEG(to: output,
                                              jpegQuality: quality,
                                              includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                              session: session, cancelled: cancelled, progress: exportProgress)
                    } else {
                        try source.renderAndExportJPEG(session: session, settings: settings, longEdge: longEdge,
                                                       outputSharpening: outputSharpening, to: output,
                                                       jpegQuality: quality,
                                                       includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                       cancelled: cancelled, progress: exportProgress)
                    }
                case .hdrHEIF:
                    if isIdentity {
                        try source.exportHEIF(to: output,
                                              jpegQuality: quality,
                                              includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                              session: session, cancelled: cancelled, progress: exportProgress)
                    } else {
                        try source.renderAndExportHEIF(session: session, settings: settings, longEdge: longEdge,
                                                       outputSharpening: outputSharpening, to: output,
                                                       jpegQuality: quality,
                                                       includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                                                       cancelled: cancelled, progress: exportProgress)
                    }
                }
            }
        }
    }

    func exportHDRDNG(url: URL, settings: HDRSettings, output: URL, longEdge: Int? = nil,
                      processing: ProcessingIdentity = .current, rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil, proRAWDecodeVersion: Int? = nil,
                      progress: ((Double) -> Void)? = nil,
                      cancelled: () -> Bool = { false }) throws {
        guard settings.mode == .hdr, settings.isValid else { throw HDRNativeError.invalidSettings }
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        try exportTiledHDR(url: url, settings: settings, output: output, longEdge: longEdge, processing: processing,
            rawDetail: rawDetail, captureSharpening: captureSharpening, proRAWDecodeVersion: proRAWDecodeVersion, format: UInt32(SONY2FUJI_HDR_TILED_SDR_DNG),
            progress: progress, cancelled: cancelled)
    }

    private func exportTiledHDR(url: URL, settings: HDRSettings, output: URL, longEdge: Int?,
                                outputSharpening: OutputSharpening = .off,
                                processing: ProcessingIdentity, rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil, proRAWDecodeVersion: Int?, format: UInt32,
                                jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                                includeLocation: Bool = false, includeSerialNumbers: Bool = false,
                                progress: ((Double) -> Void)? = nil,
                                cancelled: () -> Bool) throws {
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing.core) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        let inputType = info.isCameraRAW ? SONY2FUJI_INPUT_RAW : SONY2FUJI_INPUT_DISPLAY_BUFFER
        try withRawSession(reuse: false, inputType: inputType) { session in
            let effectiveSharpening: OutputSharpening = format == UInt32(SONY2FUJI_HDR_TILED_SDR_DNG) ? .off : outputSharpening
            if info.isProRAW {
                try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion)
                hdrSources.clear()
            }
            _ = try HDRImage.exportTiled(url, info: info, settings: settings, output: output,
                longEdge: longEdge, outputSharpening: effectiveSharpening, format: format,
                jpegQuality: jpegQuality,
                includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                session: session, rawDetail: rawDetail, captureSharpening: captureSharpening, cancelled: cancelled, progress: progress)
        }
    }

    func processHDR(url: URL,settings: HDRSettings,previewLongEdge: Int?, exportLongEdge: Int? = nil,
                    outputSharpening: OutputSharpening = .off,
                    processing: ProcessingIdentity = .current,
                    rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
                    proRAWDecodeVersion: Int? = nil,
                    interactive: Bool = false,
                    sessionOverride: OpaquePointer? = nil,
                    progress: ((Double) -> Void)? = nil,
                    cancelled: () -> Bool = { false }) throws -> HDRImage {
        try withoutActuallyEscaping(cancelled) { cancelled in
            guard settings.mode == .hdr,settings.isValid else { throw HDRNativeError.invalidSettings }
            guard gpuMode != SONY2FUJI_GPU_FORCE else {
                throw HDRNativeError(status:SONY2FUJI_STATUS_UNSUPPORTED,reason:UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU),field:UInt32(SONY2FUJI_HDR_FIELD_SESSION))
            }
            guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing.core) else {
                throw HDRSettings.ModeError.unsupportedSource
            }
            if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion) }
            if previewLongEdge == nil, info.isProRAW { hdrSources.clear() }
            let inputType = info.isCameraRAW ? SONY2FUJI_INPUT_RAW : SONY2FUJI_INPUT_DISPLAY_BUFFER
            let effectiveSharpening: OutputSharpening = previewLongEdge == nil ? outputSharpening : .off
            let useBinaryChannel = interactive && previewLongEdge != nil && exportLongEdge == nil
            let effectiveCaptureSharpening: CaptureSharpeningSettings = info.cameraProcessingVersion == SONY2FUJI_PROCESSING_FRONTEND_V4
                ? (captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail))
                : .v4LegacyDefault
            let reportKey: PreviewSession.HDRCaptureSharpeningReportKey? = info.isCameraRAW ? previewLongEdge.map {
                let sourceEdge = !info.isProRAW ? $0 : settings.geometry.isIdentity ? max(1280, $0) : HDRSourceInfo.proRAWPreviewLimit
                return PreviewSession.HDRCaptureSharpeningReportKey(
                    url: url.standardizedFileURL,
                    cameraStamp: info.cameraStamp,
                    cameraProcessingVersion: info.cameraProcessingVersion.rawValue,
                    captureSharpening: effectiveCaptureSharpening,
                    camera: settings.cameraDevelopmentSettings,
                    edge: sourceEdge
                )
            } : nil
            let run: (OpaquePointer, RFB1SessionChannelState) throws -> HDRImage = { session, paramChannel in
                let decodeWeight = 0.4
                let source = try previewLongEdge.map {
                    try hdrPreviewSource(url, info: info, settings: settings, edge: $0, session: session, rawDetail: rawDetail, captureSharpening: captureSharpening, cancelled: cancelled)
                } ?? HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_FINAL,
                                     session:session, camera:settings.cameraDevelopmentSettings,
                                     rawDetail:rawDetail, captureSharpening: captureSharpening,
                                     progress: progress.map { report in { report($0 * decodeWeight) } },
                                     cancelled:cancelled)
                if cancelled() { throw CancellationError() }
                if settings.isIdentity && exportLongEdge==nil && effectiveSharpening == .off &&
                    (previewLongEdge == nil || max(source.width, source.height) <= previewLongEdge!) {
                    self.previewSession.recordHDRCaptureSharpeningReport(
                        info.isCameraRAW ? self.readCaptureSharpeningReport(from: session) : nil,
                        for: reportKey
                    )
                    progress?(1.0)
                    return source
                }
                if !useBinaryChannel { paramChannel.invalidate() }
                let result = try source.rendered(
                    session:session, settings:settings,
                    intent:previewLongEdge==nil ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW,
                    longEdge:previewLongEdge ?? exportLongEdge,
                    outputSharpening: effectiveSharpening,
                    cancelled: cancelled,
                    progress: progress.map { report in { report(decodeWeight + $0 * (1.0 - decodeWeight)) } },
                    paramChannel: useBinaryChannel ? paramChannel : nil)
                if cancelled() { throw CancellationError() }
                self.previewSession.recordHDRCaptureSharpeningReport(
                    info.isCameraRAW ? self.readCaptureSharpeningReport(from: session) : nil,
                    for: reportKey
                )
                return result
            }
            if let sessionOverride { return try run(sessionOverride, RFB1SessionChannelState()) }
            return try withRawSessionChannel(reuse: false, inputType: inputType, body: run)
        }
    }

    func processHDRROI(
        url: URL,
        settings: HDRSettings,
        roi: HDRViewportROI,
        processing: ProcessingIdentity = .current,
        rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
        proRAWDecodeVersion: Int? = nil,
        cancelled: () -> Bool = { false }
    ) throws -> HDRROIRenderOutput {
        guard settings.mode == .hdr, settings.isValid else { throw HDRNativeError.invalidSettings }
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                                 reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU),
                                 field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing.core) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion) }
        if cancelled() { throw CancellationError() }
        let inputType = info.isCameraRAW ? SONY2FUJI_INPUT_RAW : SONY2FUJI_INPUT_DISPLAY_BUFFER
        return try withRawSession(reuse: true, inputType: inputType) { session in
            if info.isCameraRAW {
                let rendered = try HDRImage.renderCameraRawROI(
                    session: session, url: url, info: info,
                    settings: settings, roi: roi, longEdge: nil, rawDetail: rawDetail, captureSharpening: captureSharpening
                )
                return HDRROIRenderOutput(image: rendered.image, roi: rendered.result)
            }
            let rendered = try HDRImage.renderFileROI(
                session: session, url: url, info: info,
                settings: settings, roi: roi, longEdge: nil
            )
            return HDRROIRenderOutput(image: rendered.image, roi: rendered.result)
        }
    }

    private func hdrPreviewSource(_ url: URL, info: HDRSourceInfo, settings: HDRSettings, edge: Int,
                                  session: OpaquePointer, rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil, cancelled: () -> Bool = { false }) throws -> HDRImage {
        let sourceEdge = !info.isProRAW ? edge : settings.geometry.isIdentity ? max(1280, edge) : HDRSourceInfo.proRAWPreviewLimit
        return try hdrSources.preview(url, info: info, longEdge: sourceEdge,
            session: info.isCameraRAW ? session : nil, camera: settings.cameraDevelopmentSettings,
            lensDatabase: lensDatabaseURL, rawDetail: rawDetail, captureSharpening: captureSharpening, cancelled: cancelled)
    }

    func sampleHDRHSL(url: URL, settings: HDRSettings, processing: ProcessingIdentity,
                      rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
                      proRAWDecodeVersion: Int?, previewLongEdge: Int,
                      interactive: Bool = false,
                      revision: HSLTargetRevision, point: CGPoint) throws -> HSLTargetSample {
        guard gpuMode != SONY2FUJI_GPU_FORCE else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_UNSUPPORTED,
                reason: UInt32(SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU), field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
        }
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing.core) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion) }
        let inputType = info.isCameraRAW ? SONY2FUJI_INPUT_RAW : SONY2FUJI_INPUT_DISPLAY_BUFFER
        return try withRawSessionChannel(reuse: false, inputType: inputType) { session, paramChannel in
            let source = try hdrPreviewSource(url, info: info, settings: settings, edge: previewLongEdge, session: session, rawDetail: rawDetail, captureSharpening: captureSharpening)
            var options = try HDRImage.makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: previewLongEdge)
            if interactive {
                let snapshot: RFB1Snapshot
                do {
                    snapshot = try RFB1Snapshot.hdr(settings)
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
            let editStateJSON = try HDRImage.hdrEditStateJSON(settings: settings)
            return source.withPair {
                HSLTargetSample.capture(session: session, pair: $0, options: &options, editStateJSON: editStateJSON,
                                        revision: revision, x: point.x, y: point.y)
            }
        }
    }

    func exportDNG(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        outputURL: URL,
        exportLongEdge: Int? = nil,
        cancelled: () -> Bool = { false }
    ) throws {
        if cancelled() { throw CancellationError() }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        _ = try url.checkResourceIsReachable()
        try withRawSession(reuse: false) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
            if isCancelled() { throw CancellationError() }
            try configureGPU(session)
            let resolvedProfile = try resolveInputProfile(for: settings, isRaster: false, isExport: true)
            let inputProfileURL = resolvedProfile.path.map { URL(fileURLWithPath: $0) }
            if let inputProfileURL, aliases(inputProfileURL, outputURL) {
                throw processingFailure(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: url, look: lutURL,
                                        inputProfile: inputProfileURL, output: outputURL)
            }
            let editStateJSON = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path,
                                                       isExport: true)
            var options = makeRenderOptions(
                inputType: SONY2FUJI_INPUT_RAW,
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_DNG
            )
            let status = renderSessionRaw(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                inputPath: url.path,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                try? FileManager.default.removeItem(at: outputURL); throw CancellationError()
            }
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR {
                try? FileManager.default.removeItem(at: outputURL)
                throw ProcessorError.outputIO
            }
            guard status == SONY2FUJI_STATUS_OK else {
                try? FileManager.default.removeItem(at: outputURL)
                if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                    throw failure
                }
                throw processingFailure(status, input: url, look: lutURL, inputProfile: inputProfileURL,
                                        output: outputURL, session: session)
            }
            }
        }
    }

    func exportDNG(
        buffer: Buffer,
        settings: RawSettings,
        lutURL: URL?,
        outputURL: URL,
        exportLongEdge: Int? = nil
    ) throws {
        guard !buffer.isProxy else {
            throw HDRNativeError(status:SONY2FUJI_STATUS_INVALID_ARGUMENT,
                reason:UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE),field:UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        let inputType = semanticInputType(for: buffer)
        try withRawSession(reuse: false, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
            var options = makeRenderOptions(
                inputType: inputType,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_DNG
            )
            let status = renderSessionBuffer(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                buffer: buffer,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR { throw ProcessorError.outputIO }
            guard status == SONY2FUJI_STATUS_OK else {
                throw processingFailure(status, look: lutURL, output: outputURL, session: session)
            }
        }
    }

    func exportPNG(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        outputURL: URL,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false,
        cancelled: () -> Bool = { false }
    ) throws {
        if cancelled() { throw CancellationError() }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        _ = try url.checkResourceIsReachable()
        try withRawSession(reuse: false) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
            if isCancelled() { throw CancellationError() }
            try configureGPU(session)
            let resolvedProfile = try resolveInputProfile(for: settings, isRaster: false, isExport: true)
            let inputProfileURL = resolvedProfile.path.map { URL(fileURLWithPath: $0) }
            if let inputProfileURL, aliases(inputProfileURL, outputURL) {
                throw processingFailure(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: url, look: lutURL,
                                        inputProfile: inputProfileURL, output: outputURL)
            }
            let editStateJSON = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path,
                                                       outputSharpening: outputSharpening,
                                                       outputFormat: .png,
                                                       exportColorSpace: exportColorSpace,
                                                       isExport: true)
            var options = makeRenderOptions(
                inputType: SONY2FUJI_INPUT_RAW,
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_PNG
            )
            let status = renderSessionRaw(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                inputPath: url.path,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                try? FileManager.default.removeItem(at: outputURL); throw CancellationError()
            }
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR {
                try? FileManager.default.removeItem(at: outputURL)
                throw ProcessorError.outputIO
            }
            guard status == SONY2FUJI_STATUS_OK else {
                try? FileManager.default.removeItem(at: outputURL)
                if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                    throw failure
                }
                throw processingFailure(status, input: url, look: lutURL, inputProfile: inputProfileURL,
                                        output: outputURL, session: session)
            }
            }
        }
        if cancelled() { try? FileManager.default.removeItem(at: outputURL); throw CancellationError() }
        try ExportMetadata.preserve(
            from: url,
            in: outputURL,
            fallbackSourceProperties: [:],
            exportColorSpace: exportColorSpace,
            includeLocation: includeLocation,
            includeSerialNumbers: includeSerialNumbers
        )
    }

    func exportPNG(
        buffer: Buffer,
        settings: RawSettings,
        lutURL: URL?,
        sourceURL: URL,
        outputURL: URL,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false
    ) throws {
        guard !buffer.isProxy else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT,
                reason: UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE), field: UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        let inputType = semanticInputType(for: buffer)
        try withRawSession(reuse: false, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path,
                                                       outputSharpening: outputSharpening,
                                                       outputFormat: .png,
                                                       exportColorSpace: exportColorSpace,
                                                       isExport: true)
            var options = makeRenderOptions(
                inputType: inputType,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_PNG
            )
            let status = renderSessionBuffer(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                buffer: buffer,
                inputPath: sourceURL.path,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR { throw ProcessorError.outputIO }
            guard status == SONY2FUJI_STATUS_OK else {
                throw processingFailure(status, look: lutURL, output: outputURL, session: session)
            }
        }
        try ExportMetadata.preserve(
            from: sourceURL,
            in: outputURL,
            fallbackSourceProperties: nil,
            exportColorSpace: exportColorSpace,
            includeLocation: includeLocation,
            includeSerialNumbers: includeSerialNumbers
        )
    }

    func exportTIFF(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        outputURL: URL,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false,
        cancelled: () -> Bool = { false }
    ) throws {
        if cancelled() { throw CancellationError() }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        _ = try url.checkResourceIsReachable()
        try withRawSession(reuse: false) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
            if isCancelled() { throw CancellationError() }
            try configureGPU(session)
            let resolvedProfile = try resolveInputProfile(for: settings, isRaster: false, isExport: true)
            let inputProfileURL = resolvedProfile.path.map { URL(fileURLWithPath: $0) }
            if let inputProfileURL, aliases(inputProfileURL, outputURL) {
                throw processingFailure(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: url, look: lutURL,
                                        inputProfile: inputProfileURL, output: outputURL)
            }
            let editStateJSON = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path,
                                                       outputSharpening: outputSharpening,
                                                       outputFormat: .tiff,
                                                       tiffCompression: tiffCompression,
                                                       exportColorSpace: exportColorSpace,
                                                       isExport: true)
            var options = makeRenderOptions(
                inputType: SONY2FUJI_INPUT_RAW,
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_TIFF,
                includeLocation: includeLocation,
                includeSerialNumbers: includeSerialNumbers
            )
            let status = renderSessionRaw(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                inputPath: url.path,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                try? FileManager.default.removeItem(at: outputURL); throw CancellationError()
            }
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR {
                try? FileManager.default.removeItem(at: outputURL)
                throw ProcessorError.outputIO
            }
            guard status == SONY2FUJI_STATUS_OK else {
                try? FileManager.default.removeItem(at: outputURL)
                if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                    throw failure
                }
                throw processingFailure(status, input: url, look: lutURL, inputProfile: inputProfileURL,
                                        output: outputURL, session: session)
            }
            }
        }
    }

    func exportTIFF(
        buffer: Buffer,
        settings: RawSettings,
        lutURL: URL?,
        sourceURL: URL,
        outputURL: URL,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false
    ) throws {
        guard !buffer.isProxy else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT,
                reason: UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE), field: UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        if aliases(sourceURL, outputURL) {
            throw processingFailure(SONY2FUJI_STATUS_INVALID_ARGUMENT, input: sourceURL, look: lutURL, output: outputURL)
        }
        let inputType = semanticInputType(for: buffer)
        try withRawSession(reuse: false, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
            let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path,
                                                       outputSharpening: outputSharpening,
                                                       outputFormat: .tiff,
                                                       tiffCompression: tiffCompression,
                                                       exportColorSpace: exportColorSpace,
                                                       isExport: true)
            var options = makeRenderOptions(
                inputType: inputType,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                exportLongEdge: exportLongEdge,
                interactive: false,
                outputTarget: SONY2FUJI_TARGET_FILE,
                outputFormat: SONY2FUJI_OUTPUT_TIFF,
                includeLocation: includeLocation,
                includeSerialNumbers: includeSerialNumbers
            )
            let status = renderSessionBuffer(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                buffer: buffer,
                inputPath: sourceURL.path,
                outputPath: outputURL.path
            )
            if status == SONY2FUJI_STATUS_OUTPUT_IO_ERROR { throw ProcessorError.outputIO }
            guard status == SONY2FUJI_STATUS_OK else {
                throw processingFailure(status, input: sourceURL, look: lutURL, output: outputURL, session: session)
            }
        }
    }
}
