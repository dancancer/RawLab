import RawLabKit
import RawLabNativeTypes
import Foundation
import CoreImage
import ImageIO

@main enum HDRBridgeTests {
    static func require(_ condition: @autoclosure () -> Bool,_ text: String) { if !condition() { fatalError(text) } }
    static func verifyProRAWRows(_ image: HDRImage, edge: Int) {
        let raw = CIRAWFilter(imageURL: image.sourceURL)!
        raw.scaleFactor = Float(edge) / Float(max(image.nativeWidth, image.nativeHeight))
        let color = CGColorSpace(name: CGColorSpace.extendedLinearSRGB)!
        let context = CIContext(options: [.workingColorSpace: color])
        for isHDR in [true, false] {
            raw.extendedDynamicRangeAmount = isHDR ? 1 : 0
            let reference = raw.outputImage!
            var rgba = [Float](repeating: 0, count: image.width * image.height * 4)
            rgba.withUnsafeMutableBytes {
                context.render(reference, toBitmap: $0.baseAddress!, rowBytes: image.width * 16,
                               bounds: reference.extent.integral, format: .RGBAf, colorSpace: color)
            }
            image.withPair { pair in
                let buffer = isHDR ? pair.pointee.hdr : pair.pointee.sdr
                let pixels = buffer.data!.assumingMemoryBound(to: Float.self)
                var error: Float = 0
                for pixel in 0..<(image.width * image.height) {
                    for channel in 0..<3 {
                        let value = rgba[pixel * 4 + channel]
                        let expected = isHDR ? value : min(1, max(0, value))
                        error = max(error, abs(pixels[pixel * 3 + channel] - expected))
                    }
                }
                require(error < 0.001, "ProRAW tile rows differ from whole-image rendering: \(error)")
            }
        }
    }
    static func verifyProRAWMetadata(source: URL, output: URL, width: Int, height: Int) {
        func properties(_ url: URL) -> NSDictionary {
            CGImageSourceCopyPropertiesAtIndex(CGImageSourceCreateWithURL(url as CFURL, nil)!, 0, nil)! as NSDictionary
        }
        let original = properties(source), saved = properties(output)
        let originalTIFF = original[kCGImagePropertyTIFFDictionary] as! NSDictionary
        let savedTIFF = saved[kCGImagePropertyTIFFDictionary] as? NSDictionary
        require(savedTIFF?[kCGImagePropertyTIFFModel] as? String == originalTIFF[kCGImagePropertyTIFFModel] as? String,
                "ProRAW camera model was lost")
        let originalExif = original[kCGImagePropertyExifDictionary] as! NSDictionary
        let savedExif = saved[kCGImagePropertyExifDictionary] as? NSDictionary
        for key in [kCGImagePropertyExifExposureTime, kCGImagePropertyExifFNumber, kCGImagePropertyExifISOSpeedRatings,
                    kCGImagePropertyExifFocalLength, kCGImagePropertyExifDateTimeOriginal, kCGImagePropertyExifLensModel] {
            if let value = originalExif[key] as? NSObject {
                if let expected = value as? NSNumber, let actual = savedExif?[key] as? NSNumber {
                    require(abs(expected.doubleValue - actual.doubleValue) <= max(1e-10, abs(expected.doubleValue) * 1e-6),
                            "ProRAW numeric EXIF changed: \(key)")
                } else {
                    require(value.isEqual(savedExif?[key]), "ProRAW shooting EXIF was lost or changed: \(key), source=\(value), saved=\(String(describing: savedExif?[key]))")
                }
            }
        }
        require(savedExif?[kCGImagePropertyExifPixelXDimension] as? Int == width &&
                savedExif?[kCGImagePropertyExifPixelYDimension] as? Int == height, "Stale ProRAW EXIF canvas")
        require(saved[kCGImagePropertyOrientation] as? Int == 1, "ProRAW orientation was applied twice")
        require(savedExif?[kCGImagePropertyExifMakerNote] == nil && savedExif?[kCGImagePropertyExifCFAPattern] == nil,
                "ProRAW sensor metadata leaked into rendered JPEG")
    }
    static func main() throws {
        let input=URL(fileURLWithPath:CommandLine.arguments[1])
        let directory=FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at:directory,withIntermediateDirectories:true)
        defer { try? FileManager.default.removeItem(at:directory) }
        var unavailable = HDRSettings()
        unavailable.exposure = 1.25
        unavailable.lookSettings = HDRLookSettings(sha256: String(repeating: "a", count: 64), name: "Missing look", strength: 1)
        unavailable.cameraDevelopmentSettings.whiteBalance = .temperature
        unavailable.cameraDevelopmentSettings.temperature = 5000
        unavailable.cameraDevelopmentSettings.lensDistortion = true
        unavailable.cameraDevelopmentSettings.lensProfile = "target-lens"
        unavailable.cameraDevelopmentSettings.cameraProfile = HDRCameraProfile(sha256: String(repeating: "b", count: 64), name: "Missing profile")
        let fallback = unavailable.previewSettings(lookDirectory: directory, profileDirectory: directory)
        require(fallback.lookSettings.isDefault && fallback.cameraDevelopmentSettings.cameraProfile == nil,
                "Missing HDR resources did not fall back for preview")
        var expectedFallback = unavailable
        expectedFallback.lookSettings = HDRLookSettings(); expectedFallback.cameraDevelopmentSettings.cameraProfile = nil
        require(fallback == expectedFallback && unavailable.lookSettings.sha256 != nil &&
                unavailable.cameraDevelopmentSettings.cameraProfile != nil, "HDR preview fallback changed saved settings or lens/WB")
        print("PASS missing HDR resource preview settings preserve saved references, WB and lens")
        fflush(stdout)
        let info=try HDRSourceInfo.probe(input)!
        try autoreleasepool {
            let cache=HDRSourceCache(limit:16*1024)
            let preview=try cache.preview(input,info:info,longEdge:32)
            let same=try cache.preview(input,info:info,longEdge:32)
            require(preview===same && preview.isProxy && cache.bytes<=cache.limit,"preview cache duplicated/mislabelled source")
            _ = try cache.preview(input,info:info,longEdge:24)
            require(cache.bytes<=cache.limit,"preview LRU exceeded its byte limit")
            cache.clear()
            require(cache.bytes==0,"cache clear retained entries")
            let baseline=HDRImage.liveAllocations.count
            for index in 0..<20 {
                let next=directory.appendingPathComponent("switch-\(index).jpg")
                try FileManager.default.copyItem(at:input,to:next)
                try autoreleasepool {
                    let frame=try HDRSourceCache.shared.preview(next,info:info,longEdge:32)
                    _ = try HDRPresentation(frame).rgba16F(HDRDisplayParameters(headroom:2))
                    require(HDRSourceCache.shared.bytes<=128*1024*1024,"shared source cache exceeded its process budget")
                }
                require(HDRImage.liveAllocations.count==baseline+1,"previous source or display temporary survived a switch")
            }
            HDRSourceCache.shared.clear()
            require(HDRImage.liveAllocations.count==baseline,"clearing the process cache retained a source")
            let source=try HDRImage.decode(input,info:info,intent:SONY2FUJI_INTENT_FINAL)
            require(!source.isProxy && source.width==64 && source.height==32,"FINAL bridge reduced source")
            var session: OpaquePointer?
            require(sony2fuji_session_create(&session)==SONY2FUJI_STATUS_OK,"session creation failed")
            defer { sony2fuji_session_destroy(session) }
            var settings=HDRSettings(); settings.exposure=1
            let result=try source.rendered(session:session!,settings:settings,intent:SONY2FUJI_INTENT_FINAL)
            var crop=HDRSettings(); crop.geometry.quarterTurns=1
            crop.geometry.cropWidth=0.5; crop.geometry.cropHeight=0.5
            let croppedPreview=try preview.rendered(session:session!,settings:crop,intent:SONY2FUJI_INTENT_PREVIEW)
            let croppedFinal=try source.rendered(session:session!,settings:crop,intent:SONY2FUJI_INTENT_FINAL)
            require(croppedPreview.outputNativeWidth==croppedFinal.width && croppedPreview.outputNativeHeight==croppedFinal.height,
                "preview crop lost the exact full-resolution output bounds")
            let presentation=try HDRPresentation(result)
            require(presentation.statistics.pixels==64*32,"presentation statistics dimensions")
            require(presentation.sdrImage.width==64 && presentation.sdrImage.height==32,"SDR fallback dimensions")
            for headroom in [1.0,2.0,4.0,8.0] {
                let packed=try presentation.rgba16F(HDRDisplayParameters(headroom:headroom))
                require(packed.count==64*32*8,"RGBA16F packing dimensions")
                packed.withUnsafeBytes { bytes in
                    let values=bytes.bindMemory(to:UInt16.self)
                    require(values.allSatisfy { $0 & 0x7c00 != 0x7c00 },"nonfinite display pack")
                }
            }
            source.withPair { a in result.withPair { b in
                let before=a.pointee.hdr.data!.assumingMemoryBound(to:Float.self)
                let after=b.pointee.hdr.data!.assumingMemoryBound(to:Float.self)
                for i in 0..<(source.width*source.height*3) {
                    require(abs(after[i]-2*before[i])<=1e-6*max(1,abs(2*before[i])),"bridge changed exposure semantics")
                }
            } }
            try result.exportJPEG(to:directory.appendingPathComponent("hdr.jpg"))
            let rasterStreamOut = directory.appendingPathComponent("hdr-raster-stream.jpg")
            let streamResult = try HDRImage.exportRasterStream(
                url: input, info: info, settings: settings, output: rasterStreamOut,
                keepHDR: true, session: session!
            )
            require(streamResult.width == UInt32(result.width) && streamResult.height == UInt32(result.height) &&
                    streamResult.edited_headroom > 1,
                    "HDRImage.exportRasterStream lost output dimensions or headroom")
            let streamedInfo = try HDRSourceInfo.probe(rasterStreamOut)
            require(streamedInfo != nil && streamedInfo!.native.width == UInt32(result.width) &&
                    streamedInfo!.native.height == UInt32(result.height),
                    "HDRImage.exportRasterStream output did not probe as a valid HDR JPEG")
            try result.exportSDR(to:directory.appendingPathComponent("sdr.jpg"),format:SONY2FUJI_OUTPUT_JPEG)
            try result.exportSDR(to:directory.appendingPathComponent("sdr-optin.jpg"),format:SONY2FUJI_OUTPUT_JPEG,includeLocation:true,includeSerialNumbers:true)
            try result.exportSDR(to:directory.appendingPathComponent("sdr.png"),format:SONY2FUJI_OUTPUT_PNG,includeLocation:true,includeSerialNumbers:true)
            try result.exportSDR(to:directory.appendingPathComponent("sdr.dng"),format:SONY2FUJI_OUTPUT_DNG)
            let camera = directory.appendingPathComponent("camera.dng")
            try FileManager.default.copyItem(at: URL(fileURLWithPath: CommandLine.arguments[2]), to: camera)
            let cameraInfo = try HDRSourceInfo.probeCameraRAW(camera)!
            require(cameraInfo.isCameraRAW && cameraInfo.supportsBayerDevelopment && (try? HDRSourceInfo.probe(camera)) == nil,
                    "camera RAW changed ordinary raster HDR detection")
            let cameraPreview = try cache.preview(camera, info: cameraInfo, longEdge: 32)
            let cameraHdrBytes = cameraPreview.width * cameraPreview.height * 12
            require(cameraPreview.isProxy && cameraPreview.width == 32 && cameraPreview.nativeWidth == 128,
                    "camera RAW preview lost its bounds or native size")
            require(cameraPreview.byteCount == cameraHdrBytes,
                    "camera RAW preview cache eagerly allocated the SDR plane")
            cameraPreview.withPair { pair in
                require(pair.pointee.sdr.data == nil && pair.pointee.sdr.size_bytes == 0,
                        "camera RAW preview pair exposed an eagerly allocated SDR buffer")
            }
            // Materializing SDR on a cached lazy preview updates byteCount, liveAllocations, and cache LRU eviction.
            let cacheBytesBeforeMaterialize = cache.bytes
            let liveBeforeMaterialize = HDRImage.liveAllocations.bytes
            _ = try cameraPreview.ensureSDRBuffer()
            require(cameraPreview.byteCount == cameraHdrBytes * 2,
                    "ensureSDRBuffer did not update HDRImage.byteCount after materializing SDR")
            require(HDRImage.liveAllocations.bytes == liveBeforeMaterialize + cameraHdrBytes,
                    "ensureSDRBuffer did not update HDRImage.liveAllocations.bytes once")
            require(cache.bytes <= cache.limit && cache.bytes == 0,
                    "HDRSourceCache did not account/evict materialized preview exceeding cache limit (before=\(cacheBytesBeforeMaterialize), after=\(cache.bytes), limit=\(cache.limit))")
            let cameraFinal = try HDRImage.decode(camera, info: cameraInfo, intent: SONY2FUJI_INTENT_FINAL)
            let cameraLazy = try HDRImage.decode(camera, info: cameraInfo, intent: SONY2FUJI_INTENT_FINAL, deferSdr: true)
            let cameraLazyHdrBytes = cameraLazy.width * cameraLazy.height * 12
            require(cameraLazy.byteCount == cameraLazyHdrBytes,
                    "lazy camera RAW decode eagerly allocated the SDR plane")
            cameraLazy.withPair { pair in
                require(pair.pointee.sdr.data == nil && pair.pointee.sdr.size_bytes == 0,
                        "lazy camera RAW pair exposed an eagerly allocated SDR buffer")
            }
            let liveBeforeLazyPres = HDRImage.liveAllocations.bytes
            let eagerDisp = try HDRPresentation(cameraFinal).rgba16F(HDRDisplayParameters(headroom: 2))
            let lazyDisp = try HDRPresentation(cameraLazy).rgba16F(HDRDisplayParameters(headroom: 2))
            require(eagerDisp == lazyDisp, "lazy HDRPresentation display output differed from eager decode")
            require(cameraLazy.byteCount == cameraLazyHdrBytes * 2 &&
                    HDRImage.liveAllocations.bytes == liveBeforeLazyPres + cameraLazyHdrBytes,
                    "HDRPresentation materialization did not account materialized SDR bytes exactly once")
            let concurrentGroup = DispatchGroup()
            for _ in 0..<4 {
                concurrentGroup.enter()
                DispatchQueue.global(qos: .userInitiated).async {
                    defer { concurrentGroup.leave() }
                    _ = try! cameraLazy.ensureSDRBuffer()
                }
            }
            concurrentGroup.wait()
            require(cameraLazy.byteCount == cameraLazyHdrBytes * 2 &&
                    HDRImage.liveAllocations.bytes == liveBeforeLazyPres + cameraLazyHdrBytes,
                    "concurrent ensureSDRBuffer double-counted SDR bytes")
            // LRU eviction after materializing one entry within a two-entry budget.
            let budgetCache = HDRSourceCache(limit: cameraHdrBytes * 2 + 1024)
            let p1 = try budgetCache.preview(camera, info: cameraInfo, longEdge: 32)
            let p2 = try budgetCache.preview(camera, info: cameraInfo, longEdge: 30)
            let p2HdrBytes = p2.width * p2.height * 12
            require(budgetCache.bytes == cameraHdrBytes + p2HdrBytes,
                    "budgetCache initial byte count mismatch")
            _ = try p2.ensureSDRBuffer()
            require(budgetCache.bytes == p2HdrBytes * 2 && budgetCache.bytes <= budgetCache.limit,
                    "budgetCache did not LRU-evict older preview after SDR materialization")
            _ = p1
            budgetCache.clear()
            require(budgetCache.bytes == 0, "budgetCache clear did not reset bytes")
            let cameraHDR = directory.appendingPathComponent("camera-hdr.jpg")
            let cameraSDR = directory.appendingPathComponent("camera-sdr.jpg")
            try cameraFinal.exportJPEG(to: cameraHDR)
            try cameraFinal.exportSDR(to: cameraSDR, format: SONY2FUJI_OUTPUT_JPEG)
            require((try? HDRSourceInfo.probe(cameraHDR)) != nil && (try? HDRSourceInfo.probe(cameraSDR)) == nil,
                    "camera RAW exports used the wrong JPEG rendition")
            var editSettings = HDRSettings(); editSettings.exposure = -0.5; editSettings.contrast = 12
            let editedPair = try cameraFinal.rendered(session: session!, settings: editSettings, intent: SONY2FUJI_INTENT_FINAL)
            let refEditHDR = directory.appendingPathComponent("camera-edit-ref-hdr.jpg")
            let directEditHDR = directory.appendingPathComponent("camera-edit-direct-hdr.jpg")
            let refEditSDR = directory.appendingPathComponent("camera-edit-ref-sdr.jpg")
            let directEditSDR = directory.appendingPathComponent("camera-edit-direct-sdr.jpg")
            try editedPair.exportJPEG(to: refEditHDR, session: session!)
            try cameraLazy.renderAndExportJPEG(session: session!, settings: editSettings, to: directEditHDR)
            try editedPair.exportSDR(to: refEditSDR, format: SONY2FUJI_OUTPUT_JPEG, session: session!)
            try cameraLazy.renderAndExportSDR(session: session!, settings: editSettings, to: directEditSDR, format: SONY2FUJI_OUTPUT_JPEG)
            let refHDRBytes = try Data(contentsOf: refEditHDR)
            let directHDRBytes = try Data(contentsOf: directEditHDR)
            let refSDRBytes = try Data(contentsOf: refEditSDR)
            let directSDRBytes = try Data(contentsOf: directEditSDR)
            require(refHDRBytes == directHDRBytes,
                    "single-plane HDR JPEG export bytes differed from rendered+exportJPEG")
            require(refSDRBytes == directSDRBytes,
                    "single-plane SDR JPEG export bytes differed from rendered+exportSDR")

            let cameraInfoV4 = try HDRSourceInfo.probeCameraRAW(camera, processing: SONY2FUJI_PROCESSING_FRONTEND_V4)!
            require(cameraInfoV4.isCameraRAW && cameraInfoV4.supportsBayerDevelopment &&
                    cameraInfoV4.supportsRawDetail && cameraInfoV4.supportsDualDemosaic &&
                    cameraInfoV4.cameraProcessingVersion == SONY2FUJI_PROCESSING_FRONTEND_V4,
                    "camera RAW v4 probe did not report v4 version and capture-sharpening/dual-demosaic capabilities")
            let cameraV4On = try HDRImage.decode(camera, info: cameraInfoV4, intent: SONY2FUJI_INTENT_FINAL, rawDetail: true)
            let cameraV4Off = try HDRImage.decode(camera, info: cameraInfoV4, intent: SONY2FUJI_INTENT_FINAL, rawDetail: false)
            func maxAbsHDRDiff(_ lhs: HDRImage, _ rhs: HDRImage) -> Float {
                lhs.withPair { a in
                    rhs.withPair { b in
                        let count = min(Int(a.pointee.hdr.size_bytes), Int(b.pointee.hdr.size_bytes)) / MemoryLayout<Float>.size
                        let pa = a.pointee.hdr.data.assumingMemoryBound(to: Float.self)
                        let pb = b.pointee.hdr.data.assumingMemoryBound(to: Float.self)
                        var peak: Float = 0
                        for i in 0..<count {
                            let d = abs(pa[i] - pb[i])
                            if d > peak { peak = d }
                        }
                        return peak
                    }
                }
            }
            require(maxAbsHDRDiff(cameraV4On, cameraV4Off) > 1e-4,
                    "Camera RAW HDR v4 FINAL rawDetail=on must differ from rawDetail=off")
            require(maxAbsHDRDiff(cameraV4On, cameraFinal) > 1e-4,
                    "Camera RAW HDR v4 FINAL must differ from v3 FINAL")

            // Real-core RFB1 wire verification for HDR camera_development v4+off and atomic v4+off -> v3 patch
            let rfbChannel = RFB1SessionChannelState()
            let camDev = HDRCameraDevelopmentSettings()
            let snapV4Off = try RFB1Snapshot.hdr(HDRSettings(), inputType: "raw", camera: camDev,
                                                 cameraProcessingVersion: 4, cameraRawDetail: false)
            let snapV3 = try RFB1Snapshot.hdr(HDRSettings(), inputType: "raw", camera: camDev,
                                              cameraProcessingVersion: 3, cameraRawDetail: false)
            let stV4Off = rfbChannel.apply(snapV4Off) { ptr, count in
                sony2fuji_apply_params_binary(session!, ptr, count)
            }
            require(stV4Off == SONY2FUJI_STATUS_OK, "real core rejected Swift HDR RFB1 v4+rawDetail=off snapshot")
            let stV3Patch = rfbChannel.apply(snapV3) { ptr, count in
                sony2fuji_apply_params_binary(session!, ptr, count)
            }
            require(stV3Patch == SONY2FUJI_STATUS_OK, "real core rejected Swift HDR RFB1 atomic v4+off -> v3 patch")
            print("PASS Camera RAW HDR v4 probe, FINAL rawDetail diff, and real-core RFB1 v4+off -> v3 patch")
            cache.clear()
            do { try preview.exportJPEG(to:directory.appendingPathComponent("proxy.jpg")); fatalError("preview exported as FINAL") }
            catch let error as HDRNativeError { require(error.reason==UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE),"wrong proxy diagnostic") }
        }
        if let path = ProcessInfo.processInfo.environment["RAWLAB_TEST_SONY_ASPECT_RAW"] {
            let url = URL(fileURLWithPath: path)
            guard let info = try HDRSourceInfo.probeCameraRAW(url) else { fatalError("Sony RAW fixture was not recognized") }
            require(info.native.width == 7008 && info.native.height == 4672,
                    "Swift Sony RAW probe did not select the v3 canvas")
            let preview = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_PREVIEW, longEdge: 128)
            require(preview.nativeWidth == 7008 && preview.nativeHeight == 4672,
                    "Swift Sony RAW decode without a caller session did not select the v3 canvas")
            print("PASS Swift Sony RAW preview uses the 7008x4672 v3 canvas")
        }
        require(HDRImage.liveAllocations.count==0 && HDRImage.liveAllocations.bytes==0,"HDR owners survived their scope")
        for path in CommandLine.arguments.dropFirst(3) {
            try autoreleasepool {
                let url = URL(fileURLWithPath: path)
                guard let info = try HDRSourceInfo.probeRAW(url), info.isProRAW else { fatalError("ProRAW fixture was not recognized") }
                let allocationCount = HDRImage.liveAllocations.count
                var checkpoints = 0
                do {
                    _ = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_PREVIEW, longEdge: 320) {
                        checkpoints += 1
                        return checkpoints == 3
                    }
                    fatalError("ProRAW decode ignored cancellation")
                } catch is CancellationError {
                    require(HDRImage.liveAllocations.count == allocationCount, "cancelled ProRAW decode published a frame")
                }
                let preview = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_PREVIEW, longEdge: 640)
                require(preview.isProxy && max(preview.width, preview.height) <= 640, "ProRAW preview exceeded its bounds")
                verifyProRAWRows(preview, edge: 640)
                let final = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_FINAL)
                require(!final.isProxy && final.width == final.nativeWidth && final.height == final.nativeHeight,
                        "ProRAW FINAL lost its oriented canvas")
                require(final.editedHeadroom > 1, "ProRAW lost values above reference white")
                var session: OpaquePointer?
                require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "session creation failed")
                defer { sony2fuji_session_destroy(session) }
                var settings = HDRSettings(); settings.exposure = 0.25
                let result = try final.rendered(session: session!, settings: settings, intent: SONY2FUJI_INTENT_FINAL)
                require(result.editedHeadroom > final.editedHeadroom, "ProRAW exposure did not reach shared HDR rendering")
                let hdr = directory.appendingPathComponent("proraw-hdr.jpg")
                let sdr = directory.appendingPathComponent("proraw-sdr.jpg")
                try result.exportJPEG(to: hdr)
                try result.exportSDR(to: sdr, format: SONY2FUJI_OUTPUT_JPEG)
                verifyProRAWMetadata(source: url, output: hdr, width: final.width, height: final.height)
                verifyProRAWMetadata(source: url, output: sdr, width: final.width, height: final.height)
                let decodedInfo = try HDRSourceInfo.probe(hdr)!
                let decoded = try HDRImage.decode(hdr, info: decodedInfo, intent: SONY2FUJI_INTENT_FINAL)
                require(decoded.width == final.width && decoded.height == final.height && decoded.editedHeadroom > 1,
                        "ProRAW gain-map round trip lost dimensions or highlights")
                let sdrInfo = try HDRSourceInfo.probe(sdr)
                require(sdrInfo == nil, "ProRAW SDR JPEG unexpectedly contained a gain map")
                print("PASS ProRAW \(final.width)x\(final.height) preview, edit and JPEG round trip")
            }
        }
        for edge in [0, -1, 65536] {
            do {
                _ = try HDRImage.makeRenderOptions(intent: SONY2FUJI_INTENT_FINAL, longEdge: edge)
                fatalError("invalid HDR longEdge \(edge) was accepted")
            } catch let error as HDRNativeError {
                require(error.status == HDRNativeError.invalidSettings.status, "unexpected invalidSettings error")
            }
        }
        var nanBuffer = sony2fuji_hdr_buffer_v1()
        var nanPixels: [Float] = [Float.nan, 0.5, 0.5]
        nanPixels.withUnsafeMutableBufferPointer { buf in
            nanBuffer.version = SONY2FUJI_HDR_VERSION
            nanBuffer.struct_size = UInt32(MemoryLayout<sony2fuji_hdr_buffer_v1>.size)
            nanBuffer.data = UnsafeMutableRawPointer(buf.baseAddress)
            nanBuffer.size_bytes = UInt64(buf.count * MemoryLayout<Float>.size)
            nanBuffer.width = 1
            nanBuffer.height = 1
            nanBuffer.stride_bytes = 12
            nanBuffer.pixel_format = UInt32(SONY2FUJI_HDR_RGB32F_LINEAR)
            nanBuffer.color_encoding = UInt32(SONY2FUJI_HDR_LINEAR_SRGB)
            var outRgba8 = sony2fuji_buffer()
            let nanStatus = sony2fuji_hdr_encode_rgba8(&nanBuffer, &outRgba8)
            sony2fuji_release_buffer(&outRgba8)
            require(nanStatus == SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    "sony2fuji_hdr_encode_rgba8 did not reject non-finite pixel")
        }
        print("PASS Swift HDR ownership, source cache, full quality, export provenance and release")
    }
}
