import RawLabKit
import RawLabNative
import RawLabNativeTypes
import Foundation

extension RenderEngine {
    final class DisplayImage {
        var buffer = sony2fuji_buffer()
        var nativeSize: CGSize?
        var isProxy=false
        var isHDR = false
        init(_ url: URL,edge: Int?,sources: HDRSourceCache) throws {
            if let info=try HDRSourceInfo.probe(url) {
                let image: HDRImage
                if let edge { image=try sources.preview(url,info:info,longEdge:edge) }
                else { sources.clear(); image=try HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_FINAL) }
                let data=try HDRPresentation.makeSDRImage(image).dataProvider!.data!
                let count=CFDataGetLength(data)
                guard let owned=malloc(count) else { throw HDRDisplayFailure.invalidBuffer }
                memcpy(owned,CFDataGetBytePtr(data),count)
                buffer.data=owned
                buffer.width=UInt32(image.width); buffer.height=UInt32(image.height)
                buffer.stride_bytes=UInt32(image.width*4); buffer.size_bytes=count
                buffer.pixel_format=SONY2FUJI_PIXEL_RGBA8
                nativeSize=CGSize(width:image.nativeWidth,height:image.nativeHeight); isProxy=image.isProxy
                isHDR = true
                return
            }
            sources.clear()
            if let edge {
                var sourceWidth: UInt32 = 0, sourceHeight: UInt32 = 0
                let status = url.path.withCString {
                    sony2fuji_load_display_preview($0, UInt32(edge), &buffer, &sourceWidth, &sourceHeight)
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    throw RenderError.displayImage(status)
                }
                nativeSize = CGSize(width: Int(sourceWidth), height: Int(sourceHeight))
                isProxy = max(Int(sourceWidth), Int(sourceHeight)) > edge
                return
            }
            let status = url.path.withCString { sony2fuji_load_display_image($0, &buffer) }
            guard status == SONY2FUJI_STATUS_OK else {
                throw RenderError.displayImage(status)
            }
        }
        deinit { sony2fuji_release_buffer(&buffer) }
    }

    static func usesThumbnailDisplayCache(edge: Int?) -> Bool {
        guard let edge else { return false }
        return edge <= MasterRecipePreviewPlan.thumbnailLongEdge
    }

    func activeDisplayImage(forPreviewEdge edge: Int?, intent: sony2fuji_intent) -> DisplayImage? {
        let previewEdge = intent == SONY2FUJI_INTENT_PREVIEW ? edge : nil
        if Self.usesThumbnailDisplayCache(edge: previewEdge) {
            return thumbnailDisplayCache?.image
        }
        return displayCache?.image
    }

    func applyDisplayImage(_ image: DisplayImage, to options: inout sony2fuji_render_options_v1) {
        let buffer = image.buffer
        options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
        options.input_pixels = buffer.data.map(UnsafeRawPointer.init)
        options.input_width = buffer.width
        options.input_height = buffer.height
        options.input_pixel_format = buffer.pixel_format
        options.input_color_space = SONY2FUJI_COLOR_SRGB
        options.input_is_linear = 0
    }

    func withInput(_ url: URL, options: inout sony2fuji_render_options_v1,
                   operation: (inout sony2fuji_render_options_v1) -> sony2fuji_status) throws -> sony2fuji_status {
        if Self.isRasterInput(url) {
            let key = try RawWhiteBalanceCacheKey(url)
            let edge=options.intent==SONY2FUJI_INTENT_PREVIEW && options.preview_long_edge>0 ? Int(options.preview_long_edge) : nil
            let resolvedImage: DisplayImage
            if let edge, Self.usesThumbnailDisplayCache(edge: edge) {
                if thumbnailDisplayCache?.key != key || thumbnailDisplayCache?.edge != edge {
                    thumbnailDisplayCache = (key, edge, try DisplayImage(url, edge: edge, sources: hdrSources))
                }
                resolvedImage = thumbnailDisplayCache!.image
            } else {
                if thumbnailDisplayCache?.key != key || edge == nil {
                    thumbnailDisplayCache = nil
                }
                if displayCache?.key != key || displayCache?.edge != edge {
                    displayCache = (key,edge,try DisplayImage(url,edge:edge,sources:hdrSources))
                }
                resolvedImage = displayCache!.image
            }
            if resolvedImage.isHDR == false { hdrSources.clear() }
            applyDisplayImage(resolvedImage, to: &options)
        } else {
            thumbnailDisplayCache = nil
            hdrSources.clear()
        }
        return url.path.withCString { path in
            options.input_path = path
            return operation(&options)
        }
    }

    static func warmDefaultLensDatabase() {
        guard let database = Bundle.main.url(forResource: "Lensfun", withExtension: nil) else { return }
        warmLensDatabaseIfNeeded(database)
    }

    private static func warmLensDatabaseIfNeeded(_ url: URL) {
        let path = url.standardizedFileURL.path
        let shouldWarm = lensWarmupLock.withLock { warmedLensDatabasePaths.insert(path).inserted }
        guard shouldWarm else { return }
        DispatchQueue.global(qos: .utility).async {
            var warmSession: OpaquePointer?
            guard sony2fuji_session_create(&warmSession) == SONY2FUJI_STATUS_OK, let warmSession else { return }
            defer { sony2fuji_session_destroy(warmSession) }
            _ = path.withCString { sony2fuji_session_set_lens_database(warmSession, $0) }
        }
    }

    func ensureDefaultLensDatabaseConfigured() throws {
        guard let database = pendingDefaultLensDatabaseURL else { return }
        guard database.path.withCString({ sony2fuji_session_set_lens_database(session, $0) }) == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(L10n.text("镜头数据库不可用"))
        }
        pendingDefaultLensDatabaseURL = nil
    }

    func recreateSession() throws {
        releaseSurfaceCaches()
        try resetSession()
    }

    func releaseSurfaceCaches() {
        surfaceSizeCache.removeAll()
        nativeGeometrySizeCache.removeAll()
        displayCache = nil
        thumbnailDisplayCache = nil
        hdrSources.clear()
    }

    func resetSession() throws {
        paramChannel.invalidate()
        let oldSession = sessionHandleLock.withLock { () -> OpaquePointer? in
            let old = session
            session = nil
            return old
        }
        sony2fuji_session_destroy(oldSession)
        lensCatalogKey = nil
        lensCandidates = []
        var createdSession: OpaquePointer?
        guard sony2fuji_session_create(&createdSession) == SONY2FUJI_STATUS_OK, let createdSession else {
            throw RenderError.failed(L10n.text("无法创建处理会话"))
        }
        var config = sony2fuji_gpu_config()
        config.version = SONY2FUJI_GPU_CONFIG_VERSION
        config.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_config>.size)
        config.mode = gpuMode
        _ = sony2fuji_session_set_gpu_config(createdSession, &config)
        pendingDefaultLensDatabaseURL = nil
        if let database = lensDatabaseURL {
            guard database.path.withCString({ sony2fuji_session_set_lens_database(createdSession, $0) }) == SONY2FUJI_STATUS_OK else {
                sony2fuji_session_destroy(createdSession)
                throw RenderError.failed(L10n.text("镜头数据库不可用"))
            }
        } else if let database = Bundle.main.url(forResource: "Lensfun", withExtension: nil) {
            pendingDefaultLensDatabaseURL = database
            Self.warmLensDatabaseIfNeeded(database)
        }
        sessionHandleLock.withLock {
            session = createdSession
        }
    }

    func projectFocusPoint(
        _ info: FocusPointInfo,
        inputURL: URL?,
        geometry: GeometrySettings
    ) -> FocusPointProjection? {
        sessionHandleLock.withLock {
            FocusPointNative.project(
                session: session,
                inputURL: inputURL,
                info: info,
                geometry: geometry
            )
        }
    }

    var lastBackend: sony2fuji_render_backend { sony2fuji_session_get_last_backend(session) }
    var lastAIBackend: String { String(cString: sony2fuji_session_get_ai_backend(session)) }
    var rawDecodeCount: UInt64 { sony2fuji_session_get_raw_decode_count(session) }

    func lensInfo(for url: URL) -> LensInfo? {
        try? ensureDefaultLensDatabaseConfigured()
        let values = try? url.resourceValues(forKeys: [.contentModificationDateKey, .fileSizeKey])
        let key = LensCatalogKey(url: url.standardizedFileURL, modified: values?.contentModificationDate, size: values?.fileSize)
        if lensCatalogKey != key {
            var inspection = sony2fuji_lens_report_v2()
            var count: UInt32 = 0
            var profiles = [sony2fuji_lens_profile_v2](repeating: sony2fuji_lens_profile_v2(), count: 256)
            var status = url.path.withCString { input in
                profiles.withUnsafeMutableBufferPointer { storage in
                    sony2fuji_session_inspect_lens_v2(session, input, &inspection, storage.baseAddress, UInt32(storage.count), &count)
                }
            }
            if status == SONY2FUJI_STATUS_INVALID_ARGUMENT && Int(count) > profiles.count {
                profiles = [sony2fuji_lens_profile_v2](repeating: sony2fuji_lens_profile_v2(), count: Int(count))
                status = url.path.withCString { input in
                    profiles.withUnsafeMutableBufferPointer { storage in
                        sony2fuji_session_inspect_lens_v2(session, input, &inspection, storage.baseAddress, count, &count)
                    }
                }
            }
            guard status == SONY2FUJI_STATUS_OK else { return nil }
            lensCandidates = profiles.prefix(Int(count)).map { LensCandidate(id: nativeText($0.base.id), maker: nativeText($0.base.maker),
                model: nativeText($0.base.model), hasDistortion: $0.base.has_distortion != 0,
                hasTCA: $0.base.has_tca != 0, isMatch: $0.base.is_match != 0, hasVignetting: $0.has_vignetting != 0) }
            lensCatalogKey = key
        }
        var extended = sony2fuji_lens_report_v2()
        var report = sony2fuji_lens_report()
        guard sony2fuji_session_get_lens_report_v2(session, &extended) == SONY2FUJI_STATUS_OK else { return nil }
        report = extended.base
        return LensInfo(state: report.state, detectedLens: nativeText(report.lens_model),
            selectedLens: nativeText(report.profile.model), focalLength: report.focal_length,
            appliedDistortion: report.applied_distortion != 0, appliedTCA: report.applied_tca != 0,
            cropScale: report.crop_scale, candidates: lensCandidates, appliedVignetting: extended.applied_vignetting != 0)
    }
}

private func nativeText<T>(_ value: T) -> String {
    var copy = value
    return withUnsafeBytes(of: &copy) { bytes in String(decoding: bytes.prefix { $0 != 0 }, as: UTF8.self) }
}
