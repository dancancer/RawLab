import RawLabKit
import CoreGraphics
import Foundation
import UIKit

extension RawEditorViewModel {
    func preflightCameraHDR(settings: RawSettings, completion: @escaping (Result<Void, Error>) -> Void) {
        guard sourceSupportsCameraHDR, settings.isHDREditing, let sourceFile else {
            completion(.failure(HDRNativeError.invalidSettings))
            return
        }
        let sourceRevision = self.sourceRevision
        let previewLongEdge = Int(previewMaxDimension)
        cameraHDRPreflight = true
        isBusy = true
        exportQueue.async { [weak self] in
            guard let self else { return }
            let result: Result<Void, Error>
            do {
                try sourceFile.withReadAccess { url in
                    _ = try self.processor.processHDR(url: url, settings: settings.hdr!,
                        previewLongEdge: previewLongEdge, processing: settings.processing, rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening)
                }
                result = .success(())
            } catch {
                result = .failure(error)
            }
            self.resultDelivery {
                guard self.sourceRevision == sourceRevision else {
                    self.cameraHDRPreflight = false
                    self.isBusy = false
                    return
                }
                self.cameraHDRPreflight = false
                self.isBusy = false
                completion(result)
            }
        }
    }

    var viewportPreviewLimit: Int {
        if UIDevice.current.userInterfaceIdiom == .pad, sourceKind == .raster, !sourceIsHDR {
            return 4096
        }
        return Int(previewMaxDimension)
    }

    var viewportNativeSize: CGSize? {
        if let size = nativeImageSize, size.width > 0, size.height > 0 {
            return size
        }
        return viewportPreviewSourceSize
    }

    var viewportPreviewSourceSize: CGSize? {
        guard let image = hdrPresentation?.image else { return nil }
        let source = CGSize(width: image.nativeWidth, height: image.nativeHeight)
        return basePreviewGeometry.quarterTurns.isMultiple(of: 2)
            ? source : CGSize(width: source.height, height: source.width)
    }

