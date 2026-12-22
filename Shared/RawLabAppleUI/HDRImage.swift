import RawLabKit
import RawLabNativeTypes
import Foundation
import ImageIO
#if canImport(IOSurface)
import IOSurface
#endif

enum HDRLookAssetStore {
    static func installHDRSilver() throws -> HDRLookSettings {
        guard let source = Bundle.main.url(forResource: "HDR Silver", withExtension: "cube", subdirectory: "BundledLooks/HDR") else {
            throw invalidAsset
        }
        return try install(source)
    }

    static func install(_ source: URL, in directory: URL = HDRLookSettings.directory) throws -> HDRLookSettings {
        let access = source.startAccessingSecurityScopedResource()
        defer { if access { source.stopAccessingSecurityScopedResource() } }
        guard source.pathExtension.lowercased() == "cube" else { throw invalidAsset }
        let bytes = try HDRLookSettings.readAssetBytes(source)
        let manager = FileManager.default
        try manager.createDirectory(at: directory, withIntermediateDirectories: true)
        let staging = directory.appendingPathComponent(".import-\(UUID().uuidString).cube")
        defer { try? manager.removeItem(at: staging) }
        try bytes.write(to: staging, options: .withoutOverwriting)
        let hash = try fingerprint(staging)
        let name = source.deletingPathExtension().lastPathComponent
        let settings = HDRLookSettings(sha256: hash, name: name, strength: 1)
        guard settings.isValid, let destination = settings.asset(in: directory) else { throw invalidAsset }
        do { try manager.moveItem(at: staging, to: destination) }
        catch {
            guard manager.fileExists(atPath: destination.path), try fingerprint(destination) == hash else { throw error }
        }
        return settings
    }

    private static var invalidAsset: HDRNativeError {
        HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT, reason: UInt32(SONY2FUJI_HDR_REASON_LOOK_RESOURCE),
            field: UInt32(SONY2FUJI_HDR_FIELD_LOOK))
    }

    private static func fingerprint(_ url: URL) throws -> String {
        var info = sony2fuji_hdr_look_info_v1()
        info.version = 1; info.struct_size = UInt32(MemoryLayout.size(ofValue: info))
        let status = url.path.withCString { sony2fuji_hdr_probe_look($0, &info, nil) }
        guard status == SONY2FUJI_STATUS_OK else { throw invalidAsset }
        return withUnsafeBytes(of: info.sha256) { String(decoding: $0.prefix(64), as: UTF8.self) }
    }
}

enum HDRCameraProfileAssetStore {
    static var directory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/HDRCameraProfiles", isDirectory: true)
    }

    static func install(_ source: URL, in directory: URL = Self.directory) throws -> HDRCameraProfile {
        let access = source.startAccessingSecurityScopedResource()
        defer { if access { source.stopAccessingSecurityScopedResource() } }
        guard ["dcp", "rlook"].contains(source.pathExtension.lowercased()) else {
            throw error(status: SONY2FUJI_STATUS_INVALID_ARGUMENT)
        }
        let bytes = try HDRLookSettings.readAssetBytes(source)
        let manager = FileManager.default
        try manager.createDirectory(at: directory, withIntermediateDirectories: true)
        let staging = directory.appendingPathComponent(".import-\(UUID().uuidString)")
        defer { try? manager.removeItem(at: staging) }
        try bytes.write(to: staging, options: .withoutOverwriting)
        var info = sony2fuji_hdr_camera_profile_info_v1()
        info.version = 1; info.struct_size = UInt32(MemoryLayout.size(ofValue: info))
        let status = staging.path.withCString { sony2fuji_hdr_probe_camera_profile($0, &info, nil) }
        guard status == SONY2FUJI_STATUS_OK else { throw error(status: status) }
        let digest = withUnsafeBytes(of: info.sha256) { String(decoding: $0.prefix(64), as: UTF8.self) }
        let profile = HDRCameraProfile(sha256: digest, name: source.deletingPathExtension().lastPathComponent)
        guard profile.isValid else { throw error(status: SONY2FUJI_STATUS_INVALID_ARGUMENT) }
        try bytes.write(to: asset(profile, in: directory), options: .atomic)
        return profile
    }

    @discardableResult static func url(for profile: HDRCameraProfile, in directory: URL = Self.directory) throws -> URL {
        let url = asset(profile, in: directory)
        guard FileManager.default.isReadableFile(atPath: url.path) else {
            throw error(status: SONY2FUJI_STATUS_IO_ERROR)
        }
        return url
    }

    private static func asset(_ profile: HDRCameraProfile, in directory: URL) -> URL {
        directory.appendingPathComponent(profile.sha256).appendingPathExtension("profile")
    }

    private static func error(status: sony2fuji_status) -> HDRNativeError {
        HDRNativeError(status: status, reason: UInt32(SONY2FUJI_HDR_REASON_CAMERA_PROFILE),
            field: UInt32(SONY2FUJI_HDR_FIELD_CAMERA_DEVELOPMENT))
    }
}
extension HDRSettings {
    var missingResourceMessage: String? {
        if let asset = lookSettings.asset(), !FileManager.default.isReadableFile(atPath: asset.path) {
            return L10n.text("上次使用的外观不可用，请重新选择或导入外观。")
        }
        if let profile = cameraDevelopmentSettings.cameraProfile,
           (try? HDRCameraProfileAssetStore.url(for: profile)) == nil {
            return L10n.text("找不到 HDR 相机配置，请重新导入。")
        }
        return nil
    }

