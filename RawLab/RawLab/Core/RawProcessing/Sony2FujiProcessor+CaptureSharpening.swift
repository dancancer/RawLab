import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes
import UIKit

extension Sony2FujiProcessor {
    func applyDefaultCaptureSharpening(
        _ settings: inout RawSettings,
        url: URL,
        isRaw: Bool,
        defaults: CaptureSharpeningDefaults = .load()
    ) {
        guard isRaw,
              url.pathExtension.lowercased() != "x3f",
              settings.processing.supportsRawFrontEndV4 else {
            return
        }
        settings.captureSharpening = defaults.initialSettings
    }

    func getCaptureSharpeningReport() -> CaptureSharpeningReport? {
        previewSession.captureSharpeningReport { session in
            readCaptureSharpeningReport(from: session)
        }
    }

    func readCaptureSharpeningReport(from session: OpaquePointer) -> CaptureSharpeningReport? {
        var report = sony2fuji_capture_sharpening_report_v1()
        report.version = UInt32(SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION)
        report.struct_size = UInt32(MemoryLayout<sony2fuji_capture_sharpening_report_v1>.size)
        guard sony2fuji_session_get_capture_sharpening_report(session, &report) == SONY2FUJI_STATUS_OK else {
            return nil
        }
        return CaptureSharpeningReport(native: report)
    }

    func renderCaptureSharpeningMaskPreview(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        normalizedRect: CGRect = CGRect(x: 0, y: 0, width: 1, height: 1),
        maxLongEdge: Int = 1280
    ) -> UIImage? {
        guard maxLongEdge > 0,
              normalizedRect.width > 0,
              normalizedRect.height > 0 else {
            return nil
        }
        let x0 = Float(max(0.0, min(1.0, normalizedRect.minX)))
        let y0 = Float(max(0.0, min(1.0, normalizedRect.minY)))
        let x1 = Float(max(0.0, min(1.0, normalizedRect.maxX)))
        let y1 = Float(max(0.0, min(1.0, normalizedRect.maxY)))
        guard x1 > x0, y1 > y0 else { return nil }
        let clampedEdge = UInt32(min(16384, max(1, maxLongEdge)))

        return try? withRawSessionChannel(reuse: true, inputType: SONY2FUJI_INPUT_RAW) { session, paramChannel in
            try configureGPU(session)
            let snapshot: RFB1Snapshot
            if settings.isHDREditing, var hdr = settings.hdr {
                hdr.geometry = settings.geometrySettings
                let camera = hdr.cameraDevelopmentSettings
                let profileURL = try camera.cameraProfile.map { try HDRCameraProfileAssetStore.url(for: $0) }
                snapshot = try RFB1Snapshot.hdr(
                    hdr,
                    inputType: "raw",
                    camera: camera,
                    cameraProfileURL: profileURL,
                    cameraProcessingVersion: settings.processing.version,
                    useCameraAI: settings.hdrCameraAIEnabled,
                    cameraRawDetail: settings.rawDetail,
                    cameraCaptureSharpening: settings.captureSharpening
                )
            } else {
                snapshot = try encodeSessionSnapshot(
                    settings,
                    inputType: SONY2FUJI_INPUT_RAW,
                    lutPath: lutURL?.path
                )
            }
            let applyStatus = paramChannel.apply(snapshot) { ptr, count in
                sony2fuji_apply_params_binary(session, ptr, count)
            }
            guard applyStatus == SONY2FUJI_STATUS_OK else { return nil }

            var out = sony2fuji_buffer()
            defer { sony2fuji_release_buffer(&out) }
            let status = url.path.withCString { path in
                sony2fuji_session_render_capture_sharpening_mask_preview(
                    session, path, x0, y0, x1, y1, clampedEdge, &out
                )
            }
            guard status == SONY2FUJI_STATUS_OK,
                  let buffer = try? takeBuffer(&out),
                  let cgImage = makeCGImage(from: buffer) else {
                return nil
            }
            return UIImage(cgImage: cgImage, scale: 1, orientation: .up)
        }
    }
}