    func updatePreviewSize(_ requestedEdge: Int, settings: RawSettings, isolatedMaskLayerID: String? = nil) {
        let edge = min(viewportPreviewLimit, requestedEdge)
        guard activeImportRevision == nil, hasImage, edge > 0,
              edge != requestedPreviewLongEdge || (edge != previewLongEdge && previewResizeWorkItem == nil) else { return }
        currentPreviewSettings = settings; currentPreviewIsolatedMaskLayerID = isolatedMaskLayerID
        requestedPreviewLongEdge = edge
        guard !isBusy else { return }
        previewResizeWorkItem?.cancel()
        previewResizeWorkItem = nil
        previewResizePending = false
        guard requestedPreviewLongEdge != previewLongEdge else { return }
        let sourceRevision = self.sourceRevision
        let commit = DispatchWorkItem { [weak self] in
            guard let self, self.sourceRevision == sourceRevision, self.activeImportRevision == nil else { return }
            self.previewResizePending = false
            self.previewResizeWorkItem = nil
            guard !self.isBusy else { return }
            self.previewLongEdge = self.requestedPreviewLongEdge
            self.onViewportResize?(true)
            defer { self.onViewportResize?(false) }
            self.updatePreview(settings: self.currentPreviewSettings, isolatedMaskLayerID: self.currentPreviewIsolatedMaskLayerID)
        }
        previewResizeWorkItem = commit
        if edge > Int(previewMaxDimension) || settings.denoise.enabled {
            previewResizePending = true
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.2, execute: commit)
        } else {
            commit.perform()
        }
    }

    func updatePreview(
        settings: RawSettings,
        includeHistogram: Bool = true,
        quality: PreviewQuality = .final,
        histogramDelay: TimeInterval? = nil,
        isolatedMaskLayerID: String? = nil
    ) {
        guard !isBusy else { return }
        currentPreviewSettings = settings; currentPreviewIsolatedMaskLayerID = isolatedMaskLayerID
        if isolatedMaskLayerID == nil { clearStaleClosedLookPreviewsIfNeeded(for: settings) }
        if !settings.denoise.enabled, previewResizeWorkItem != nil {
            previewResizeWorkItem?.cancel()
            previewResizeWorkItem = nil
            previewResizePending = false
            previewLongEdge = requestedPreviewLongEdge
        }
        let isInteractiveDetail = quality == .interactive && previewLongEdge > Int(previewMaxDimension)
        let maxDimension = isInteractiveDetail ? Int(previewMaxDimension) : previewLongEdge
        let referenceSettings = committedPreviewSettings ?? settings
        let referenceEdge = isInteractiveDetail ? comparisonReferenceKey?.longEdge ?? maxDimension : maxDimension
        let referenceKey = comparisonKey(settings: referenceSettings, longEdge: referenceEdge)
        let comparisonChanged = comparisonReferenceKey != referenceKey
        let shouldRenderComparison = comparisonChanged && (quality != .interactive || comparisonReferenceKey != nil)
        let request = PreviewRequest(settings: settings, quality: quality,
                                     includeHistogram: includeHistogram, longEdge: maxDimension,
                                     isolatedMaskLayerID: isolatedMaskLayerID)
        if request == lastPreviewRequest, !previewRendering, !previewFailed, !comparisonChanged { return }
        // 正在算的那一帧也算数，算完就是现在要的画面；取消重来会让它一直出不来。
        if lastPreviewRequest?.covers(request) == true, !previewFailed, !comparisonChanged { return }
        previewWorkItem?.cancel()
        previewWorkItem = nil
        let sourceRevision = self.sourceRevision
        let sdrMissingLook = !settings.isHDREditing && !isLookAvailable(for: settings)
        let sdrMissingInputProfile = !settings.isHDREditing && settings.processing.supportsRawFrontEndV4 &&
            settings.inputProfile?.source == .dcpFile && inputProfileMissing
        let lutURL = sdrMissingLook ? nil : self.lutURL(for: settings)
        let cacheKey = PreviewCacheKey(sourceRevision: sourceRevision, settings: settings,
                                       referenceKey: referenceKey, lut: previewLUTIdentity(for: lutURL),
                                       edge: maxDimension, quality: quality,
                                       includeHistogram: includeHistogram)
        viewportEngine.invalidatePreviewCacheIfLookChanged(settings: settings, lut: cacheKey.lut)
        let degradedNoticeText = L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
        if sdrMissingLook {
            hdrResourceNotice = hdrResourceNotice.afterUndeliveredFrame
            let noticeKey = "\(sourceRevision):\(settings.masterRecipeID ?? ""):\(settings.lutID ?? "")"
            if sdrDegradedLookNoticeKey != noticeKey {
                sdrDegradedLookNoticeKey = noticeKey
                statusMessage = degradedNoticeText
            }
        } else if sdrDegradedLookNoticeKey != nil {
            sdrDegradedLookNoticeKey = nil
            if statusMessage == degradedNoticeText {
                statusMessage = nil
            }
        }

        onPreviewRequest?(request, sourceRevision)
        lastPreviewRequest = request
        clearDetailState(releaseRaster: false, keepRequest: true)
        bumpLookPreviewCancelEpoch()
        previewRendering = true
        previewFailed = false

        let renderID = UUID()
        setLatestRenderID(renderID, quality: quality, sourceRevision: sourceRevision)
        cancelHistogramWorkItem()

        let finalHistogramDelay = histogramDelay ?? ((includeHistogram && quality == .final) ? self.histogramDelay : 0)
        // 只看一层时不读写完成帧缓存，避免隔离帧污染后续预览或缩略图。
        let allowPreviewCache = isolatedMaskLayerID == nil && !sdrMissingLook && !sdrMissingInputProfile
        if allowPreviewCache, let cached = completedPreview(for: cacheKey) {
            applyCachedPreview(cached, request: request, renderID: renderID)
            if let input = cached.histogramInput {
                scheduleHistogramUpdate(for: input, renderID: renderID, sourceRevision: sourceRevision,
                                        delay: finalHistogramDelay, cacheKey: cacheKey)
            }
            return
        }

        let existingDraftBuffer = draftBuffer
        let existingDraftPreview = draftPreviewBuffer
        let existingOrientation = sourceOrientation
        let usesRaw = sourceKind == .raw
        let sourceFile = self.sourceFile
        let previousHDRSettings = acceptedPreviewRequest?.settings
        let existingHDRReference = !comparisonChanged && previousHDRSettings?.hdr?.neutralGeometrySettings == settings.hdr?.neutralGeometrySettings &&
            previousHDRSettings?.proRAWDecodeVersion == settings.proRAWDecodeVersion ? hdrReference : nil
        let hdrBaselineCS = baselineCaptureSharpening(for: settings.processing), sdrBaselineCS = baselineCaptureSharpening(for: referenceSettings.processing)
        let sdrBaselineWavelet = WaveletDenoiseSettings.baseline(
            forProcessingVersion: referenceSettings.processing.version, isRaw: usesRaw, isX3f: sourceIsX3f, isHDREditing: referenceSettings.isHDREditing)
        let diagnosticContext = ["sourceKind": usesRaw ? "raw" : "raster",
                                 "mode": settings.isHDREditing ? "hdr" : "sdr",
                                 "longEdge": String(maxDimension), "quality": String(describing: quality)]

        let workItem = DispatchWorkItem { [weak self] in
            guard let self else { return }
            defer {
                self.resultDelivery {
                    if self.sourceRevision == sourceRevision && self.isLatestRenderID(renderID) {
                        self.previewRendering = false
                        if quality == .final, !self.previewFailed,
                           self.acceptedPreviewFrameID == renderID {
                            self.triggerDetailPrewarmIfEligible()
                            if let detailRequest = self.lastDetailRequest {
                                self.updateDetailRequest(detailRequest)
                            }
                        }
                        self.pumpNextLookPreview()
                    }
                }
            }
            guard self.isLatestRenderID(renderID) else { return }
            let isCancelled = { self.isRenderCancelled(renderID, quality: quality, sourceRevision: sourceRevision) }

            if settings.isHDREditing {
                guard let sourceFile,let hdr=settings.hdr else { return }
                sourceFile.withReadAccess { url in
                    do {
                        let edited=try self.processor.processHDR(url:url,settings:hdr.previewSettings(),previewLongEdge:maxDimension,
                            processing:settings.processing,rawDetail:settings.rawDetail,captureSharpening:settings.captureSharpening,proRAWDecodeVersion:settings.proRAWDecodeVersion,
                            interactive: quality == .interactive, cancelled:isCancelled)
                        let hdrCaptureSharpeningReport = self.processor.getCaptureSharpeningReport()
                        let neutral = hdr.neutralGeometrySettings
                        let reference = try existingHDRReference ?? HDRPresentation(self.processor.processHDR(
                            url:url,settings:neutral,previewLongEdge:maxDimension,
                            processing:settings.processing,rawDetail:hdrBaselineCS.enabled,captureSharpening:hdrBaselineCS,proRAWDecodeVersion:settings.proRAWDecodeVersion,cancelled:isCancelled))
                        let presentation=try HDRPresentation(edited)
                        self.resultDelivery {
                            guard self.sourceRevision==sourceRevision,!isCancelled() else { return }
                            if edited.sourceInfo.isCameraRAW { self.rawHDRSource = edited.sourceInfo }
                            self.rawSourceSupportsDetail = edited.sourceInfo.isCameraRAW && edited.sourceInfo.supportsRawDetail
                            if quality != .interactive { self.captureSharpeningReport = hdrCaptureSharpeningReport }
                            self.hdrPresentation=presentation; self.hdrReference=reference
                            self.previewImage=UIImage(cgImage:presentation.sdrImage); self.basePreviewImage=UIImage(cgImage:reference.sdrImage)
                            self.histogram=nil; self.baseHistogram=nil
                            self.basePreviewGeometry=hdr.geometry; self.comparisonReferenceKey=referenceKey
                            self.acceptedPreviewRequest=request; self.acceptedPreviewFrameID=renderID; self.previewFailed=false
                            self.updateHDRResourceNotice(hdr.missingResourceMessage)
                            self.nativeImageSize=CGSize(width:edited.outputNativeWidth,height:edited.outputNativeHeight)
                            if settings.geometrySettings.isIdentity {
                                self.sourceNativeSize = self.nativeImageSize
                            }
                            if isolatedMaskLayerID == nil { self.cacheCompletedPreview(for: cacheKey) }
                        }
                    } catch {
                        self.resultDelivery {
                            guard self.sourceRevision==sourceRevision,self.isLatestRenderID(renderID) else { return }
                            self.previewFailed = true
                            self.reportError(error, operation: .preview, stage: "renderHDR",
                                             attemptID: renderID, context: diagnosticContext)
                        }
                    }
                }
                return
            }

            if usesRaw {
                guard let sourceFile else {
                    self.resultDelivery {
                        guard self.sourceRevision == sourceRevision, self.isLatestRenderID(renderID) else { return }
                        self.previewFailed = true
                    }
                    return
                }

                sourceFile.withReadAccess { sourceURL in
                    do {
                        var normalizedSettings = settings
                        if normalizedSettings.whiteBalanceMode == .asShot {
                            normalizedSettings.temperature = RawSettings.default.temperature
                            normalizedSettings.tint = RawSettings.default.tint
                        }
                        let comparisonNeutral = Self.neutralComparisonSettings(for: referenceSettings, baseline: sdrBaselineCS, baselineWavelet: sdrBaselineWavelet)
                        let matchesNeutral = lutURL == nil && normalizedSettings == comparisonNeutral
                        let comparison = (shouldRenderComparison && !matchesNeutral) ? try self.waitingForMemory(sourceURL, renderID, quality) { try self.renderComparisonFrame(
                            url: sourceURL, buffer: nil, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                            rawDetail: sdrBaselineCS.enabled, captureSharpening: sdrBaselineCS,
                            x3fMode: referenceSettings.x3fMode, inputProfile: referenceSettings.inputProfile, exposureMode: comparisonNeutral.exposureMode,
                            lens: referenceSettings.lensSettings, waveletDenoise: sdrBaselineWavelet, longEdge: maxDimension, cancelled: isCancelled) } : nil
                        if let surfaceResult = try self.waitingForMemory(sourceURL, renderID, quality, { try self.processor.processRawSurfacePreview(
                            url: sourceURL, settings: settings, previewLongEdge: CGFloat(maxDimension), lutURL: lutURL,
                            interactive: quality == .interactive, viewportPreview: true,
                            includeHistogram: includeHistogram || (shouldRenderComparison && matchesNeutral),
                            includeLensInfo: quality != .interactive, cancelled: isCancelled
                        ) }) {
                            let resolvedComparison = comparison ?? ((shouldRenderComparison && matchesNeutral)
                                ? ComparisonFrameResult(image: nil, surface: surfaceResult.surface, histogram: surfaceResult.histogram) : nil)
                            self.resultDelivery {
                                guard self.sourceRevision == sourceRevision, !isCancelled() else { return }
                                self.setPreviewSurfaceFrame(surfaceResult.surface)
                                self.hdrPresentation = nil; self.hdrReference = nil
                                self.updateHDRResourceNotice(nil)
                                self.acceptedPreviewFrameID = renderID
                                self.acceptedPreviewRequest = request
                                self.histogram = includeHistogram ? surfaceResult.histogram : nil
                                self.nativeImageSize = surfaceResult.nativeSize
                                if settings.geometrySettings.isIdentity { self.sourceNativeSize = surfaceResult.nativeSize }
                                if let resolvedComparison {
                                    self.applyComparisonFrame(resolvedComparison, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                                                              lens: referenceSettings.lensSettings, key: referenceKey)
                                }
                                if quality != .interactive || surfaceResult.lensInfo != nil { self.lensInfo = surfaceResult.lensInfo }
                                self.rawWhiteBalance = surfaceResult.rawWhiteBalance
                                self.rawSourceSupportsDetail = surfaceResult.supportsRawDetail; if quality != .interactive { self.captureSharpeningReport = surfaceResult.captureSharpeningReport }
                                if self.sourceOrientation == nil { self.sourceOrientation = surfaceResult.orientation }
                                if allowPreviewCache {
                                    self.cacheCompletedPreview(for: cacheKey, histogramInput: nil)
                                }
                            }
                            return
                        }
                        let result = try self.waitingForMemory(sourceURL, renderID, quality) { try self.processor.processRaw(
                            url: sourceURL, settings: settings, previewLongEdge: CGFloat(maxDimension), lutURL: lutURL,
                            interactive: quality == .interactive, viewportPreview: true,
                            includeLensInfo: quality != .interactive, cancelled: isCancelled
                        ) }
                        let previewImage = self.processor.makeUIImage(from: result.buffer, orientation: result.orientation ?? existingOrientation)
                        let comparisonHistogram = (comparison == nil && shouldRenderComparison && matchesNeutral)
                            ? self.processor.computeRGBHistogram(from: result.buffer) : nil
                        let inlineHistogram = includeHistogram ? comparisonHistogram : nil
                        let resolvedComparison = comparison ?? ((shouldRenderComparison && matchesNeutral)
                            ? ComparisonFrameResult(image: previewImage, surface: nil, histogram: comparisonHistogram) : nil)

                        self.resultDelivery {
                            guard self.sourceRevision == sourceRevision, !isCancelled() else { return }
                            self.previewImage = previewImage
                            self.hdrPresentation = nil; self.hdrReference = nil
                            self.updateHDRResourceNotice(nil)
                            self.acceptedPreviewFrameID = renderID
                            self.acceptedPreviewRequest = request
                            self.histogram = inlineHistogram
                            self.nativeImageSize = result.buffer.nativeSize
                            if settings.geometrySettings.isIdentity { self.sourceNativeSize = result.buffer.nativeSize }
                            if let resolvedComparison {
                                self.applyComparisonFrame(resolvedComparison, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                                                          lens: referenceSettings.lensSettings, key: referenceKey)
                            }
                            if quality != .interactive || result.lensInfo != nil { self.lensInfo = result.lensInfo }
                            self.rawWhiteBalance = result.rawWhiteBalance
                            self.rawSourceSupportsDetail = result.supportsRawDetail; if quality != .interactive { self.captureSharpeningReport = result.captureSharpeningReport }
                            if self.sourceOrientation == nil { self.sourceOrientation = result.orientation }
                            if allowPreviewCache {
                                self.cacheCompletedPreview(for: cacheKey, histogramInput: (includeHistogram && inlineHistogram == nil) ? result.buffer : nil)
                            }
                        }

                        if includeHistogram && inlineHistogram == nil {
                            self.scheduleHistogramUpdate(
                                for: result.buffer, renderID: renderID, sourceRevision: sourceRevision,
                                delay: finalHistogramDelay, cacheKey: cacheKey
                            )
                        }
                    } catch {
                        self.resultDelivery {
                            guard self.sourceRevision == sourceRevision, self.isLatestRenderID(renderID) else {
                                return
                            }
                            self.previewFailed = true
                            self.hdrResourceNotice = self.hdrResourceNotice.afterUndeliveredFrame
                            self.reportError(error, operation: .preview, stage: "renderRAW",
                                             attemptID: renderID, context: diagnosticContext)
                        }
                    }
                }
                return
            }

            var inputBuffer = existingDraftBuffer ?? existingDraftPreview
            if let existing=inputBuffer,existing.isProxy,let native=existing.nativeSize,
               max(existing.width,existing.height)<min(maxDimension,Int(max(native.width,native.height))) {
                inputBuffer=nil
            }
            if inputBuffer==nil,let sourceFile {
                do { inputBuffer=try sourceFile.withReadAccess {
                    try self.processor.loadRasterBuffer(url:$0,previewLongEdge:maxDimension).buffer
                } }
                catch {
                    self.resultDelivery {
                        guard self.sourceRevision==sourceRevision,self.isLatestRenderID(renderID) else { return }
                        self.previewFailed = true
                        self.hdrResourceNotice = self.hdrResourceNotice.afterUndeliveredFrame
                        self.reportError(error, operation: .preview, stage: "decodeRaster",
                                         attemptID: renderID, context: diagnosticContext)
                    }
                    return
                }
            }
            guard let inputBuffer else {
                self.resultDelivery {
                    guard self.sourceRevision == sourceRevision, self.isLatestRenderID(renderID) else { return }
                    self.previewFailed = true
                }
                return
            }

            let surfaceResult: Sony2FujiProcessor.SurfacePreviewOutput?
            let outputBuffer: Sony2FujiProcessor.Buffer?
            let comparison: ComparisonFrameResult?
            do {
                comparison = shouldRenderComparison ? try self.renderComparisonFrame(
                    url: nil, buffer: inputBuffer, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                            rawDetail: sdrBaselineCS.enabled, captureSharpening: sdrBaselineCS,
                            x3fMode: referenceSettings.x3fMode, inputProfile: referenceSettings.inputProfile,
                            lens: referenceSettings.lensSettings, longEdge: referenceEdge, cancelled: isCancelled) : nil
                if let surf = try self.processor.processBufferSurfacePreview(
                    buffer: inputBuffer,
                    settings: settings,
                    previewLongEdge: CGFloat(maxDimension),
                    lutURL: lutURL,
                    interactive: quality == .interactive,
                    viewportPreview: true,
                    includeHistogram: includeHistogram,
                    cancelled: isCancelled
                ) {
                    surfaceResult = surf
                    outputBuffer = nil
                } else {
                    surfaceResult = nil
                    outputBuffer = try self.processor.processBuffer(
                        buffer: inputBuffer,
                        settings: settings,
                        previewLongEdge: CGFloat(maxDimension),
                        lutURL: lutURL,
                        interactive: quality == .interactive,
                        viewportPreview: true,
                        cancelled: isCancelled
                    )
                }
            } catch {
                self.resultDelivery {
                    guard self.sourceRevision == sourceRevision, self.isLatestRenderID(renderID) else { return }
                    self.previewFailed = true
                    self.hdrResourceNotice = self.hdrResourceNotice.afterUndeliveredFrame
                    self.reportError(error, operation: .preview, stage: "renderRaster",
                                     attemptID: renderID, context: diagnosticContext)
                }
                return
            }

            if let surfaceResult {
                self.resultDelivery {
                    guard self.sourceRevision == sourceRevision, !isCancelled() else { return }
                    self.setPreviewSurfaceFrame(surfaceResult.surface)
                    self.hdrPresentation = nil; self.hdrReference = nil; self.draftBuffer = inputBuffer
                    self.updateHDRResourceNotice(nil)
                    self.acceptedPreviewFrameID = renderID
                    self.acceptedPreviewRequest = request
                    self.histogram = includeHistogram ? surfaceResult.histogram : nil
                    self.nativeImageSize = surfaceResult.nativeSize
                    if settings.geometrySettings.isIdentity {
                        self.sourceNativeSize = surfaceResult.nativeSize
                    }
                    if let comparison {
                        self.applyComparisonFrame(comparison, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                                                  lens: referenceSettings.lensSettings, key: referenceKey)
                    }
                    if quality != .interactive || surfaceResult.lensInfo != nil { self.lensInfo = surfaceResult.lensInfo }
                    if isolatedMaskLayerID == nil, !sdrMissingLook {
                        self.cacheCompletedPreview(for: cacheKey, histogramInput: nil)
                    }
                }
                return
            }

            guard let outputBuffer else { return }
            let previewImage = self.processor.makeUIImage(from: outputBuffer, orientation: .up)

            self.resultDelivery {
                guard self.sourceRevision == sourceRevision, !isCancelled() else { return }
                self.previewImage = previewImage
                self.hdrPresentation=nil; self.hdrReference=nil; self.draftBuffer=inputBuffer
                self.updateHDRResourceNotice(nil)
                self.acceptedPreviewFrameID = renderID
                self.acceptedPreviewRequest = request
                self.histogram = nil
                self.nativeImageSize = outputBuffer.nativeSize
                if settings.geometrySettings.isIdentity {
                    self.sourceNativeSize = outputBuffer.nativeSize
                }
                if let comparison {
                    self.applyComparisonFrame(comparison, geometry: referenceSettings.geometrySettings, processing: referenceSettings.processing,
                                              lens: referenceSettings.lensSettings, key: referenceKey)
                }
                if quality != .interactive || outputBuffer.lensInfo != nil { self.lensInfo = outputBuffer.lensInfo }
                if isolatedMaskLayerID == nil, !sdrMissingLook {
                    self.cacheCompletedPreview(for: cacheKey, histogramInput: includeHistogram ? outputBuffer : nil)
                }
            }

            if includeHistogram {
                self.scheduleHistogramUpdate(
                    for: outputBuffer,
                    renderID: renderID,
                    sourceRevision: sourceRevision,
                    delay: finalHistogramDelay,
                    cacheKey: cacheKey
                )
            }
        }
        previewWorkItem = workItem
        renderQueue.async(execute: workItem)
    }

    func updateHDRResourceNotice(_ message: String?) {
        switch hdrResourceNotice.change(to: message, status: statusMessage) {
        case .show(let message): statusMessage = message
        case .clear: statusMessage = nil
        case .keep: break
        }
    }

    func previewLUTIdentity(for url: URL?) -> PreviewLUTFileIdentity? {
        viewportEngine.previewLUTIdentity(for: url)
    }

    func completedPreview(for key: PreviewCacheKey) -> CompletedPreview? {
        viewportEngine.completedPreview(for: key)
    }

    func applyCachedPreview(_ cached: CompletedPreview, request: PreviewRequest, renderID: UUID) {
        if let surf = cached.previewSurface {
            setPreviewSurfaceFrame(surf, cachedImage: cached.previewImage)
        } else {
            previewImage = cached.previewImage
        }
        if let baseSurf = cached.basePreviewSurface {
            setBasePreviewSurfaceFrame(baseSurf, cachedImage: cached.basePreviewImage)
        } else {
            basePreviewImage = cached.basePreviewImage
        }
        hdrPresentation = cached.hdrPresentation
        hdrReference = cached.hdrReference
        if !request.settings.isHDREditing { updateHDRResourceNotice(nil) }
        histogram = request.includeHistogram ? cached.histogram : nil
        baseHistogram = cached.baseHistogram
        nativeImageSize = cached.nativeImageSize
        basePreviewGeometry = cached.basePreviewGeometry
        basePreviewProcessing = cached.basePreviewProcessing
        basePreviewLens = cached.basePreviewLens
        comparisonReferenceKey = cached.comparisonReferenceKey
        rawWhiteBalance = cached.rawWhiteBalance
        rawSourceSupportsDetail = cached.rawSourceSupportsDetail; captureSharpeningReport = cached.captureSharpeningReport
        lensInfo = cached.lensInfo
        if sourceOrientation == nil { sourceOrientation = cached.sourceOrientation }
        acceptedPreviewRequest = request
        acceptedPreviewFrameID = renderID
        previewFailed = false
        previewRendering = false
        if request.quality == .final {
            triggerDetailPrewarmIfEligible()
            if let detailRequest = lastDetailRequest {
                updateDetailRequest(detailRequest)
            }
        }
        pumpNextLookPreview()
    }

    func cacheCompletedPreview(for key: PreviewCacheKey, histogramInput: Sony2FujiProcessor.Buffer? = nil) {
        viewportEngine.cacheCompletedPreview(for: key, histogramInput: histogramInput)
    }

    func updateCachedPreviewHistogram(_ histogram: Sony2FujiProcessor.RGBHistogram?,
                                      for key: PreviewCacheKey) {
        viewportEngine.updateCachedPreviewHistogram(histogram, for: key)
    }

    struct ComparisonFrameResult {
        let image: UIImage?
        let surface: IOSurfaceFrame?
        let histogram: Sony2FujiProcessor.RGBHistogram?
    }

    func renderComparisonFrame(url: URL?, buffer: Sony2FujiProcessor.Buffer?,
                               geometry: GeometrySettings, processing: ProcessingIdentity, rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
                               x3fMode: X3fMode = .normal, inputProfile: CameraInputProfileSettings? = nil, exposureMode: RawExposureMode = RawSettings.default.exposureMode,
                              lens: LensCorrectionSettings = LensCorrectionSettings(), waveletDenoise: WaveletDenoiseSettings = WaveletDenoiseSettings(), longEdge: Int? = nil,
                              cancelled: () -> Bool = { false }) throws -> ComparisonFrameResult {
        var neutral = RawSettings.default; neutral.geometry = geometry; neutral.processing = processing
        neutral.captureSharpening = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
        neutral.waveletNoiseReduction = waveletDenoise
        neutral.x3fMode = x3fMode; neutral.inputProfile = inputProfile; neutral.exposureMode = exposureMode; neutral.lensCorrection = lens
        let edge = CGFloat(longEdge ?? Int(previewMaxDimension))
        if let url, let surf = try processor.processRawSurfacePreview(
            url: url, settings: neutral, previewLongEdge: edge, lutURL: nil,
            interactive: false, viewportPreview: true, includeHistogram: true, includeLensInfo: false, cancelled: cancelled
        ) {
            return ComparisonFrameResult(image: nil, surface: surf.surface, histogram: surf.histogram)
        }
        if let buffer, let surf = try processor.processBufferSurfacePreview(
            buffer: buffer, settings: neutral, previewLongEdge: edge, lutURL: nil,
            interactive: false, viewportPreview: true, includeHistogram: true, cancelled: cancelled
        ) {
            return ComparisonFrameResult(image: nil, surface: surf.surface, histogram: surf.histogram)
        }
        let legacy = try renderComparison(url: url, buffer: buffer, geometry: geometry, processing: processing, rawDetail: rawDetail, captureSharpening: captureSharpening,
                                          x3fMode: x3fMode, inputProfile: inputProfile, exposureMode: exposureMode, lens: lens, longEdge: longEdge, cancelled: cancelled)
        return ComparisonFrameResult(image: legacy.0, surface: nil, histogram: legacy.1)
    }

    func applyComparisonFrame(_ comparison: ComparisonFrameResult, geometry: GeometrySettings, processing: ProcessingIdentity,
                              lens: LensCorrectionSettings = LensCorrectionSettings(), key: ComparisonReferenceKey? = nil) {
        if let surf = comparison.surface {
            setBasePreviewSurfaceFrame(surf)
        } else {
            basePreviewImage = comparison.image
        }
        baseHistogram = comparison.histogram
        basePreviewGeometry = geometry
        basePreviewProcessing = processing
        basePreviewLens = lens
        comparisonReferenceKey = key
    }

    func renderComparison(url: URL?, buffer: Sony2FujiProcessor.Buffer?,
                          geometry: GeometrySettings, processing: ProcessingIdentity, rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
                          x3fMode: X3fMode = .normal, inputProfile: CameraInputProfileSettings? = nil, exposureMode: RawExposureMode = RawSettings.default.exposureMode,
                          lens: LensCorrectionSettings = LensCorrectionSettings(), longEdge: Int? = nil,
                          cancelled: () -> Bool = { false }) throws -> (UIImage?, Sony2FujiProcessor.RGBHistogram?) {
        var neutral = RawSettings.default; neutral.geometry = geometry; neutral.processing = processing
        neutral.captureSharpening = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
        neutral.x3fMode = x3fMode; neutral.inputProfile = inputProfile; neutral.exposureMode = exposureMode; neutral.lensCorrection = lens
        let output: Sony2FujiProcessor.Buffer
        if let url {
            output = try processor.processRaw(url: url, settings: neutral,
                previewLongEdge: CGFloat(longEdge ?? Int(previewMaxDimension)), lutURL: nil, viewportPreview: true,
                includeLensInfo: false, cancelled: cancelled).buffer
        } else if let buffer {
            output = try processor.processBuffer(buffer: buffer, settings: neutral,
                previewLongEdge: CGFloat(longEdge ?? Int(previewMaxDimension)), lutURL: nil, viewportPreview: true,
                cancelled: cancelled)
        } else { throw EditorError.noImageLoaded }
        return (processor.makeUIImage(from: output, orientation: .up),
                processor.computeRGBHistogram(from: output))
    }

    func applyComparison(_ comparison: (UIImage?, Sony2FujiProcessor.RGBHistogram?), geometry: GeometrySettings, processing: ProcessingIdentity,
                         lens: LensCorrectionSettings = LensCorrectionSettings(), key: ComparisonReferenceKey? = nil) {
        basePreviewImage = comparison.0
        baseHistogram = comparison.1
        basePreviewGeometry = geometry
        basePreviewProcessing = processing
        basePreviewLens = lens
        comparisonReferenceKey = key
    }

    func comparisonKey(settings: RawSettings, longEdge: Int) -> ComparisonReferenceKey {
        ComparisonReferenceKey(sourceRevision: sourceRevision, file: sourceFile, identity: sourceIdentity,
                               kind: sourceKind, processing: settings.processing, captureSharpening: baselineCaptureSharpening(for: settings.processing), x3fMode: settings.x3fMode,
                               inputProfile: settings.inputProfile, exposureMode: settings.exposureMode == .preview ? .preview : RawSettings.default.exposureMode,
                               geometry: settings.geometrySettings, lens: settings.lensSettings, longEdge: longEdge, hdrMode: settings.hdr?.mode,
                               hdrCamera: settings.isHDREditing ? settings.hdr?.neutralGeometrySettings.cameraDevelopmentSettings : nil)
    }

    func retryPreview(settings: RawSettings, isolatedMaskLayerID: String? = nil) {
        guard !isBusy, !previewRendering, !previewResizePending else { return }
        sdrDegradedLookNoticeKey = nil
        lastPreviewRequest = nil
        updatePreview(settings: settings, isolatedMaskLayerID: isolatedMaskLayerID)
    }

    func recordImportedComparison(settings: RawSettings) {
        committedPreviewSettings = settings
        basePreviewLens = settings.lensSettings
        let edge = Int(previewMaxDimension)
        let reference = comparisonKey(settings: settings, longEdge: edge)
        comparisonReferenceKey = reference
        let frameID = UUID()
        setLatestRenderID(frameID)
        acceptedPreviewFrameID = frameID
        acceptedPreviewRequest = PreviewRequest(settings: settings, quality: .final, includeHistogram: true, longEdge: edge)
        previewFailed = false
        if settings.isHDREditing || isLookAvailable(for: settings) {
            cacheCompletedPreview(for: PreviewCacheKey(sourceRevision: sourceRevision, settings: settings,
                referenceKey: reference, lut: previewLUTIdentity(for: lutURL(for: settings)),
                edge: edge, quality: .final, includeHistogram: true))
        }
        triggerDetailPrewarmIfEligible()
        if let detailRequest = lastDetailRequest {
            updateDetailRequest(detailRequest)
        }
    }

    func schedulePreviewUpdate(
        settings: RawSettings,
        delay: TimeInterval,
        includeHistogram: Bool,
        quality: PreviewQuality = .final,
        histogramDelay: TimeInterval? = nil,
        isolatedMaskLayerID: String? = nil
    ) {
        guard !isBusy else { return }
        if delay <= 0 {
            updatePreview(settings: settings, includeHistogram: includeHistogram, quality: quality,
                          histogramDelay: histogramDelay, isolatedMaskLayerID: isolatedMaskLayerID)
            return
        }
        currentPreviewSettings = settings; currentPreviewIsolatedMaskLayerID = isolatedMaskLayerID
        if isolatedMaskLayerID == nil { clearStaleClosedLookPreviewsIfNeeded(for: settings) }
        bumpLookPreviewCancelEpoch()
        clearDetailState(releaseRaster: false, keepRequest: true)
        previewWorkItem?.cancel()
        setLatestRenderID(UUID())
        previewRendering = true

        let sourceRevision = self.sourceRevision
        let workItem = DispatchWorkItem { [weak self] in
            guard let self, self.sourceRevision == sourceRevision, !self.isBusy else { return }
            self.updatePreview(
                settings: settings,
                includeHistogram: includeHistogram,
                quality: quality,
                histogramDelay: histogramDelay,
                isolatedMaskLayerID: isolatedMaskLayerID
            )
        }
        previewWorkItem = workItem

        DispatchQueue.main.asyncAfter(
            deadline: .now() + delay,
            execute: workItem
        )
    }
}

