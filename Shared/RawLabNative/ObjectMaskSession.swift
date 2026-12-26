import CoreGraphics
import CSony2Fuji
import Foundation
import RawLabKit

/// lutools 里「选择物体」的会话。只在 `ObjectMaskRunner` 的队列上用。
public final class ObjectMaskSession: ObjectMaskCore, @unchecked Sendable {
    public static let imageLongEdge = 2048
    /// 模型在下载目录里的名字，本机不支持时为 nil。
    public static let catalogKey = sony2fuji_object_mask_catalog_key().map { String(cString: $0) }

    private let findModel: () throws -> URL
    private var session: OpaquePointer?

    /// `findModel` 每次打开照片前在后台队列上调用。
    public init(findModel: @escaping () throws -> URL) {
        self.findModel = findModel
    }

    deinit { sony2fuji_object_session_close(session) }

    public func modelDirectory() throws -> URL {
        guard sony2fuji_object_mask_available() != 0 else { throw ObjectMaskFailure.unsupported }
        return try findModel()
    }

    public func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {
        close()
        let rowBytes = image.width * 4
        guard let context = CGContext(data: nil, width: image.width, height: image.height, bitsPerComponent: 8, bytesPerRow: rowBytes,
                                      space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue),
              let pixels = context.data else { throw ObjectMaskFailure.outOfMemory }
        context.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        try request.checkCancellation()

        var opened: OpaquePointer?
        try withExtendedLifetime(context) {
            _ = try modelDirectory.path.withCString { directory in
                var call = sony2fuji_object_open_request_v1()
                call.version = SONY2FUJI_OBJECT_MASK_VERSION
                call.struct_size = UInt32(MemoryLayout.size(ofValue: call))
                call.pixels = UnsafePointer(pixels.assumingMemoryBound(to: UInt8.self))
                call.width = UInt32(image.width)
                call.height = UInt32(image.height)
                call.row_bytes = rowBytes
                call.pixel_format = SONY2FUJI_PIXEL_RGBA8
                call.model_directory = directory
                call.is_cancelled = Self.isCancelled
                call.cancel_context = Unmanaged.passUnretained(request).toOpaque()
                return try Self.answer { sony2fuji_object_session_open(&call, &opened, $0) }
            }
        }
        session = opened
    }

