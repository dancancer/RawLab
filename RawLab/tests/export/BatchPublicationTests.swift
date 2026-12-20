import RawLabKit
import Foundation
import Photos
import CoreGraphics
import ImageIO

@main
struct BatchPublicationTests {
    static func require(_ condition: @autoclosure () -> Bool, _ message: String) throws {
        guard condition() else {
            throw NSError(domain: "BatchPublicationRegression", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: message])
        }
        print("PASS: \(message)")
    }

    static func writeRasterFixture(to url: URL) throws {
        let colorSpace = CGColorSpaceCreateDeviceRGB()
        var pixels: [UInt8] = [
            40, 80, 120, 255, 180, 100, 50, 255, 90, 160, 70, 255,
            210, 70, 110, 255, 70, 180, 190, 255, 200, 200, 220, 255
        ]
        let image = pixels.withUnsafeMutableBytes { bytes -> CGImage? in
            guard let context = CGContext(data: bytes.baseAddress, width: 3, height: 2,
                                           bitsPerComponent: 8, bytesPerRow: 12,
                                           space: colorSpace,
                                           bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
            else { return nil }
            return context.makeImage()
        }
        guard let image,
              let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil)
        else { throw NSError(domain: "BatchPublicationRegression", code: 2) }
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else {
            throw NSError(domain: "BatchPublicationRegression", code: 3)
        }
    }

    @MainActor static func waitForCompletion(_ model: BatchExportModel,
                                             timeout: TimeInterval = 90) async throws {
        let deadline = Date().addingTimeInterval(timeout)
        while model.isRunning && Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        try require(!model.isRunning, "Batch model finishes before the \(Int(timeout)) second deadline")
    }

    @MainActor static func testRasterBatchRender(root: URL, journal: BatchJournalStore) async throws {
        let rasterURL = root.appendingPathComponent("batch-source.jpg")
        try writeRasterFixture(to: rasterURL)
        var settings = RawSettings.default
        settings.exposure = 0.25
        settings.hslSettings.set(.saturation, channel: 2, value: -20)
        settings.effectSettings.vignetteAmount = -25
        let source = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "raster-source"),
                                         sourceFile: .externallyManaged(rasterURL), displayName: "batch-source.jpg",
                                         sourceKind: .raster, settings: settings)
        let rasterTarget = BatchTarget(identity: PhotoIdentity(resourceIdentifier: "raster-target"),
                                       sourceURL: rasterURL, displayName: "batch-target.jpg",
                                       sourceKind: .raster)
        var targets = [rasterTarget]
        let rawURL = Bundle.main.url(forResource: "batch-raw-fixture", withExtension: "DNG")
            ?? ProcessInfo.processInfo.environment["RAWLAB_TEST_RAW"].map(URL.init(fileURLWithPath:))
        if let rawURL, FileManager.default.fileExists(atPath: rawURL.path) {
            targets.append(BatchTarget(identity: PhotoIdentity(resourceIdentifier: "raw-target"),
                                       sourceURL: rawURL, displayName: "raw-target.ARW",
                                       sourceKind: .raw))
        }
        try require(Set(targets.map(\.sourceKind)) == [.raster, .raw],
                    "Batch model receives both raster and RAW targets")
        let preview = try await BatchExportModel(job: BatchExportJob(source: source, targets: targets),
                                                  journalStore: journal).preview(target: rasterTarget)
        try require(preview.image.cgImage != nil, "Batch model previews a strict-loaded raster target")

        let jpegDirectory = root.appendingPathComponent("jpeg-output", isDirectory: true)
        try FileManager.default.createDirectory(at: jpegDirectory, withIntermediateDirectories: true)
        let jpegModel = BatchExportModel(
            job: BatchExportJob(source: source, targets: targets), journalStore: journal,
            jpegWriter: { data, name, _, checkpoint in
                let destination = jpegDirectory.appendingPathComponent(name)
                try data.write(to: destination)
                try checkpoint("file:\(destination.path)")
            })
        jpegModel.start()
        try await waitForCompletion(jpegModel)
        try require(jpegModel.job.status == .completed && jpegModel.job.targets.allSatisfy { $0.status == .succeeded },
                    "Batch model completes mixed raster/RAW JPEG rendering through the processor")
        let jpegOutputs = try FileManager.default.contentsOfDirectory(at: jpegDirectory, includingPropertiesForKeys: nil)
        try require(jpegOutputs.count == targets.count && jpegOutputs.allSatisfy {
            CGImageSourceCreateWithURL($0 as CFURL, nil) != nil
        }, "Batch model publishes readable JPEG output for every mixed target")

        let pngDirectory = root.appendingPathComponent("png-output", isDirectory: true)
        try FileManager.default.createDirectory(at: pngDirectory, withIntermediateDirectories: true)
        let pngModel = BatchExportModel(
            job: BatchExportJob(source: source, targets: targets, outputFormat: .png, outputSharpening: .standard),
            journalStore: journal,
            jpegWriter: { data, name, _, checkpoint in
                let destination = pngDirectory.appendingPathComponent(name)
                try data.write(to: destination)
                try checkpoint("file:\(destination.path)")
            })
        pngModel.start()
        try await waitForCompletion(pngModel)
        try require(pngModel.job.status == .completed && pngModel.job.targets.allSatisfy { $0.status == .succeeded },
                    "Batch model completes mixed raster/RAW 16-bit PNG rendering with output sharpening")
        let pngOutputs = try FileManager.default.contentsOfDirectory(at: pngDirectory, includingPropertiesForKeys: nil)
        try require(pngOutputs.count == targets.count && pngOutputs.allSatisfy { url in
            url.pathExtension.lowercased() == "png" &&
                CGImageSourceCreateWithURL(url as CFURL, nil).flatMap { CGImageSourceCreateImageAtIndex($0, 0, nil) }?.bitsPerComponent == 16
        }, "Batch model publishes readable 16-bit PNG output for every mixed target")

        try require(BatchOutputFormat.available(isHDR: false).contains(.tiff) &&
                    !BatchOutputFormat.available(isHDR: true).contains(.tiff),
                    "BatchOutputFormat.available includes .tiff in SDR and excludes .tiff in HDR")

        var hdrSettings = RawSettings.default
        hdrSettings.hdr = HDRSettings()
        let hdrFallbackSource = BatchSourceSnapshot(
            identity: PhotoIdentity(resourceIdentifier: "hdr-raster-source"),
            sourceFile: .externallyManaged(rasterURL),
            displayName: "hdr-batch-source.jpg",
            sourceKind: .raster,
            settings: hdrSettings
        )
        let hdrFallbackModel = BatchExportModel(
            job: BatchExportJob(source: hdrFallbackSource, targets: [rasterTarget], outputFormat: .hdrJPEG),
            journalStore: journal
        )
        hdrFallbackModel.setFormat(.tiff)
        try require(hdrFallbackModel.job.outputFormat == .hdrJPEG,
                    "BatchExportModel.setFormat(.tiff) in HDR mode auto-falls back to .hdrJPEG")

        let hdrRejectedTiffModel = BatchExportModel(
            job: BatchExportJob(source: hdrFallbackSource, targets: [rasterTarget], outputFormat: .tiff),
            journalStore: journal,
            jpegWriter: { _, _, _, _ in
                throw NSError(domain: "BatchPublicationRegression", code: 99,
                              userInfo: [NSLocalizedDescriptionKey: "HDR + TIFF should not reach writer"])
            }
        )
        hdrRejectedTiffModel.start()
        try await waitForCompletion(hdrRejectedTiffModel)
        try require(hdrRejectedTiffModel.validationMessage == L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"),
                    "BatchExportModel rejects HDR + .tiff with explicit localized error")

        let tiffDirectory = root.appendingPathComponent("tiff-output", isDirectory: true)
        try FileManager.default.createDirectory(at: tiffDirectory, withIntermediateDirectories: true)
        let tiffModel = BatchExportModel(
            job: BatchExportJob(source: source, targets: targets, outputFormat: .tiff,
                                outputSharpening: .low, tiffCompression: .lzw, exportColorSpace: .displayP3),
            journalStore: journal,
            jpegWriter: { data, name, _, checkpoint in
                let destination = tiffDirectory.appendingPathComponent(name)
                try data.write(to: destination)
                try checkpoint("file:\(destination.path)")
            })
        tiffModel.start()
        try await waitForCompletion(tiffModel)
        try require(tiffModel.job.status == .completed && tiffModel.job.targets.allSatisfy { $0.status == .succeeded },
                    "Batch model completes mixed raster/RAW 16-bit LZW Display P3 TIFF rendering")
        let tiffOutputs = try FileManager.default.contentsOfDirectory(at: tiffDirectory, includingPropertiesForKeys: nil)
        try require(tiffOutputs.count == targets.count && tiffOutputs.allSatisfy { url in
            guard url.pathExtension.lowercased() == "tif",
                  let src = CGImageSourceCreateWithURL(url as CFURL, nil),
                  CGImageSourceGetType(src) as String? == "public.tiff",
                  let img = CGImageSourceCreateImageAtIndex(src, 0, nil),
                  let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
                  let exif = props[kCGImagePropertyExifDictionary] as? [CFString: Any] else { return false }
            return img.bitsPerComponent == 16 &&
                   img.colorSpace?.name != CGColorSpace.sRGB &&
                   exif[kCGImagePropertyExifColorSpace] as? Int == 65535
        }, "Batch model publishes readable 16-bit Display P3 .tif output for every mixed target")

        let wideJpegDirectory = root.appendingPathComponent("wide-jpeg-output", isDirectory: true)
        try FileManager.default.createDirectory(at: wideJpegDirectory, withIntermediateDirectories: true)
        let wideJpegModel = BatchExportModel(
            job: BatchExportJob(source: source, targets: targets, outputFormat: .jpeg, exportColorSpace: .adobeRGB),
            journalStore: journal,
            jpegWriter: { data, name, _, checkpoint in
                let destination = wideJpegDirectory.appendingPathComponent(name)
                try data.write(to: destination)
                try checkpoint("file:\(destination.path)")
            })
        wideJpegModel.start()
        try await waitForCompletion(wideJpegModel)
        let wideJpegOutputs = try FileManager.default.contentsOfDirectory(at: wideJpegDirectory, includingPropertiesForKeys: nil)
        try require(wideJpegModel.job.status == .completed &&
                    wideJpegOutputs.count == targets.count && wideJpegOutputs.allSatisfy { url in
            guard let src = CGImageSourceCreateWithURL(url as CFURL, nil),
                  let img = CGImageSourceCreateImageAtIndex(src, 0, nil),
                  let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
                  let exif = props[kCGImagePropertyExifDictionary] as? [CFString: Any] else { return false }
            return img.colorSpace?.name == CGColorSpace.adobeRGB1998 &&
                   exif[kCGImagePropertyExifColorSpace] as? Int != 1
        }, "Batch model publishes wide-gamut Adobe RGB JPEG output for every mixed target")

        let job = BatchExportJob(source: source, targets: targets, outputFormat: .renderedDNG)
        let model = BatchExportModel(job: job, journalStore: journal)
        model.start()
        try await waitForCompletion(model)
        try require(model.job.status == .completed && model.job.targets.allSatisfy { $0.status == .succeeded },
                    "Batch model completes mixed raster/RAW rendered DNG rendering")
        let outputs = model.fileExportURLs ?? []
        try require(outputs.count == targets.count && outputs.allSatisfy { FileManager.default.fileExists(atPath: $0.path) },
                    "Batch model publishes every raster/mixed DNG output")
        for output in outputs {
            try require(CGImageSourceCreateWithURL(output as CFURL, nil) != nil,
                        "Batch model DNG output is a readable TIFF container")
            try? FileManager.default.removeItem(at: output)
        }
        if let output = outputs.first { try? FileManager.default.removeItem(at: output.deletingLastPathComponent()) }
    }

    @MainActor static func main() async throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("batch-publication-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        if ProcessInfo.processInfo.environment["RAWLAB_TEST_PHOTO_LIBRARY"] == "1" {
            try await testPhotoLibraryTiffRoundTrip(root: root)
            return
        }
        try require(PHPhotoLibrary.authorizationStatus(for: .readWrite) == .denied,
                    "test process has no Photos access")
        let journal = try BatchJournalStore(directory: root.appendingPathComponent("journal"))
        try await testRasterBatchRender(root: root, journal: journal)
        let source = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "source"),
                                        sourceFile: .externallyManaged(root.appendingPathComponent("source.ARW")), displayName: "source.ARW", settings: .default)
        let output = root.appendingPathComponent("published.dng")
        let bytes = Data("already published DNG".utf8)
        try bytes.write(to: output)
        var job = BatchExportJob(source: source, targets: [BatchTarget(
            identity: PhotoIdentity(resourceIdentifier: "target"), sourceURL: source.sourceFile.withReadAccess({ $0 }),
            displayName: "target.ARW", status: .needsConfirmation, outputFileURL: output)],
            outputFormat: .renderedDNG, status: .interrupted)
        job.globalError = "DNG 已生成，但任务记录未更新，请先核对保存结果。"
        job.targets[0].errorMessage = job.globalError
        let model = BatchExportModel(job: job, journalStore: journal)
        try require(model.job.status == .completed && model.fileExportURLs == [output],
                    "DNG recovery exposes the published file")
        try require(model.validationMessage == nil && model.job.globalError == nil,
                    "verified DNG publication clears its obsolete checkpoint warning")

        await model.reconcilePublication()
        try require(model.validationMessage == nil && model.job.targets[0].status == .succeeded,
                    "DNG reconciliation does not request or require Photos authorization")
        try require(PHPhotoLibrary.authorizationStatus(for: .readWrite) == .denied &&
                    (try? Data(contentsOf: output)) == bytes,
                    "DNG reconciliation preserves permissions and published bytes")
        model.confirmPublication(id: job.targets[0].id, saved: false)
        try require(model.job.targets[0].status == .succeeded,
                    "obsolete manual Photos confirmation cannot reset a completed DNG")

        let manualDNG = BatchExportModel(job: job, journalStore: journal)
        try FileManager.default.removeItem(at: output)
        manualDNG.confirmPublication(id: job.targets[0].id, saved: true)
        try require(manualDNG.job.targets[0].status == .pending && manualDNG.fileExportURLs == nil,
                    "DNG manual confirmation checks files instead of trusting a Photos decision")
        await model.reconcilePublication()
        try require(model.job.status == .interrupted && model.job.targets[0].status == .pending,
                    "DNG reconciliation detects a file removed after opening the task")
        try require(model.fileExportURLs == nil && model.fileExportStatus == .none,
                    "DNG reconciliation removes stale file export actions")
        let saved = try journal.load(id: job.id)
        try require(saved?.targets[0].status == .pending && saved?.targets[0].outputFileURL == nil,
                    "DNG reconciliation persists the checked file state")

        job.outputFormat = .jpeg
        job.targets[0].outputFileURL = nil
        job.targets[0].outputAssetIdentifier = "unreadable-asset"
        job.globalError = nil
        job.targets[0].errorMessage = nil
        let jpegSaved = BatchExportModel(job: job, journalStore: journal)
        try require(jpegSaved.job.targets[0].status == .needsConfirmation,
                    "JPEG still requires manual confirmation without Photos access")
        await jpegSaved.reconcilePublication()
        try require(jpegSaved.validationMessage != nil && jpegSaved.job.targets[0].status == .needsConfirmation,
                    "JPEG reconciliation still reports denied Photos access")
        jpegSaved.confirmPublication(id: job.targets[0].id, saved: true)
        try require(jpegSaved.job.targets[0].status == .succeeded,
                    "JPEG manual saved confirmation remains available")
        let jpegUnsaved = BatchExportModel(job: job, journalStore: journal)
        jpegUnsaved.confirmPublication(id: job.targets[0].id, saved: false)
        try require(jpegUnsaved.job.targets[0].status == .pending &&
                    jpegUnsaved.job.targets[0].outputAssetIdentifier == nil,
                    "JPEG manual unsaved confirmation allows a deliberate retry")
        print("PASS: batch publication model regressions")
    }

    @MainActor static func testPhotoLibraryTiffRoundTrip(root: URL) async throws {
        try require(PHPhotoLibrary.authorizationStatus(for: .readWrite) == .authorized,
                    "Photos probe has authorized readWrite access")
        let rasterURL = root.appendingPathComponent("photos-tiff-source.jpg")
        try writeRasterFixture(to: rasterURL)
        let processor = Sony2FujiProcessor(gpuMode: SONY2FUJI_GPU_OFF)
        let loaded = try processor.loadRasterBuffer(url: rasterURL)
        for (compression, space, label) in [
            (TiffCompression.deflate, ExportColorSpace.sRGB, "photos-deflate-srgb"),
            (TiffCompression.deflate, ExportColorSpace.displayP3, "photos-deflate-p3"),
            (TiffCompression.lzw, ExportColorSpace.adobeRGB, "photos-lzw-adobe"),
            (TiffCompression.lzw, ExportColorSpace.proPhotoRGB, "photos-lzw-prophoto")
        ] {
            let outURL = root.appendingPathComponent("\(label).tif")
            try processor.exportTIFF(
                buffer: loaded.buffer, settings: .default, lutURL: nil,
                sourceURL: rasterURL, outputURL: outURL,
                exportLongEdge: nil, outputSharpening: .off,
                tiffCompression: compression, exportColorSpace: space
            )
            let data = try Data(contentsOf: outURL)
            let target = BatchTarget(identity: PhotoIdentity(resourceIdentifier: label),
                                     sourceURL: rasterURL, displayName: "\(label).tif", sourceKind: .raster)
            var assetID: String?
            try PhotoLibraryBatchWriter.write(data: data, outputName: "\(label).tif", target: target) { identifier in
                assetID = identifier
            }
            guard let assetID,
                  let asset = PHAsset.fetchAssets(withLocalIdentifiers: [assetID], options: nil).firstObject else {
                try require(false, "\(label): PHAsset created in Photos")
                continue
            }
            let resources = PHAssetResource.assetResources(for: asset)
            guard let resource = resources.first(where: { $0.type == .photo }) ?? resources.first else {
                try require(false, "\(label): PHAssetResource exists")
                continue
            }
            let readBack = try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Data, Error>) in
                var buffer = Data()
                let opts = PHAssetResourceRequestOptions()
                opts.isNetworkAccessAllowed = true
                PHAssetResourceManager.default().requestData(for: resource, options: opts, dataReceivedHandler: { chunk in
                    buffer.append(chunk)
                }, completionHandler: { error in
                    if let error { continuation.resume(throwing: error) }
                    else { continuation.resume(returning: buffer) }
                })
            }
            let src = CGImageSourceCreateWithData(readBack as CFData, nil)
            let uti = src.flatMap { CGImageSourceGetType($0) as String? }
            let img = src.flatMap { CGImageSourceCreateImageAtIndex($0, 0, nil) }
            try require(uti == "public.tiff" && img?.bitsPerComponent == 16 && readBack.count == data.count,
                        "\(label): Photos retains exact 16-bit TIFF bytes (uti=\(uti ?? "nil"), bpc=\(img?.bitsPerComponent ?? -1), bytes=\(readBack.count)/\(data.count), cs=\(img?.colorSpace?.name as String? ?? "nil"))")
        }
    }
}
