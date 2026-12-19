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
        // 只剥离预览副本；编辑记录保留引用，正式导出仍严格校验资源。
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
    private var storage: sony2fuji_hdr_image_pair_v1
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

    fileprivate func registerCacheAndByteCount(_ cache: HDRSourceCache) -> Int {
        Self.lifetimeLock.lock(); defer { Self.lifetimeLock.unlock() }
        cacheObservers.removeAll { $0.cache == nil }
        if !cacheObservers.contains(where: { $0.cache === cache }) {
            cacheObservers.append(WeakCacheRef(cache))
        }
        return baseByteCount + materializedSdrBytes
    }

    fileprivate func unregisterCache(_ cache: HDRSourceCache) {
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
        // 结构副本只是借用视图；其全部 buffer 由本对象统一持有和释放。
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
                       deferSdr: Bool = false,
                       cancelled: () -> Bool = { false }) throws -> HDRImage {
        try decode(url, info: info, intent: intent, longEdge: longEdge, session: session,
                   camera: camera, cameraAIKey: cameraAIKey, rawDetail: rawDetail, deferSdr: deferSdr,
                   progress: nil, cancelled: cancelled)
    }

    static func decode(_ url: URL, info: HDRSourceInfo, intent: sony2fuji_intent,
                       longEdge: Int? = nil, session: OpaquePointer? = nil,
                       camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
                       cameraAIKey: String? = nil,
                       rawDetail: Bool = true,
                       deferSdr: Bool = false,
                       progress: ((Double) -> Void)?,
                       cancelled: () -> Bool = { false }) throws -> HDRImage {
        try withoutActuallyEscaping(cancelled) { cancelled in
            guard intent==SONY2FUJI_INTENT_FINAL || intent==SONY2FUJI_INTENT_PREVIEW,
                  longEdge.map({ (1...65535).contains($0) }) ?? true,
                  intent != SONY2FUJI_INTENT_FINAL || longEdge==nil,
                  !info.isProRAW || intent != SONY2FUJI_INTENT_PREVIEW || longEdge != nil,
                  camera.isValid, camera.isDefault || info.isCameraRAW,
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
                            rawDetail: rawDetail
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
                                   rawDetail: Bool = true) throws -> (image: HDRImage, result: HDRViewportROIResult) {
        guard info.isCameraRAW else { throw HDRNativeError.invalidSettings }
        let camera = settings.cameraDevelopmentSettings
        guard camera.isValid else { throw HDRNativeError.invalidSettings }
        let profileURL = try camera.cameraProfile.map { try HDRCameraProfileAssetStore.url(for: $0) }
        var options = try makeRenderOptions(intent: SONY2FUJI_INTENT_PREVIEW, longEdge: longEdge)
        let editStateJSON = try hdrEditStateJSON(
            settings: settings,
            camera: camera,
            cameraProfileURL: profileURL,
            cameraProcessingVersion: Int(info.cameraProcessingVersion.rawValue),
            useCameraAI: useAI,
            cameraRawDetail: rawDetail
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

    private static func emptyPair() -> sony2fuji_hdr_image_pair_v1 {
        var value=sony2fuji_hdr_image_pair_v1(); value.version=1
        value.struct_size=UInt32(MemoryLayout.size(ofValue:value)); return value
    }
    private static func emptyDiagnostic() -> sony2fuji_hdr_diagnostic_v1 {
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
        cameraRawDetail: Bool = true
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
                cameraRawDetail: cameraRawDetail
            )
        } catch {
            throw HDRNativeError.invalidSettings
        }
    }

    private static func failure(_ status: sony2fuji_status,_ diagnostic: sony2fuji_hdr_diagnostic_v1) -> HDRNativeError {
        HDRSourceInfo.nativeError(status: status, diagnostic: diagnostic)
    }
}

// 只缓存不可变的解码来源；结果属于当前画布或短期任务，不复制进此缓存。
final class HDRSourceCache {
    static let shared=HDRSourceCache()
    private struct Key: Hashable {
        let url: URL
        let fingerprint: Data
        let cameraStamp: HDRSourceInfo.CameraStamp?
        let cameraProcessingVersion: UInt32
        let rawDetail: Bool
        let container: UInt32
        let camera: HDRCameraDevelopmentSettings
        let cameraAIKey: String?
        let lensDatabase: URL?
        let edge: Int
    }
    private struct Entry { let image: HDRImage; var accountedBytes: Int; var use: UInt64 }
    private var entries=[Key:Entry]()
    private var clock: UInt64=0
    private let lock=NSLock()
    let limit: Int
    private(set) var bytes=0
    init(limit: Int = 128*1024*1024) { self.limit=max(0,limit) }