    public func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try ask(prompt, request) { sony2fuji_object_session_select(session, $0, $1) }
    }

    public func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        var options = sony2fuji_object_refine_options_v1()
        options.version = SONY2FUJI_OBJECT_MASK_VERSION
        options.struct_size = UInt32(MemoryLayout.size(ofValue: options))
        options.fine_level = SONY2FUJI_SUBJECT_FINE
        options.free_pixels = UInt64(freePixels)
        options.free_chars = UInt64(freeCharacters)
        return try ask(prompt, request) { sony2fuji_object_session_refine(session, $0, &options, $1) }
    }

    public func idle() { sony2fuji_object_session_idle(session) }

    public func close() {
        sony2fuji_object_session_close(session)
        session = nil
    }

    /// 模型刚落盘、界面仍显示“正在安装”时在后台队列预热一次小图，隐藏首次 Core ML 编译延迟；内存或后台中断不影响已安装结果。
    public static func warmUpInstalledModel(at directory: URL, cancellation: AIModelInstallCancellation) {
        dispatchPrecondition(condition: .notOnQueue(.main))
        guard sony2fuji_object_mask_available() != 0, !cancellation.isCancelled,
              let image = makeWarmupImage() else { return }
        let request = SubjectMaskRequest()
        cancellation.attachCancelHandler { request.cancel() }
        defer { cancellation.attachCancelHandler(nil) }
        let session = ObjectMaskSession { directory }
        try? session.open(image, modelDirectory: directory, request: request)
        session.close()
    }

    private static func makeWarmupImage() -> CGImage? {
        let side = 64
        guard let context = CGContext(
            data: nil, width: side, height: side, bitsPerComponent: 8, bytesPerRow: side * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
        ) else { return nil }
        context.setFillColor(red: 0.18, green: 0.2, blue: 0.24, alpha: 1)
        context.fill(CGRect(x: 0, y: 0, width: side, height: side))
        context.setFillColor(red: 0.85, green: 0.82, blue: 0.76, alpha: 1)
        context.fill(CGRect(x: 16, y: 16, width: 32, height: 32))
        return context.makeImage()
    }

    private static let isCancelled: sony2fuji_cancel_callback = { context in
        context.map { Unmanaged<SubjectMaskRequest>.fromOpaque($0).takeUnretainedValue().isCancelled } == true ? 1 : 0
    }

    private func ask(
        _ prompt: ObjectPrompt, _ request: SubjectMaskRequest,
        _ call: (UnsafePointer<sony2fuji_object_prompt_v1>, UnsafeMutablePointer<sony2fuji_object_result_v1>) -> sony2fuji_status
    ) throws -> ObjectSelection? {
        let points = prompt.points.map { sony2fuji_object_point(x: Float($0.x), y: Float($0.y), add: $0.add ? 1 : 0) }
        return try points.withUnsafeBufferPointer { points in
            var asked = sony2fuji_object_prompt_v1()
            asked.version = SONY2FUJI_OBJECT_MASK_VERSION
            asked.struct_size = UInt32(MemoryLayout.size(ofValue: asked))
            if let box = prompt.box {
                asked.has_box = 1
                asked.box = (Float(box.minX), Float(box.minY), Float(box.maxX), Float(box.maxY))
            }
            asked.points = points.baseAddress
            asked.point_count = UInt32(points.count)
            asked.is_cancelled = Self.isCancelled
            asked.cancel_context = Unmanaged.passUnretained(request).toOpaque()
            return try Self.answer { call(&asked, $0) }
        }
    }

    /// 选区是空的，或只是打开了会话时返回 nil。
    private static func answer(_ call: (UnsafeMutablePointer<sony2fuji_object_result_v1>) -> sony2fuji_status) throws -> ObjectSelection? {
        var result = sony2fuji_object_result_v1()
        guard call(&result) == SONY2FUJI_STATUS_OK else { throw ObjectMaskFailure.failed }
        defer { sony2fuji_object_result_release(&result) }
        if let message = result.message {
            DiagnosticCenter.recordBreadcrumb(category: "render", stage: "objectMask", message: String(cString: message))
        }
        switch result.outcome {
        case SONY2FUJI_SUBJECT_OK: break
        case SONY2FUJI_SUBJECT_NO_SUBJECT: return nil
        case SONY2FUJI_SUBJECT_MODEL_MISSING: throw ObjectMaskFailure.modelMissing
        case SONY2FUJI_SUBJECT_UNSUPPORTED: throw ObjectMaskFailure.unsupported
        case SONY2FUJI_SUBJECT_OUT_OF_MEMORY: throw ObjectMaskFailure.outOfMemory
        case SONY2FUJI_SUBJECT_MASK_TOO_LARGE: throw ObjectMaskFailure.maskTooLarge
        case SONY2FUJI_SUBJECT_CANCELLED: throw ObjectMaskFailure.cancelled
        default: throw ObjectMaskFailure.failed
        }
        guard let data = result.data, let pixels = result.pixels else { return nil }
        let rect = [result.rect.0, result.rect.1, result.rect.2, result.rect.3].map(Double.init)
        guard let area = LocalMaskRasterRect(edges: rect),
              let raster = LocalMaskRaster(width: Int(result.width), height: Int(result.height), data: String(cString: data),
                                           source: result.source.map { String(cString: $0) }, rect: area) else {
            throw ObjectMaskFailure.failed
        }
        return ObjectSelection(raster: raster, coverage: Data(bytes: pixels, count: raster.pixelCount),
                               hasFineEdge: result.edge != SONY2FUJI_OBJECT_EDGE_COARSE)
    }
}

public extension ObjectMaskModelPackage {
    static let shared: ObjectMaskModelPackage? = ObjectMaskSession.catalogKey.map { key in
        let store = AIModelPackageStore(
            storageRoot: ObjectMaskModelPackage.defaultStorageRoot,
            descriptor: AIModelCatalog.bundledDescriptor(platform: key),
            resumePartialDownloads: true,
            excludeFromBackup: true
        )
        let manager = AIModelPackageManager(
            store: store,
            isRuntimeSupported: { true },
            postInstallWarmup: { dir, cancellation in
                ObjectMaskSession.warmUpInstalledModel(at: dir, cancellation: cancellation)
            }
        )
        return ObjectMaskModelPackage(manager: manager)
    }
}
