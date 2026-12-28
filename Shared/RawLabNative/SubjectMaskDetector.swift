import Accelerate
import CoreGraphics
import CoreML
import CSony2Fuji
import Foundation
import RawLabKit
import Vision

public enum SubjectMaskDetector {
    public static let imageLongEdge = 2048
    /// 先用 1536；轮廓太碎、编码超过长度上限时再逐级缩小。
    static let maskLongEdges = [1536, 1024, 512]
    static let source = "apple-vision/subject/1"

    public static func detect(in image: CGImage, request: SubjectMaskRequest) throws -> LocalMaskRaster {
        let vision = VNGenerateForegroundInstanceMaskRequest()
        guard let device = try hardwareDevice(for: vision) else {
            throw SubjectMaskFailure.unsupportedDevice
        }
        vision.setComputeDevice(device, for: .main)
        try request.onCancel { vision.cancel() }
        let handler = VNImageRequestHandler(cgImage: image)
        try handler.perform([vision])
        try request.checkCancellation()
        guard let result = vision.results?.first, !result.allInstances.isEmpty else { throw SubjectMaskFailure.noSubject }
        return try raster(from: result.generateScaledMaskForImage(forInstances: result.allInstances, from: handler))
    }

    private static func hardwareDevice(for vision: VNRequest) throws -> MLComputeDevice? {
        #if targetEnvironment(simulator)
        // 模拟器会列出 GPU，但 Vision 在上面建不起来，实际只有 CPU 能用。
        return nil
        #else
        return hardwareDevice(in: try vision.supportedComputeStageDevices[.main] ?? [])
        #endif
    }

    /// AI 推理只用硬件（#785）。Vision 只给出 CPU 时返回 nil，由界面提示本机不支持。
    public static func hardwareDevice(in devices: [MLComputeDevice]) -> MLComputeDevice? {
        devices.first { if case .neuralEngine = $0 { return true } else { return false } }
            ?? devices.first { if case .gpu = $0 { return true } else { return false } }
    }

    /// `mask` 是 Vision 刚给的那一份，会原地修改。
    public static func raster(from mask: CVPixelBuffer) throws -> LocalMaskRaster {
        guard CVPixelBufferGetPixelFormatType(mask) == kCVPixelFormatType_OneComponent32Float,
              CVPixelBufferLockBaseAddress(mask, []) == kCVReturnSuccess else { throw SubjectMaskFailure.failed }
        defer { CVPixelBufferUnlockBaseAddress(mask, []) }
        let width = CVPixelBufferGetWidth(mask), height = CVPixelBufferGetHeight(mask)
        let base = CVPixelBufferGetBaseAddress(mask), rowBytes = CVPixelBufferGetBytesPerRow(mask)
        guard sony2fuji_subject_restore_vision_border(base?.assumingMemoryBound(to: Float.self), UInt32(width), UInt32(height), rowBytes)
                == SONY2FUJI_STATUS_OK else { throw SubjectMaskFailure.failed }
        let input = vImage_Buffer(data: base, height: vImagePixelCount(height), width: vImagePixelCount(width), rowBytes: rowBytes)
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
    public static func encode(_ pixels: [UInt8], width: Int, height: Int) throws -> String? {
        precondition(pixels.count == width * height)
        var text: UnsafeMutablePointer<CChar>?
        let status = sony2fuji_raster_mask_encode(pixels, UInt32(width), UInt32(height), width, &text)
        defer { sony2fuji_raster_mask_free(text) }
        if status == 2 { return nil }
        guard status == 0, let text else { throw SubjectMaskFailure.failed }
        return String(cString: text)
    }
}