    fileprivate func didMaterializeSDR(of image: HDRImage) {
        // Lock ordering: HDRSourceCache.lock -> HDRImage.lifetimeLock.
        lock.lock(); defer { lock.unlock() }
        guard let key = entries.first(where: { $0.value.image === image })?.key,
              var entry = entries[key] else { return }
        let current = image.byteCount
        let delta = current - entry.accountedBytes
        guard delta > 0 else { return }
        entry.accountedBytes = current
        entries[key] = entry
        bytes += delta
        while bytes > limit, let oldest = entries.min(by: { $0.value.use < $1.value.use }) {
            bytes -= oldest.value.accountedBytes
            let removed = entries.removeValue(forKey: oldest.key)
            removed?.image.unregisterCache(self)
        }
    }

    func preview(_ url: URL, info: HDRSourceInfo, longEdge: Int, session: OpaquePointer? = nil,
                 camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(), lensDatabase: URL? = nil,
                 cameraAIKey: String? = nil,
                 rawDetail: Bool = true,
                 cancelled: () -> Bool = { false }) throws -> HDRImage {
        let longEdge = info.isProRAW ? min(longEdge, HDRSourceInfo.proRAWPreviewLimit) : longEdge
        lock.lock(); defer { lock.unlock() }
        if entries.keys.contains(where:{ $0.url != url.standardizedFileURL || $0.fingerprint != info.fingerprint || $0.cameraStamp != info.cameraStamp || $0.container != info.native.container }) {
            for entry in entries.values { entry.image.unregisterCache(self) }
            entries.removeAll(); bytes=0
        }
        clock &+= 1
        let effectiveRawDetail = info.cameraProcessingVersion == SONY2FUJI_PROCESSING_FRONTEND_V4 ? rawDetail : true
        let key=Key(url:url.standardizedFileURL,fingerprint:info.fingerprint,cameraStamp:info.cameraStamp,
                    cameraProcessingVersion:info.cameraProcessingVersion.rawValue,rawDetail:effectiveRawDetail,container:info.native.container,
                    camera:camera,cameraAIKey:cameraAIKey,
                    lensDatabase:camera.lensActive ? lensDatabase?.standardizedFileURL : nil,edge:longEdge)
        if var cached=entries[key] {
            if let profile = camera.cameraProfile { try HDRCameraProfileAssetStore.url(for: profile) }
            cached.use=clock; entries[key]=cached; return cached.image
        }
        let image=try HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_PREVIEW,longEdge:longEdge,session:session,
                                      camera:camera,cameraAIKey:cameraAIKey,rawDetail:rawDetail,
                                      deferSdr:info.isCameraRAW && !info.isProRAW,cancelled:cancelled)
        if image.byteCount<=limit {
            let accounted = image.registerCacheAndByteCount(self)
            if accounted<=limit {
                while bytes+accounted>limit, let oldest=entries.min(by:{ $0.value.use<$1.value.use }) {
                    bytes-=oldest.value.accountedBytes
                    let removed=entries.removeValue(forKey:oldest.key)
                    removed?.image.unregisterCache(self)
                }
                entries[key]=Entry(image:image,accountedBytes:accounted,use:clock); bytes+=accounted
            } else {
                image.unregisterCache(self)
            }
        }
        return image
    }

    func autoExposure(_ url: URL, settings: HDRSettings, proRAWDecodeVersion: Int?,
                      session: OpaquePointer?, lensDatabase: URL? = nil, cameraAIKey: String? = nil,
                      processing: sony2fuji_processing_version = SONY2FUJI_PROCESSING_BASIC_V3,
                      rawDetail: Bool = true) throws -> Double {
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion) }
        let source = try preview(url, info: info, longEdge: 1280, session: info.isCameraRAW ? session : nil,
                                 camera:settings.cameraDevelopmentSettings,lensDatabase:lensDatabase,cameraAIKey:cameraAIKey,
                                 rawDetail:rawDetail)
        var exposure: Float = 0
        var diagnostic = sony2fuji_hdr_diagnostic_v1()
        diagnostic.version = SONY2FUJI_HDR_VERSION
        diagnostic.struct_size = UInt32(MemoryLayout<sony2fuji_hdr_diagnostic_v1>.size)
        let status = source.withPair {
            sony2fuji_hdr_estimate_auto_exposure($0, Float(settings.temperature), Float(settings.tint), &exposure, &diagnostic)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw HDRSourceInfo.nativeError(status: status, diagnostic: diagnostic)
        }
        return Double(exposure)
    }

    func clear() {
        lock.lock()
        for entry in entries.values { entry.image.unregisterCache(self) }
        entries.removeAll(); bytes=0
        lock.unlock()
    }
}

