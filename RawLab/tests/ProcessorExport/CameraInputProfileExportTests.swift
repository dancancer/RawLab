import Foundation
import RawLabKit
import RawLabNative

extension ProcessorExportTests {
    static func checkCameraInputProfileExport(root: URL, output: URL) throws {
        func makeSyntheticDcp(cameraModel: String, profileName: String, cm1: [Double]) -> Data {
            var cm1Bytes = Data()
            for v in cm1 {
                var num = Int32(v * 10000.0).littleEndian
                var den = Int32(10000).littleEndian
                withUnsafeBytes(of: &num) { cm1Bytes.append(contentsOf: $0) }
                withUnsafeBytes(of: &den) { cm1Bytes.append(contentsOf: $0) }
            }
            var camBytes = Data(cameraModel.utf8); camBytes.append(0)
            var nameBytes = Data(profileName.utf8); nameBytes.append(0)
            var illumBytes = Data()
            var d65 = UInt16(21).littleEndian
            withUnsafeBytes(of: &d65) { illumBytes.append(contentsOf: $0) }
            let entries: [(UInt16, UInt16, UInt32, Data)] = [
                (50708, 2, UInt32(camBytes.count), camBytes),
                (50721, 10, 9, cm1Bytes),
                (50778, 3, 1, illumBytes),
                (50936, 2, UInt32(nameBytes.count), nameBytes),
            ].sorted { $0.0 < $1.0 }
            let headerSize: UInt32 = 8
            let ifdSize = UInt32(2 + entries.count * 12 + 4)
            let dataOffset = headerSize + ifdSize
            var ifd = Data()
            var count16 = UInt16(entries.count).littleEndian
            withUnsafeBytes(of: &count16) { ifd.append(contentsOf: $0) }
            var extra = Data()
            for (tag, typ, cnt, raw) in entries {
                var t = tag.littleEndian, ty = typ.littleEndian, c = cnt.littleEndian
                withUnsafeBytes(of: &t) { ifd.append(contentsOf: $0) }
                withUnsafeBytes(of: &ty) { ifd.append(contentsOf: $0) }
                withUnsafeBytes(of: &c) { ifd.append(contentsOf: $0) }
                if raw.count <= 4 {
                    ifd.append(raw)
                    if raw.count < 4 { ifd.append(Data(repeating: 0, count: 4 - raw.count)) }
                } else {
                    var off = (dataOffset + UInt32(extra.count)).littleEndian
                    withUnsafeBytes(of: &off) { ifd.append(contentsOf: $0) }
                    extra.append(raw)
                    if extra.count % 2 != 0 { extra.append(0) }
                }
            }
            var nextIfd = UInt32(0).littleEndian
            withUnsafeBytes(of: &nextIfd) { ifd.append(contentsOf: $0) }
            var out = Data([0x49, 0x49])
            var magic = UInt16(0x4352).littleEndian
            var off = headerSize.littleEndian
            withUnsafeBytes(of: &magic) { out.append(contentsOf: $0) }
            withUnsafeBytes(of: &off) { out.append(contentsOf: $0) }
            out.append(ifd)
            out.append(extra)
            return out
        }

        let bayerDng = root.appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
        check(FileManager.default.isReadableFile(atPath: bayerDng.path),
              "bayer-demosaic.dng fixture exists for iOS WP4 test")

        let embedded = try CameraInputProfileBridge.listDngEmbeddedProfiles(dngURL: bayerDng)
        check(!embedded.isEmpty, "iOS listDngEmbeddedProfiles returns >= 1 profile for Bayer DNG")
        let camModel = embedded[0].uniqueCameraModel
        check(camModel == "RawLab synthetic Bayer",
              "iOS expected RawLab synthetic Bayer camera model, got \(camModel)")

        let tmpDir = output.appendingPathComponent("wp4-ios-dcp-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tmpDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tmpDir) }
        let storeDir = tmpDir.appendingPathComponent("store", isDirectory: true)

        let dcpSource = tmpDir.appendingPathComponent("matching.dcp")
        try makeSyntheticDcp(cameraModel: camModel, profileName: "iOS Test Profile",
                             cm1: [1.35, -0.15, -0.05, -0.10, 1.10, -0.05, -0.05, -0.10, 1.30]).write(to: dcpSource)
        let installed = try CameraInputProfileStore.install(from: dcpSource, matchingRawURL: bayerDng, in: storeDir)
        check(installed.info.matchesRaw && installed.settings.isValid,
              "iOS matching DCP installs cleanly and produces valid settings")
        let listed = CameraInputProfileStore.listImportedProfiles(matchingCameraModel: camModel, in: storeDir)
        check(listed.contains { $0.sha256 == installed.settings.sha256 },
              "iOS listImportedProfiles returns installed DCP")

        // Mismatched camera model is rejected
        let wrongDcp = tmpDir.appendingPathComponent("wrong.dcp")
        try makeSyntheticDcp(cameraModel: "Other Camera Model", profileName: "Wrong",
                             cm1: [1, 0, 0, 0, 1, 0, 0, 0, 1]).write(to: wrongDcp)
        var mismatchRejected = false
        do {
            _ = try CameraInputProfileStore.install(from: wrongDcp, matchingRawURL: bayerDng, in: storeDir)
        } catch let err as CameraInputProfileStoreError {
            mismatchRejected = (err == .incompatible(.cameraModelMismatch))
        }
        check(mismatchRejected, "iOS mismatched camera model DCP rejected with cameraModelMismatch")

        // Active DCP alters rendered pixels vs embedded matrix
        let processor = Sony2FujiProcessor(gpuMode: SONY2FUJI_GPU_OFF, inputProfileDirectory: storeDir)
        var baseSettings = RawSettings.default
        baseSettings.processing = .v4
        let baseResult = try processor.processRaw(url: bayerDng, settings: baseSettings, previewLongEdge: 64, lutURL: nil)
        var dcpSettings = baseSettings
        dcpSettings.inputProfile = installed.settings
        let dcpResult = try processor.processRaw(url: bayerDng, settings: dcpSettings, previewLongEdge: 64, lutURL: nil)
        check(baseResult.buffer.data != dcpResult.buffer.data,
              "iOS active non-identity DCP alters rendered pixels vs embedded matrix")

        // Overwrite protection rejects exportPNG & exportDNG targeting the managed DCP file
        let storedURL = try CameraInputProfileStore.verifiedURL(for: installed.settings, in: storeDir)
        var pngOverwriteRejected = false
        do {
            try processor.exportPNG(url: bayerDng, settings: dcpSettings, lutURL: nil, outputURL: storedURL, exportLongEdge: 64)
        } catch let err as Sony2FujiProcessor.ProcessorError {
            if case .nativeFailure(let status, _) = err, status == SONY2FUJI_STATUS_INVALID_ARGUMENT {
                pngOverwriteRejected = true
            }
        }
        check(pngOverwriteRejected, "iOS exportPNG rejects overwriting managed DCP asset")

        var dngOverwriteRejected = false
        do {
            try processor.exportDNG(url: bayerDng, settings: dcpSettings, lutURL: nil, outputURL: storedURL, exportLongEdge: 64)
        } catch let err as Sony2FujiProcessor.ProcessorError {
            if case .nativeFailure(let status, _) = err, status == SONY2FUJI_STATUS_INVALID_ARGUMENT {
                dngOverwriteRejected = true
            }
        }
        check(dngOverwriteRejected, "iOS exportDNG rejects overwriting managed DCP asset")

        // Tampered DCP is rejected with hashMismatch on export, degrades cleanly on preview
        try Data("tampered-dcp-bytes".utf8).write(to: storedURL, options: .atomic)
        let degradedOnTamper = try processor.processRaw(url: bayerDng, settings: dcpSettings, previewLongEdge: 64, lutURL: nil)
        check(degradedOnTamper.buffer.data == baseResult.buffer.data,
              "iOS tampered DCP degrades cleanly to embedded matrix in preview")
        var tamperExportRejected = false
        do {
            _ = try processor.processRaw(url: bayerDng, settings: dcpSettings, previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        } catch {
            tamperExportRejected = true
        }
        check(tamperExportRejected, "iOS tampered DCP hard-fails full RAW export")

        // Missing DCP degrades cleanly in preview, hard-fails full export, exportPNG, exportDNG
        var missingSettings = RawSettings.default
        missingSettings.processing = .v4
        missingSettings.inputProfile = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: String(repeating: "c", count: 64),
            profileName: "Missing Profile"
        )
        let degradedPreview = try processor.processRaw(url: bayerDng, settings: missingSettings, previewLongEdge: 64, lutURL: nil)
        check(degradedPreview.buffer.data == baseResult.buffer.data,
              "iOS missing DCP degrades cleanly to embedded matrix in preview")

        var missingProcessRejected = false
        do {
            _ = try processor.processRaw(url: bayerDng, settings: missingSettings, previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        } catch {
            missingProcessRejected = true
        }
        check(missingProcessRejected, "iOS missing DCP hard-fails processRaw full export")

        let outPng = tmpDir.appendingPathComponent("should_not_exist.png")
        var missingPngRejected = false
        do {
            try processor.exportPNG(url: bayerDng, settings: missingSettings, lutURL: nil, outputURL: outPng, exportLongEdge: 64)
        } catch {
            missingPngRejected = true
        }
        check(missingPngRejected && !FileManager.default.fileExists(atPath: outPng.path),
              "iOS missing DCP hard-fails exportPNG without creating output")

        let outDng = tmpDir.appendingPathComponent("should_not_exist.dng")
        var missingDngRejected = false
        do {
            try processor.exportDNG(url: bayerDng, settings: missingSettings, lutURL: nil, outputURL: outDng, exportLongEdge: 64)
        } catch {
            missingDngRejected = true
        }
        check(missingDngRejected && !FileManager.default.fileExists(atPath: outDng.path),
              "iOS missing DCP hard-fails exportDNG without creating output")
        print("PASS: iOS WP4 CameraInputProfileBridge, CameraInputProfileStore, overwrite protection, and preview/export fallback")
    }
}