extension RawEditorViewModel {
    func invalidatePreviewRequests() {
        previewWorkItem?.cancel()
        previewWorkItem = nil
        previewResizeWorkItem?.cancel()
        previewResizeWorkItem = nil
        previewResizePending = false
        clearDetailState(releaseRaster: false, keepRequest: true)
        cancelHistogramWorkItem()
        setLatestRenderID(UUID())
        lastPreviewRequest = nil; currentPreviewIsolatedMaskLayerID = nil
        previewRendering = false
        previewFailed = false
        comparisonReferenceKey = nil
        acceptedPreviewFrameID = nil
        acceptedPreviewRequest = nil
        viewportEngine.clearPreviewCache()
    }

    func clearDetailState(releaseRaster: Bool = false, keepRequest: Bool = false) {
        viewportEngine.reclaimMemory(releaseRaster: releaseRaster, keepRequest: keepRequest)
    }

    func setDetailNeedsBefore(_ needed: Bool) {
        viewportEngine.toggleCompare(needsBefore: needed)
    }

    func triggerDetailPrewarmIfEligible() {
        viewportEngine.triggerPrewarmIfEligible()
    }

    func updateDetailRequest(_ request: PhotoDetailRequest?) {
        viewportEngine.updateViewport(request)
    }

    func scheduleDetailRender(for request: PhotoDetailRequest) {
        viewportEngine.scheduleDetailRender(for: request)
    }