    func previewSettings(lookDirectory: URL = HDRLookSettings.directory,
                         profileDirectory: URL = HDRCameraProfileAssetStore.directory) -> HDRSettings {
        var preview = self
        if let asset = lookSettings.asset(in: lookDirectory), !FileManager.default.isReadableFile(atPath: asset.path) {
            preview.lookSettings = HDRLookSettings()
        }
        if let profile = cameraDevelopmentSettings.cameraProfile,
           (try? HDRCameraProfileAssetStore.url(for: profile, in: profileDirectory)) == nil {
            preview.cameraDevelopmentSettings.cameraProfile = nil
        }
        return preview
    }
}

import CoreGraphics

func hdrNativeGeometrySize(_ source: CGSize, geometry: GeometrySettings) throws -> CGSize {
    let width=Double(source.width),height=Double(source.height)
    guard width.isFinite,height.isFinite,width>0,height>0,width<=Double(UInt32.max),height<=Double(UInt32.max),
          width.rounded()==width,height.rounded()==height else { throw HDRNativeError.invalidSettings }
    var settings=HDRSettings(); settings.geometry=geometry
    var options = try HDRImage.makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW)
    let editStateJSON = try HDRImage.hdrEditStateJSON(settings: settings)
    var outputWidth: UInt32=0,outputHeight: UInt32=0
    var diagnostic=sony2fuji_hdr_diagnostic_v1(); diagnostic.version=1
    diagnostic.struct_size=UInt32(MemoryLayout.size(ofValue:diagnostic))
    let status = editStateJSON.withCString { json in
        sony2fuji_hdr_geometry_size_json(UInt32(width),UInt32(height),&options,json,&outputWidth,&outputHeight,&diagnostic)
    }
    guard status==SONY2FUJI_STATUS_OK else {
        throw HDRSourceInfo.nativeError(status: status, diagnostic: diagnostic)
    }
    return CGSize(width:Int(outputWidth),height:Int(outputHeight))
}

struct HDRViewportROI: Equatable, Sendable {
    var normX0: Double
    var normY0: Double
    var normX1: Double
    var normY1: Double
    var maxOutputLongEdge: Int
    var baseContentHeadroom: Float
    var sourceX0: Int = 0
    var sourceY0: Int = 0
    var fullSourceWidth: Int = 0
    var fullSourceHeight: Int = 0
}

struct HDRViewportROIResult: Equatable, Sendable {
    let nativeX0: Int
    let nativeY0: Int
    let nativeX1: Int
    let nativeY1: Int
    let fullNativeWidth: Int
    let fullNativeHeight: Int
    let isProxy: Bool
}