enum JpegSizeEstimatorNative {
    static func estimate(
        nativeWidth: Int,
        nativeHeight: Int,
        longEdge: Int?,
        jpegQuality: Int,
        colorSpace: ExportColorSpace,
        isHDR: Bool,
        previewSurface: IOSurfaceFrame? = nil,
        previewImage: CGImage? = nil
    ) -> JpegSizeEstimate? {
        guard nativeWidth > 0, nativeHeight > 0 else { return nil }
        var config = sony2fuji_jpeg_size_estimate_config_v1()
        config.version = 1
        config.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_config_v1>.size)
        config.native_width = UInt32(nativeWidth)
        config.native_height = UInt32(nativeHeight)
        config.long_edge = UInt32(max(0, longEdge ?? 0))
        config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.color_space = colorSpace.coreCode
        config.codec = UInt32(isHDR ? SONY2FUJI_ESTIMATE_HDR_JPEG.rawValue : SONY2FUJI_ESTIMATE_SDR_JPEG.rawValue)

        var result = sony2fuji_jpeg_size_estimate_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)

        #if canImport(IOSurface)
        if let previewSurface,
           let nativeFormat = nativePixelFormat(for: previewSurface.pixelFormat),
           previewSurface.width > 0,
           previewSurface.height > 0 {
            let ioSurface = unsafeBitCast(previewSurface.surface, to: IOSurfaceRef.self)
            if IOSurfaceLock(ioSurface, .readOnly, nil) == 0 {
                defer { IOSurfaceUnlock(ioSurface, .readOnly, nil) }
                let base = IOSurfaceGetBaseAddress(ioSurface)
                let stride = IOSurfaceGetBytesPerRow(ioSurface)
                let allocSize = IOSurfaceGetAllocSize(ioSurface)
                if stride >= previewSurface.width * bytesPerPixel(nativeFormat),
                   allocSize >= stride * previewSurface.height {
                    var buffer = sony2fuji_buffer(
                        data: base,
                        size_bytes: allocSize,
                        width: UInt32(previewSurface.width),
                        height: UInt32(previewSurface.height),
                        stride_bytes: UInt32(stride),
                        pixel_format: nativeFormat
                    )
                    if sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK {
                        return makeEstimate(result)
                    }
                }
            }
        }
        #endif

        if let previewImage, let sampleResult = estimateFromCGImage(previewImage, config: &config) {
            return sampleResult
        }

        guard sony2fuji_estimate_jpeg_file_size(nil, &config, &result) == SONY2FUJI_STATUS_OK else {
            return nil
        }
        return makeEstimate(result)
    }

    private static func nativePixelFormat(for rawValue: UInt32) -> sony2fuji_pixel_format? {
        switch rawValue {
        case UInt32(SONY2FUJI_PIXEL_RGB8.rawValue): return SONY2FUJI_PIXEL_RGB8
        case UInt32(SONY2FUJI_PIXEL_RGBA8.rawValue): return SONY2FUJI_PIXEL_RGBA8
        case UInt32(SONY2FUJI_PIXEL_BGRA8.rawValue): return SONY2FUJI_PIXEL_BGRA8
        default: return nil
        }
    }

    private static func bytesPerPixel(_ format: sony2fuji_pixel_format) -> Int {
        format == SONY2FUJI_PIXEL_RGB8 ? 3 : 4
    }

    private static func estimateFromCGImage(
        _ image: CGImage,
        config: inout sony2fuji_jpeg_size_estimate_config_v1
    ) -> JpegSizeEstimate? {
        let width = image.width
        let height = image.height
        guard width > 0, height > 0 else { return nil }
        if image.bitsPerComponent == 8,
           let rawFormat = cgImagePixelFormat(image),
           let data = image.dataProvider?.data {
            let length = CFDataGetLength(data)
            let stride = image.bytesPerRow
            if stride >= width * bytesPerPixel(rawFormat),
               length >= stride * height,
               let ptr = CFDataGetBytePtr(data) {
                var buffer = sony2fuji_buffer(
                    data: UnsafeMutableRawPointer(mutating: ptr),
                    size_bytes: length,
                    width: UInt32(width),
                    height: UInt32(height),
                    stride_bytes: UInt32(stride),
                    pixel_format: rawFormat
                )
                var result = sony2fuji_jpeg_size_estimate_result_v1()
                result.version = 1
                result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)
                if sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK {
                    return makeEstimate(result)
                }
            }
        }

        let maxDim = max(width, height)
        let scale = maxDim > 512 ? 512.0 / Double(maxDim) : 1.0
        let sampleWidth = max(1, Int((Double(width) * scale).rounded()))
        let sampleHeight = max(1, Int((Double(height) * scale).rounded()))
        let sampleStride = sampleWidth * 4
        var bytes = [UInt8](repeating: 0, count: sampleStride * sampleHeight)
        let colorSpace = image.colorSpace ?? CGColorSpaceCreateDeviceRGB()
        let bitmapInfo = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.premultipliedLast.rawValue
        guard let ctx = CGContext(
            data: &bytes,
            width: sampleWidth,
            height: sampleHeight,
            bitsPerComponent: 8,
            bytesPerRow: sampleStride,
            space: colorSpace,
            bitmapInfo: bitmapInfo
        ) else {
            return nil
        }
        ctx.interpolationQuality = .none
        ctx.draw(image, in: CGRect(x: 0, y: 0, width: sampleWidth, height: sampleHeight))
        var result = sony2fuji_jpeg_size_estimate_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)
        let ok = bytes.withUnsafeMutableBytes { raw -> Bool in
            var buffer = sony2fuji_buffer(
                data: raw.baseAddress,
                size_bytes: raw.count,
                width: UInt32(sampleWidth),
                height: UInt32(sampleHeight),
                stride_bytes: UInt32(sampleStride),
                pixel_format: SONY2FUJI_PIXEL_RGBA8
            )
            return sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK
        }
        return ok ? makeEstimate(result) : nil
    }

    private static func cgImagePixelFormat(_ image: CGImage) -> sony2fuji_pixel_format? {
        let info = image.bitmapInfo
        let byteOrder = info.intersection(.byteOrderMask)
        let alpha = image.alphaInfo
        if image.bitsPerPixel == 24 {
            if byteOrder == .byteOrderDefault || byteOrder == .byteOrder32Big {
                return SONY2FUJI_PIXEL_RGB8
            }
            return nil
        }
        guard image.bitsPerPixel == 32 else { return nil }
        if byteOrder == .byteOrder32Little {
            if alpha == .first || alpha == .premultipliedFirst || alpha == .noneSkipFirst {
                return SONY2FUJI_PIXEL_BGRA8
            }
            return nil
        }
        if byteOrder == .byteOrderDefault || byteOrder == .byteOrder32Big {
            if alpha == .last || alpha == .premultipliedLast || alpha == .noneSkipLast {
                return SONY2FUJI_PIXEL_RGBA8
            }
        }
        return nil
    }

    private static func makeEstimate(_ result: sony2fuji_jpeg_size_estimate_result_v1) -> JpegSizeEstimate {
        JpegSizeEstimate(
            outputWidth: Int(result.output_width),
            outputHeight: Int(result.output_height),
            estimatedBytes: result.estimated_bytes,
            minBytes: result.min_bytes,
            maxBytes: result.max_bytes,
            usedImageSample: result.used_image_sample != 0
        )
    }

    static func probeNativeSize(url: URL, geometry: GeometrySettings, processing: sony2fuji_processing_version) -> (width: Int, height: Int)? {
        if let source = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
           let props = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
           let rawW = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
           let rawH = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
           rawW > 0, rawH > 0 {
            let orientation = (props[kCGImagePropertyOrientation] as? NSNumber)?.intValue ?? 1
            let oriented = (5...8).contains(orientation)
                ? CGSize(width: rawH, height: rawW)
                : CGSize(width: rawW, height: rawH)
            if let native = try? hdrNativeGeometrySize(oriented, geometry: geometry),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
            return (Int(oriented.width), Int(oriented.height))
        }
        if let info = try? HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing),
           info.native.width > 0, info.native.height > 0 {
            let oriented = CGSize(width: Int(info.native.width), height: Int(info.native.height))
            if let native = try? hdrNativeGeometrySize(oriented, geometry: geometry),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
            return (Int(info.native.width), Int(info.native.height))
        }
        return nil
    }
}