    func setLatestRenderID(_ renderID: UUID, quality: PreviewQuality = .final, sourceRevision: UUID? = nil) {
        renderStateLock.lock()
        latestRenderID = renderID; latestRenderQuality = quality; latestRenderSourceRevision = sourceRevision
        memoryWait.stoppedPreview = false
        renderStateLock.unlock()
    }

    func isLatestRenderID(_ renderID: UUID) -> Bool {
        renderStateLock.lock(); defer { renderStateLock.unlock() }
        return latestRenderID == renderID
    }

    func isRenderCancelled(_ renderID: UUID, quality: PreviewQuality, sourceRevision: UUID) -> Bool {
        renderStateLock.lock(); defer { renderStateLock.unlock() }
        if latestRenderID == renderID { return false }
        return !(quality == .interactive && latestRenderQuality == .interactive && latestRenderSourceRevision == sourceRevision)
    }

    func cancelHistogramWorkItem() {
        renderStateLock.lock()
        histogramWorkItem?.cancel()
        histogramWorkItem = nil
        renderStateLock.unlock()
    }

    func setHistogramWorkItem(_ workItem: DispatchWorkItem, renderID: UUID) -> Bool {
        renderStateLock.lock()
        defer { renderStateLock.unlock() }
        guard latestRenderID == renderID else { return false }
        histogramWorkItem?.cancel()
        histogramWorkItem = workItem
        return true
    }

    func scheduleHistogramUpdate(
        for buffer: Sony2FujiProcessor.Buffer,
        renderID: UUID,
        sourceRevision: UUID,
        delay: TimeInterval,
        cacheKey: PreviewCacheKey
    ) {
        let workItem = DispatchWorkItem { [weak self] in
            guard let self else { return }
            guard self.isLatestRenderID(renderID) else {
                return
            }

            let histogram = self.processor.computeRGBHistogram(from: buffer)
            self.resultDelivery {
                guard self.sourceRevision == sourceRevision, self.isLatestRenderID(renderID),
                      self.acceptedPreviewFrameID == renderID else {
                    return
                }
                self.histogram = histogram
                self.updateCachedPreviewHistogram(histogram, for: cacheKey)
            }
        }

        guard setHistogramWorkItem(workItem, renderID: renderID) else { return }

        if delay > 0 {
            renderQueue.asyncAfter(deadline: .now() + delay, execute: workItem)
        } else {
            renderQueue.async(execute: workItem)
        }
    }
}