struct HDRSourceBounds: Equatable, Sendable {
    let sourceX0: Int
    let sourceY0: Int
    let sourceX1: Int
    let sourceY1: Int
    let nativeX0: Int
    let nativeY0: Int
    let nativeX1: Int
    let nativeY1: Int
    let fullNativeWidth: Int
    let fullNativeHeight: Int
    let outputWidth: Int
    let outputHeight: Int
}

final class HDRImage {
    private final class WeakCacheRef {
        weak var cache: HDRSourceCache?
        init(_ cache: HDRSourceCache) { self.cache = cache }
    }
    var storage: sony2fuji_hdr_image_pair_v1
    let sourceURL: URL
    let sourceInfo: HDRSourceInfo
    private static let lifetimeLock=NSLock()
    private static var livingBytes=0
    private static var livingCount=0
    private var materializedSdrBytes=0
    private var cacheObservers=[WeakCacheRef]()

    var width: Int { Int(storage.hdr.width) }
    var height: Int { Int(storage.hdr.height) }
    var nativeWidth: Int { Int(storage.native_width) }
    var nativeHeight: Int { Int(storage.native_height) }
    var outputNativeWidth: Int { Int(storage.output_native_width) }
    var outputNativeHeight: Int { Int(storage.output_native_height) }
    private var baseByteCount: Int { Int(storage.hdr.size_bytes+storage.sdr.size_bytes) }
    var byteCount: Int {
        Self.lifetimeLock.lock(); defer { Self.lifetimeLock.unlock() }
        return baseByteCount + materializedSdrBytes
    }
    var isProxy: Bool { storage.is_proxy != 0 }
    var sourceHeadroom: Float { storage.source_headroom }
    var editedHeadroom: Float { storage.hdr.content_headroom }
    static var liveAllocations: (count: Int, bytes: Int) {
        lifetimeLock.lock(); defer { lifetimeLock.unlock() }
        return (livingCount,livingBytes)
    }

    private init(owned: sony2fuji_hdr_image_pair_v1, url: URL, info: HDRSourceInfo) {
        storage=owned; sourceURL=url; sourceInfo=info
        Self.lifetimeLock.lock(); Self.livingCount+=1; Self.livingBytes+=baseByteCount; Self.lifetimeLock.unlock()
    }
    deinit {
        Self.lifetimeLock.lock()
        Self.livingCount-=1
        Self.livingBytes-=baseByteCount + materializedSdrBytes
        Self.lifetimeLock.unlock()
        sony2fuji_hdr_release_pair(&storage)
    }

    func registerCacheAndByteCount(_ cache: HDRSourceCache) -> Int {
        Self.lifetimeLock.lock(); defer { Self.lifetimeLock.unlock() }
        cacheObservers.removeAll { $0.cache == nil }
        if !cacheObservers.contains(where: { $0.cache === cache }) {
            cacheObservers.append(WeakCacheRef(cache))
        }
        return baseByteCount + materializedSdrBytes
    }

    func unregisterCache(_ cache: HDRSourceCache) {
        Self.lifetimeLock.lock(); defer { Self.lifetimeLock.unlock() }
        cacheObservers.removeAll { $0.cache == nil || $0.cache === cache }
    }

    private func recordMaterializedSDRBytes(_ sdrBytes: Int) {
        guard sdrBytes > 0 else { return }
        let observers: [HDRSourceCache]
        Self.lifetimeLock.lock()
        if storage.sdr.data == nil && materializedSdrBytes == 0 {
            materializedSdrBytes = sdrBytes
            Self.livingBytes += sdrBytes
            cacheObservers.removeAll { $0.cache == nil }
            observers = cacheObservers.compactMap(\.cache)
        } else {
            observers = []
        }
        Self.lifetimeLock.unlock()
        for cache in observers {
            cache.didMaterializeSDR(of: self)
        }
    }

    func withPair<T>(_ body: (UnsafePointer<sony2fuji_hdr_image_pair_v1>) throws -> T) rethrows -> T {
        var view=storage
        return try withExtendedLifetime(self) { try withUnsafePointer(to:&view,body) }
    }

