import Accelerate
import CoreGraphics
import CoreML
import Foundation
import RawLabKit
import RawLabNativeTypes
import Vision

enum SubjectMaskFailure: Error, Equatable {
    case noSubject
    case unsupportedDevice
    case maskTooLarge
    case stackFull
    case outdated
    case failed
}

/// 一次识别的身份，也是取消开关。界面在主线程取消，识别在后台线程检查。
final class SubjectMaskRequest: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    private var visionRequest: VNRequest?

    var isCancelled: Bool { lock.withLock { cancelled } }

    func cancel() {
        lock.withLock {
            cancelled = true
            visionRequest?.cancel()
        }
    }

    func checkCancellation() throws {
        if isCancelled { throw CancellationError() }
    }

    func attach(_ request: VNRequest) throws {
        try lock.withLock {
            if cancelled { throw CancellationError() }
            visionRequest = request
        }
    }
}

enum SubjectMaskDetector {
    static let imageLongEdge = 2048
    /// 先用 1536；轮廓太碎、编码超过长度上限时再逐级缩小。
    static let maskLongEdges = [1536, 1024, 512]
    static let source = "apple-vision/subject/1"

    static func detect(in image: CGImage, request: SubjectMaskRequest) throws -> LocalMaskRaster {
        let vision = VNGenerateForegroundInstanceMaskRequest()
        guard let device = hardwareDevice(in: try vision.supportedComputeStageDevices[.main] ?? []) else {
            throw SubjectMaskFailure.unsupportedDevice
        }
        vision.setComputeDevice(device, for: .main)
        try request.attach(vision)
        let handler = VNImageRequestHandler(cgImage: image)
        try handler.perform([vision])
        try request.checkCancellation()
        guard let result = vision.results?.first, !result.allInstances.isEmpty else { throw SubjectMaskFailure.noSubject }
        return try raster(from: result.generateScaledMaskForImage(forInstances: result.allInstances, from: handler))
    }

    /// AI 推理只用硬件（#785）。Vision 只给出 CPU 时返回 nil，由界面提示本机不支持。
    static func hardwareDevice(in devices: [MLComputeDevice]) -> MLComputeDevice? {
        devices.first { if case .neuralEngine = $0 { return true } else { return false } }
            ?? devices.first { if case .gpu = $0 { return true } else { return false } }
    }

    static func raster(from mask: CVPixelBuffer) throws -> LocalMaskRaster {
        guard CVPixelBufferGetPixelFormatType(mask) == kCVPixelFormatType_OneComponent32Float,
              CVPixelBufferLockBaseAddress(mask, .readOnly) == kCVReturnSuccess else { throw SubjectMaskFailure.failed }
        defer { CVPixelBufferUnlockBaseAddress(mask, .readOnly) }
        let width = CVPixelBufferGetWidth(mask), height = CVPixelBufferGetHeight(mask)
        let input = vImage_Buffer(data: CVPixelBufferGetBaseAddress(mask), height: vImagePixelCount(height),
                                  width: vImagePixelCount(width), rowBytes: CVPixelBufferGetBytesPerRow(mask))
        for longEdge in maskLongEdges {
            if let raster = try raster(from: input, longEdge: longEdge) { return raster }
        }
        throw SubjectMaskFailure.maskTooLarge
    }

    /// 编码超过单个蒙版的长度上限时返回 nil。
    private static func raster(from mask: vImage_Buffer, longEdge: Int) throws -> LocalMaskRaster? {
        var input = mask
        let width = Int(mask.width), height = Int(mask.height)
        let scale = min(1, Double(longEdge) / Double(max(width, height, 1)))
        let outWidth = max(1, Int((Double(width) * scale).rounded()))
        let outHeight = max(1, Int((Double(height) * scale).rounded()))
        var scaled = [Float](repeating: 0, count: outWidth * outHeight)
        var pixels = [UInt8](repeating: 0, count: outWidth * outHeight)
        let converted = scaled.withUnsafeMutableBytes { floats in
            pixels.withUnsafeMutableBytes { bytes in
                var output = vImage_Buffer(data: floats.baseAddress, height: vImagePixelCount(outHeight),
                                           width: vImagePixelCount(outWidth), rowBytes: outWidth * MemoryLayout<Float>.stride)
                var gray = vImage_Buffer(data: bytes.baseAddress, height: vImagePixelCount(outHeight),
                                         width: vImagePixelCount(outWidth), rowBytes: outWidth)
                return vImageScale_PlanarF(&input, &output, nil, vImage_Flags(kvImageHighQualityResampling)) == kvImageNoError
                    && vImageConvert_PlanarFtoPlanar8(&output, &gray, 1, 0, vImage_Flags(kvImageNoFlags)) == kvImageNoError
            }
        }
        guard converted else { throw SubjectMaskFailure.failed }
        guard pixels.contains(where: { $0 != 0 }) else { throw SubjectMaskFailure.noSubject }
        guard let data = try encode(pixels, width: outWidth, height: outHeight) else { return nil }
        guard let raster = LocalMaskRaster(width: outWidth, height: outHeight, data: data, source: source) else {
            throw SubjectMaskFailure.failed
        }
        return raster
    }

    /// 压缩和 base64 只在 lutools 做，这里是唯一的调用点。超过长度上限时返回 nil。
    static func encode(_ pixels: [UInt8], width: Int, height: Int) throws -> String? {
        precondition(pixels.count == width * height)
        var text: UnsafeMutablePointer<CChar>?
        let status = sony2fuji_raster_mask_encode(pixels, UInt32(width), UInt32(height), width, &text)
        defer { sony2fuji_raster_mask_free(text) }
        if status == 2 { return nil }
        guard status == 0, let text else { throw SubjectMaskFailure.failed }
        return String(cString: text)
    }
}

extension RenderEngine {
    /// 局部蒙版的坐标在镜头校正之后、裁剪旋转透视之前，识别用的图也必须停在这一步。
    func maskSpaceImage(_ url: URL, settings: Adjustments, edge: Int, shouldCancel: @escaping () -> Bool) throws -> CGImage {
        var neutral = settings.stage4NeutralSettings()
        neutral.geometry = nil
        let render = { [self] (settings: Adjustments) in
            try self.render(url, settings: settings, lut: nil, edge: edge, viewportPreview: true,
                            includeStatistics: false, includeClipping: false, shouldCancel: shouldCancel)
        }
        let rendered: RenderedImage?
        do {
            rendered = try render(neutral)
        } catch RenderError.aiNotReady {
            neutral.aiDenoiseEnabled = false
            rendered = try render(neutral)
        }
        guard let image = rendered?.image else { throw SubjectMaskFailure.failed }
        return image
    }
}