    static func cameraAIKey(_ url: URL, session: OpaquePointer?) throws -> String {
        var key = [CChar](repeating: 0, count: 65)
        var diagnostic = emptyDiagnostic()
        let status = url.path.withCString { path in
            key.withUnsafeMutableBufferPointer {
                sony2fuji_hdr_camera_ai_key(session, path, $0.baseAddress, UInt32($0.count), &diagnostic)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return String(cString: key)
    }

    private final class SessionCallbackBox {
        let check: (() -> Bool)?
        let progress: ((Double) -> Void)?
        init(check: (() -> Bool)?, progress: ((Double) -> Void)?) {
            self.check = check
            self.progress = progress
        }
    }

    static func withSessionCallbacks<T>(
        _ session: OpaquePointer?,
        cancelled: (() -> Bool)? = nil,
        progress: ((Double) -> Void)? = nil,
        _ body: () throws -> T
    ) throws -> T {
        guard let session, cancelled != nil || progress != nil else {
            if cancelled?() == true || Task.isCancelled { throw CancellationError() }
            return try body()
        }
        return try withoutActuallyEscaping(cancelled ?? { false }) { cancelFn in
            try withoutActuallyEscaping(progress ?? { _ in }) { progressFn in
                let box = SessionCallbackBox(
                    check: cancelled == nil ? nil : { cancelFn() || Task.isCancelled },
                    progress: progress == nil ? nil : progressFn
                )
                let opaque = Unmanaged.passUnretained(box).toOpaque()
                if cancelled != nil {
                    let st = sony2fuji_session_set_cancellation_callback(session, { pointer in
                        guard let pointer else { return 0 }
                        return Unmanaged<SessionCallbackBox>.fromOpaque(pointer).takeUnretainedValue().check?() == true ? 1 : 0
                    }, opaque)
                    guard st == SONY2FUJI_STATUS_OK else { throw HDRNativeError.invalidSettings }
                }
                if progress != nil {
                    let st = sony2fuji_session_set_hdr_progress_callback(session, { pointer, completed, total in
                        guard let pointer, total > 0 else { return }
                        let fraction = min(1.0, max(0.0, Double(completed) / Double(total)))
                        Unmanaged<SessionCallbackBox>.fromOpaque(pointer).takeUnretainedValue().progress?(fraction)
                    }, opaque)
                    guard st == SONY2FUJI_STATUS_OK else {
                        if cancelled != nil { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
                        throw HDRNativeError.invalidSettings
                    }
                }
                defer {
                    if cancelled != nil { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
                    if progress != nil { _ = sony2fuji_session_set_hdr_progress_callback(session, nil, nil) }
                    withExtendedLifetime(box) {}
                }
                if box.check?() == true { throw CancellationError() }
                return try body()
            }
        }
    }

    static func decode(_ url: URL, info: HDRSourceInfo, intent: sony2fuji_intent,
                       longEdge: Int? = nil, session: OpaquePointer? = nil,
                       camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
                       cameraAIKey: String? = nil,
                       rawDetail: Bool = true,
                       captureSharpening: CaptureSharpeningSettings? = nil,
                       deferSdr: Bool = false,
                       cancelled: () -> Bool = { false }) throws -> HDRImage {
        try decode(url, info: info, intent: intent, longEdge: longEdge, session: session,
                   camera: camera, cameraAIKey: cameraAIKey, rawDetail: rawDetail,
                   captureSharpening: captureSharpening, deferSdr: deferSdr,
                   progress: nil, cancelled: cancelled)
    }

    static func decode(_ url: URL, info: HDRSourceInfo, intent: sony2fuji_intent,
                       longEdge: Int? = nil, session: OpaquePointer? = nil,
                       camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
                       cameraAIKey: String? = nil,
                       rawDetail: Bool = true,
                       captureSharpening: CaptureSharpeningSettings? = nil,
                       deferSdr: Bool = false,
                       progress: ((Double) -> Void)?,
                       cancelled: () -> Bool = { false }) throws -> HDRImage {
        try withoutActuallyEscaping(cancelled) { cancelled in
            guard intent==SONY2FUJI_INTENT_FINAL || intent==SONY2FUJI_INTENT_PREVIEW,
                  longEdge.map({ (1...65535).contains($0) }) ?? true,
                  intent != SONY2FUJI_INTENT_FINAL || longEdge==nil,
                  !info.isProRAW || intent != SONY2FUJI_INTENT_PREVIEW || longEdge != nil,
                  camera.isValid, camera.isDefault || info.isCameraRAW,
                  captureSharpening?.isValid ?? true,
                  cameraAIKey == nil || (info.isCameraRAW && session != nil && camera.cameraProfile == nil) else {
                throw HDRNativeError.invalidSettings
            }
            let effectiveLongEdge = info.isProRAW ? longEdge.map { min($0, HDRSourceInfo.proRAWPreviewLimit) } : longEdge
            let profileURL = try camera.cameraProfile.map { try HDRCameraProfileAssetStore.url(for: $0) }
            var decodeSession = session
            defer {
                if session == nil, let decodeSession { sony2fuji_session_destroy(decodeSession) }
            }
            if info.isCameraRAW || progress != nil {
                if decodeSession == nil {
                    let status = sony2fuji_session_create(&decodeSession)
                    guard status == SONY2FUJI_STATUS_OK else {
                        throw HDRNativeError(status: status, reason: UInt32(SONY2FUJI_HDR_REASON_OUT_OF_MEMORY),
                            field: UInt32(SONY2FUJI_HDR_FIELD_SESSION))
                    }
                }
            }
            let cameraDevJSON: String? = info.isCameraRAW
                ? try {
                    do {
                        return try CanonicalEditRecipe.hdrCameraDevelopmentJSON(
                            camera: camera,
                            cameraProfileURL: profileURL,
                            processingVersion: Int(info.cameraProcessingVersion.rawValue),
                            useAI: cameraAIKey != nil,
                            rawDetail: rawDetail,
                            captureSharpening: captureSharpening
                        )
                    } catch {
                        throw HDRNativeError.invalidSettings
                    }
                }()
                : nil
            var options=sony2fuji_hdr_decode_options_v1()
            options.version=1; options.struct_size=UInt32(MemoryLayout.size(ofValue:options))
            options.intent=UInt32(intent.rawValue); options.long_edge=UInt32(effectiveLongEdge ?? 0)
            var result=emptyPair(); var diagnostic=emptyDiagnostic()
            let status = try withSessionCallbacks(decodeSession, cancelled: cancelled, progress: progress) {
                url.path.withCString { path in
                    if let cameraDevJSON {
                        return cameraDevJSON.withCString { json in
                            if deferSdr && !info.isProRAW {
                                return sony2fuji_hdr_decode_camera_raw_lazy_json(decodeSession, path, &options, json, &result, &diagnostic)
                            }
                            return sony2fuji_hdr_decode_camera_raw_json(decodeSession, path, &options, json, &result, &diagnostic)
                        }
                    }
                    return sony2fuji_hdr_decode_with_session(decodeSession, path, &options, &result, &diagnostic)
                }
            }
            if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
            guard status==SONY2FUJI_STATUS_OK else { throw failure(status,diagnostic) }
            let actual=withUnsafeBytes(of:result.source_sha256) { Data($0) }
            let sameSource = info.isDevelopedRAW
                ? (try? HDRSourceInfo.CameraStamp(url)) == info.cameraStamp
                : actual == info.fingerprint
            let sameAI = cameraAIKey.map { (try? Self.cameraAIKey(url, session: decodeSession)) == $0 } ?? true
            guard sameSource && sameAI else {
                sony2fuji_hdr_release_pair(&result)
                throw HDRNativeError(status:SONY2FUJI_STATUS_INVALID_ARGUMENT,
                    reason:UInt32(SONY2FUJI_HDR_REASON_SOURCE_CHANGED),field:UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
            }
            return HDRImage(owned:result,url:url,info:info)
        }
    }

    func ensureSDRBuffer() throws -> sony2fuji_hdr_buffer_v1 {
        var sdr = sony2fuji_hdr_buffer_v1()
        sdr.version = SONY2FUJI_HDR_VERSION
        sdr.struct_size = UInt32(MemoryLayout<sony2fuji_hdr_buffer_v1>.size)
        var diagnostic = Self.emptyDiagnostic()
        let status = withPair { pair in
            sony2fuji_hdr_ensure_sdr(pair, &sdr, &diagnostic)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw Self.failure(status, diagnostic) }
        if storage.sdr.data == nil && sdr.data != nil && sdr.size_bytes > 0 {
            recordMaterializedSDRBytes(Int(sdr.size_bytes))
        }
        return sdr
    }

    func rendered(session: OpaquePointer, settings: HDRSettings, intent: sony2fuji_intent,
                  longEdge: Int? = nil, outputSharpening: OutputSharpening = .off,
                  cancelled: (() -> Bool)? = nil,
                  progress: ((Double) -> Void)? = nil,
                  paramChannel: RFB1SessionChannelState? = nil) throws -> HDRImage {
        var options = try Self.makeRenderOptions(intent: intent, longEdge: longEdge)
        var result=Self.emptyPair(); var diagnostic=Self.emptyDiagnostic()
        let status: sony2fuji_status
        if let paramChannel {
            let snapshot: RFB1Snapshot
            do {
                snapshot = try RFB1Snapshot.hdr(settings, outputSharpening: outputSharpening)
            } catch {
                throw HDRNativeError.invalidSettings
            }
            status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
                let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                    sony2fuji_apply_params_binary(session, ptr, count)
                }
                guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                return withPair { pair in
                    sony2fuji_hdr_render_committed(session,pair,&options,&result,&diagnostic)
                }
            }
        } else {
            let editStateJSON = try Self.hdrEditStateJSON(settings: settings, outputSharpening: outputSharpening)
            status = try Self.withSessionCallbacks(session, cancelled: cancelled, progress: progress) {
                withPair { pair in
                    editStateJSON.withCString { json in
                        sony2fuji_hdr_render_json(session,pair,&options,json,&result,&diagnostic)
                    }
                }
            }
        }
        if status == SONY2FUJI_STATUS_CANCELLED { throw CancellationError() }
        guard status==SONY2FUJI_STATUS_OK else { throw Self.failure(status,diagnostic) }
        return HDRImage(owned:result,url:sourceURL,info:sourceInfo)
    }

    static func roiSourceBounds(nativeWidth: Int, nativeHeight: Int, settings: HDRSettings,
                                roi: HDRViewportROI, longEdge: Int? = nil) throws -> HDRSourceBounds {
        guard nativeWidth > 0, nativeHeight > 0 else { throw HDRNativeError.invalidSettings }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(settings: settings)
        var nativeRoi = makeNativeRoi(roi)
        var bounds = sony2fuji_hdr_roi_source_bounds_v1()
        bounds.version = 1
        bounds.struct_size = UInt32(MemoryLayout.size(ofValue: bounds))
        var diagnostic = emptyDiagnostic()
        let status = editStateJSON.withCString { json in
            sony2fuji_hdr_roi_source_bounds_json(UInt32(nativeWidth), UInt32(nativeHeight),
                                                 &options, json, &nativeRoi, &bounds, &diagnostic)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return HDRSourceBounds(
            sourceX0: Int(bounds.source_x0), sourceY0: Int(bounds.source_y0),
            sourceX1: Int(bounds.source_x1), sourceY1: Int(bounds.source_y1),
            nativeX0: Int(bounds.native_x0), nativeY0: Int(bounds.native_y0),
            nativeX1: Int(bounds.native_x1), nativeY1: Int(bounds.native_y1),
            fullNativeWidth: Int(bounds.full_native_width),
            fullNativeHeight: Int(bounds.full_native_height),
            outputWidth: Int(bounds.output_width),
            outputHeight: Int(bounds.output_height)
        )
    }

    func renderedROI(session: OpaquePointer, settings: HDRSettings, roi: HDRViewportROI,
                     longEdge: Int? = nil, paramChannel: RFB1SessionChannelState? = nil) throws -> (image: HDRImage, result: HDRViewportROIResult) {
        var options = try Self.makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: longEdge)
        var nativeRoi = Self.makeNativeRoi(roi)
        var result = Self.emptyPair()
        var outRoi = Self.emptyRoiResult()
        var diagnostic = Self.emptyDiagnostic()
        let status: sony2fuji_status
        if let paramChannel {
            let snapshot: RFB1Snapshot
            do {
                snapshot = try RFB1Snapshot.hdr(settings)
            } catch {
                throw HDRNativeError.invalidSettings
            }
            let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                sony2fuji_apply_params_binary(session, ptr, count)
            }
            if applyStatus == SONY2FUJI_STATUS_OK {
                status = withPair { pair in
                    sony2fuji_hdr_render_roi_committed(session, pair, &options, &nativeRoi, &result, &outRoi, &diagnostic)
                }
            } else {
                status = applyStatus
            }
        } else {
            let editStateJSON = try Self.hdrEditStateJSON(settings: settings)
            status = withPair { pair in
                editStateJSON.withCString { json in
                    sony2fuji_hdr_render_roi_json(session, pair, &options, json, &nativeRoi, &result, &outRoi, &diagnostic)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw Self.failure(status, diagnostic) }
        return (HDRImage(owned: result, url: sourceURL, info: sourceInfo), Self.makeRoiResult(outRoi))
    }

    static func renderCameraRawROI(session: OpaquePointer, url: URL, info: HDRSourceInfo,
                                   settings: HDRSettings, roi: HDRViewportROI,
                                   longEdge: Int? = nil, useAI: Bool = false,
                                   rawDetail: Bool = true,
                                   captureSharpening: CaptureSharpeningSettings? = nil) throws -> (image: HDRImage, result: HDRViewportROIResult) {
        guard info.isCameraRAW else { throw HDRNativeError.invalidSettings }
        let camera = settings.cameraDevelopmentSettings
        guard camera.isValid, captureSharpening?.isValid ?? true else { throw HDRNativeError.invalidSettings }
        let profileURL = try camera.cameraProfile.map { try HDRCameraProfileAssetStore.url(for: $0) }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(
            settings: settings,
            camera: camera,
            cameraProfileURL: profileURL,
            cameraProcessingVersion: Int(info.cameraProcessingVersion.rawValue),
            useCameraAI: useAI,
            cameraRawDetail: rawDetail,
            cameraCaptureSharpening: captureSharpening
        )
        var nativeRoi = makeNativeRoi(roi)
        var result = emptyPair()
        var outRoi = emptyRoiResult()
        var diagnostic = emptyDiagnostic()
        let status = url.path.withCString { path in
            editStateJSON.withCString { json in
                sony2fuji_hdr_render_camera_raw_roi_json(session, path, &options, json,
                                                         &nativeRoi, &result, &outRoi, &diagnostic)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return (HDRImage(owned: result, url: url, info: info), makeRoiResult(outRoi))
    }

    static func renderFileROI(session: OpaquePointer, url: URL, info: HDRSourceInfo,
                              settings: HDRSettings, roi: HDRViewportROI,
                              longEdge: Int? = nil) throws -> (image: HDRImage, result: HDRViewportROIResult) {
        guard !info.isCameraRAW else { throw HDRNativeError.invalidSettings }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(settings: settings)
        var nativeRoi = makeNativeRoi(roi)
        var result = emptyPair()
        var outRoi = emptyRoiResult()
        var diagnostic = emptyDiagnostic()
        let status = url.path.withCString { path in
            editStateJSON.withCString { json in
                sony2fuji_hdr_render_file_roi_json(session, path, &options, json, &nativeRoi, &result, &outRoi, &diagnostic)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw failure(status, diagnostic) }
        return (HDRImage(owned: result, url: url, info: info), makeRoiResult(outRoi))
    }

    static func clearSessionCache(session: OpaquePointer) {
        sony2fuji_hdr_clear_session_cache(session)
    }

    private static func emptyPair() -> sony2fuji_hdr_image_pair_v1 {
        var value=sony2fuji_hdr_image_pair_v1(); value.version=1
        value.struct_size=UInt32(MemoryLayout.size(ofValue:value)); return value
    }
    static func emptyDiagnostic() -> sony2fuji_hdr_diagnostic_v1 {
        var value=sony2fuji_hdr_diagnostic_v1(); value.version=1
        value.struct_size=UInt32(MemoryLayout.size(ofValue:value)); return value
    }
    private static func emptyRoiResult() -> sony2fuji_hdr_roi_result_v1 {
        var value = sony2fuji_hdr_roi_result_v1()
        value.version = 1
        value.struct_size = UInt32(MemoryLayout.size(ofValue: value))
        return value
    }
    private static func makeNativeRoi(_ roi: HDRViewportROI) -> sony2fuji_hdr_roi_v1 {
        var value = sony2fuji_hdr_roi_v1()
        value.version = 1
        value.struct_size = UInt32(MemoryLayout.size(ofValue: value))
        value.norm_x0 = roi.normX0
        value.norm_y0 = roi.normY0
        value.norm_x1 = roi.normX1
        value.norm_y1 = roi.normY1
        value.max_output_long_edge = UInt32(max(0, roi.maxOutputLongEdge))
        value.base_content_headroom = roi.baseContentHeadroom
        value.source_x0 = UInt32(max(0, roi.sourceX0))
        value.source_y0 = UInt32(max(0, roi.sourceY0))
        value.full_source_width = UInt32(max(0, roi.fullSourceWidth))
        value.full_source_height = UInt32(max(0, roi.fullSourceHeight))
        return value
    }
    private static func makeRoiResult(_ raw: sony2fuji_hdr_roi_result_v1) -> HDRViewportROIResult {
        HDRViewportROIResult(
            nativeX0: Int(raw.native_x0), nativeY0: Int(raw.native_y0),
            nativeX1: Int(raw.native_x1), nativeY1: Int(raw.native_y1),
            fullNativeWidth: Int(raw.full_native_width),
            fullNativeHeight: Int(raw.full_native_height),
            isProxy: raw.is_proxy != 0
        )
    }
    static func makeRenderOptions(intent: sony2fuji_intent, longEdge: Int? = nil) throws -> sony2fuji_hdr_render_options_v1 {
        guard intent == SONY2FUJI_INTENT_PREVIEW || intent == SONY2FUJI_INTENT_FINAL,
              longEdge.map({ (1...65535).contains($0) }) ?? true else {
            throw HDRNativeError.invalidSettings
        }
        var options = sony2fuji_hdr_render_options_v1()
        options.version = UInt32(SONY2FUJI_HDR_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_hdr_render_options_v1>.size)
        options.intent = UInt32(intent.rawValue)
        options.long_edge = UInt32(longEdge ?? 0)
        return options
    }

    static func hdrEditStateJSON(
        settings: HDRSettings,
        outputSharpening: OutputSharpening = .off,
        lookDirectory: URL = HDRLookSettings.directory,
        camera: HDRCameraDevelopmentSettings? = nil,
        cameraProfileURL: URL? = nil,
        cameraProcessingVersion: Int? = nil,
        useCameraAI: Bool = false,
        cameraRawDetail: Bool = true,
        cameraCaptureSharpening: CaptureSharpeningSettings? = nil
    ) throws -> String {
        do {
            return try CanonicalEditRecipe.hdrSessionStateJSON(
                settings: settings,
                outputSharpening: outputSharpening,
                lookDirectory: lookDirectory,
                camera: camera,
                cameraProfileURL: cameraProfileURL,
                cameraProcessingVersion: cameraProcessingVersion,
                useCameraAI: useCameraAI,
                cameraRawDetail: cameraRawDetail,
                cameraCaptureSharpening: cameraCaptureSharpening
            )
        } catch {
            throw HDRNativeError.invalidSettings
        }
    }

    static func failure(_ status: sony2fuji_status,_ diagnostic: sony2fuji_hdr_diagnostic_v1) -> HDRNativeError {
        HDRSourceInfo.nativeError(status: status, diagnostic: diagnostic)
    }
}

