import CryptoKit
import Foundation
import RawLabKit
import RawLabNativeTypes
import UniformTypeIdentifiers

@_silgen_name("compress2")
private func zlib_compress2(
    _ dest: UnsafeMutablePointer<UInt8>,
    _ destLen: UnsafeMutablePointer<UInt>,
    _ source: UnsafePointer<UInt8>,
    _ sourceLen: UInt,
    _ level: Int32
) -> Int32

private enum XmpTestError: Error {
    case message(String)
}

@main
struct XmpImportTests {
    private static var failures = 0

    static func check(_ condition: Bool, _ message: String) {
        print("\(condition ? "PASS" : "FAIL") \(message)")
        if !condition { failures += 1 }
    }

    static func awaitResult<T>(_ start: (@escaping (T) -> Void) -> Void) throws -> T {
        let semaphore = DispatchSemaphore(value: 0)
        var result: T?
        start {
            result = $0
            semaphore.signal()
        }
        guard semaphore.wait(timeout: .now() + 30) == .success, let result else {
            throw XmpTestError.message("async look import operation timed out")
        }
        return result
    }

    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    // MARK: - Synthetic XMP & BigTable Builders

    static func encodeAdobeZ85(_ bytes: [UInt8]) -> String {
        let alphabet = Array("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-:+=^!/*?`'|()[]{}@%$#")
        var out = ""
        out.reserveCapacity(((bytes.count + 3) / 4) * 5)
        var i = 0
        while i + 4 <= bytes.count {
            var v = UInt32(bytes[i])
                | (UInt32(bytes[i + 1]) << 8)
                | (UInt32(bytes[i + 2]) << 16)
                | (UInt32(bytes[i + 3]) << 24)
            for _ in 0..<5 {
                out.append(alphabet[Int(v % 85)])
                v /= 85
            }
            i += 4
        }
        let rem = bytes.count - i
        if rem > 0 {
            var v: UInt32 = 0
            for k in 0..<rem {
                v |= UInt32(bytes[i + k]) << (k * 8)
            }
            for _ in 0..<(rem + 1) {
                out.append(alphabet[Int(v % 85)])
                v /= 85
            }
        }
        return out
    }

    static func compressBigTable(_ raw: [UInt8]) -> String {
        let bound = raw.count + raw.count / 100 + 64
        var compressed = [UInt8](repeating: 0, count: 4 + bound)
        let rawLen = UInt32(raw.count)
        compressed[0] = UInt8(rawLen & 0xFF)
        compressed[1] = UInt8((rawLen >> 8) & 0xFF)
        compressed[2] = UInt8((rawLen >> 16) & 0xFF)
        compressed[3] = UInt8((rawLen >> 24) & 0xFF)
        var destLen = UInt(bound)
        let rc = compressed.withUnsafeMutableBufferPointer { dst in
            raw.withUnsafeBufferPointer { src in
                zlib_compress2(dst.baseAddress!.advanced(by: 4), &destLen, src.baseAddress!, UInt(raw.count), 1)
            }
        }
        precondition(rc == 0, "zlib compress2 failed")
        compressed.removeSubrange((4 + Int(destLen))..<compressed.count)
        return encodeAdobeZ85(compressed)
    }

    static func pushU16(_ buf: inout [UInt8], _ v: UInt16) {
        buf.append(UInt8(v & 0xFF))
        buf.append(UInt8((v >> 8) & 0xFF))
    }

    static func pushU32(_ buf: inout [UInt8], _ v: UInt32) {
        buf.append(UInt8(v & 0xFF))
        buf.append(UInt8((v >> 8) & 0xFF))
        buf.append(UInt8((v >> 16) & 0xFF))
        buf.append(UInt8((v >> 24) & 0xFF))
    }

    static func pushF32(_ buf: inout [UInt8], _ v: Float) {
        pushU32(&buf, v.bitPattern)
    }

    static func pushF64(_ buf: inout [UInt8], _ v: Double) {
        let bits = v.bitPattern
        for shift in stride(from: 0, to: 64, by: 8) {
            buf.append(UInt8((bits >> shift) & 0xFF))
        }
    }

    static func buildRgbTable(divisions: UInt32 = 2, rBias: Float = 0.05, gBias: Float = 0.0, bBias: Float = -0.05) -> [UInt8] {
        var raw = [UInt8]()
        pushU32(&raw, 1) // btt_RGBTable
        pushU32(&raw, 1) // version 1
        pushU32(&raw, 3) // 3D
        pushU32(&raw, divisions)
        var nop = [UInt16](repeating: 0, count: Int(divisions))
        for i in 0..<Int(divisions) {
            nop[i] = UInt16(truncatingIfNeeded: (UInt64(i) * 0xFFFF + UInt64(divisions >> 1)) / UInt64(divisions - 1))
        }
        func quantize(_ v: Float) -> UInt16 {
            let c = min(1.0, max(0.0, v))
            return UInt16((c * 65535.0).rounded())
        }
        for ri in 0..<Int(divisions) {
            let rIn = Float(ri) / Float(divisions - 1)
            for gi in 0..<Int(divisions) {
                let gIn = Float(gi) / Float(divisions - 1)
                for bi in 0..<Int(divisions) {
                    let bIn = Float(bi) / Float(divisions - 1)
                    pushU16(&raw, quantize(rIn + rBias) &- nop[ri])
                    pushU16(&raw, quantize(gIn + gBias) &- nop[gi])
                    pushU16(&raw, quantize(bIn + bBias) &- nop[bi])
                }
            }
        }
        pushU32(&raw, 0) // primaries_sRGB
        pushU32(&raw, 1) // gamma_sRGB
        pushU32(&raw, 0) // gamut_Clip
        pushF64(&raw, 0.0)
        pushF64(&raw, 2.0)
        pushU32(&raw, 0)
        return raw
    }

    static func buildLookTable(hueShift: Float = 8.0, satScale: Float = 1.15, valScale: Float = 0.95) -> [UInt8] {
        var raw = [UInt8]()
        pushU32(&raw, 0) // btt_LookTable
        pushU32(&raw, 2) // version 2
        pushU32(&raw, 6)
        pushU32(&raw, 4)
        pushU32(&raw, 2)
        for _ in 0..<(6 * 4 * 2) {
            pushF32(&raw, hueShift)
            pushF32(&raw, satScale)
            pushF32(&raw, valScale)
        }
        pushU32(&raw, 1) // encoding_sRGB
        pushF64(&raw, 0.0)
        pushF64(&raw, 2.0)
        pushU32(&raw, 0)
        return raw
    }

    static func main() throws {
        RawLabCoreBackends.presetStore = CorePresetStoreFactoryImpl()
        RawLabCoreBackends.xmpImport = CoreXmpImportBackendImpl()
        UserDefaults.standard.setVolatileDomain(
            [L10n.preferenceKey: "zh-Hans"],
            forName: UserDefaults.argumentDomain
        )

        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("rawlab-xmp-ios-\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }

        let xmpSourceDir = root.appendingPathComponent("xmp-sources", isDirectory: true)
        let lookDir = root.appendingPathComponent("looks", isDirectory: true)
        let presetDir = root.appendingPathComponent("Presets", isDirectory: true)
        let photoDir = root.appendingPathComponent("photos", isDirectory: true)
        try fm.createDirectory(at: xmpSourceDir, withIntermediateDirectories: true)
        try fm.createDirectory(at: photoDir, withIntermediateDirectories: true)

        // 1. Build deterministic synthetic XMP fixtures
        let parametricMixed = xmpSourceDir.appendingPathComponent("WarmFilm.xmp")
        let parametricMixedXML = """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            xmlns:dc="http://purl.org/dc/elements/1.1/"
            crs:PresetType="Normal"
            crs:ProcessVersion="15.4"
            crs:Name="暖调胶片预设"
            crs:Exposure2012="+0.45"
            crs:Contrast2012="+15"
            crs:Highlights2012="-80"
            crs:Shadows2012="+30"
            crs:Whites2012="+12"
            crs:Blacks2012="-10"
            crs:Clarity2012="+18"
            crs:Dehaze="+8"
            crs:Vibrance="+20"
            crs:Saturation="-10"
            crs:WhiteBalance="Custom"
            crs:Temperature="6200"
            crs:Tint="-15"
            crs:HueAdjustmentRed="+10"
            crs:ColorGradeShadowHue="215"
            crs:ColorGradeShadowSat="25"
            crs:CameraProfile="Adobe Standard"
            crs:PointColors="opaque"
            crs:LuminanceSmoothing="25"
            crs:UnknownCustomTag="42">
           <crs:ToneCurvePV2012>
            <rdf:Seq>
             <rdf:li>0, 0</rdf:li>
             <rdf:li>64, 58</rdf:li>
             <rdf:li>192, 205</rdf:li>
             <rdf:li>255, 255</rdf:li>
            </rdf:Seq>
           </crs:ToneCurvePV2012>
           <crs:MaskGroupBasedCorrections><rdf:Seq/></crs:MaskGroupBasedCorrections>
           <dc:rights><rdf:Alt><rdf:li xml:lang="x-default">RawLab QA</rdf:li></rdf:Alt></dc:rights>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """
        try parametricMixedXML.write(to: parametricMixed, atomically: true, encoding: .utf8)

        let positiveHighlights = xmpSourceDir.appendingPathComponent("PositiveHighlights.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:ProcessVersion="15.4"
            crs:Name="高光压低测试"
            crs:Highlights2012="+60"/>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: positiveHighlights, atomically: true, encoding: .utf8)

        let dcTitlePreset = xmpSourceDir.appendingPathComponent("IgnoredStem.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            xmlns:dc="http://purl.org/dc/elements/1.1/"
            crs:ProcessVersion="15.4"
            crs:Exposure2012="-0.25">
           <dc:title><rdf:Alt><rdf:li xml:lang="x-default">DC Title 预设</rdf:li></rdf:Alt></dc:title>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: dcTitlePreset, atomically: true, encoding: .utf8)

        let stemOnlyPreset = xmpSourceDir.appendingPathComponent("FilenameStemLook.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:ProcessVersion="15.4"
            crs:Exposure2012="+0.25"/>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: stemOnlyPreset, atomically: true, encoding: .utf8)

        let emptyNoOp = xmpSourceDir.appendingPathComponent("EmptyNoOp.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:ProcessVersion="15.4"/>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: emptyNoOp, atomically: true, encoding: .utf8)

        let xxeFile = xmpSourceDir.appendingPathComponent("BadXXE.xmp")
        try """
        <!DOCTYPE foo [<!ENTITY xxe SYSTEM "file:///etc/passwd">]>
        <x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description/></rdf:RDF></x:xmpmeta>
        """.write(to: xxeFile, atomically: true, encoding: .utf8)

        let rgbHash = "A1B2C3D4E5F60718293A4B5C6D7E8F90"
        let rgbEncoded = compressBigTable(buildRgbTable())
        let enhancedRgb = xmpSourceDir.appendingPathComponent("KodakEktar.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:PresetType="Look"
            crs:Name="Kodak Ektar XMP"
            crs:Table_\(rgbHash)="\(rgbEncoded)">
           <crs:Look>
            <rdf:Description
              crs:Name="Kodak Ektar XMP"
              crs:SupportsAmount="True"
              crs:Amount="1.0"
              crs:RGBTable="\(rgbHash)">
             <crs:Parameters>
              <rdf:Description crs:ProcessVersion="15.4" crs:Exposure2012="+0.30"/>
             </crs:Parameters>
            </rdf:Description>
           </crs:Look>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: enhancedRgb, atomically: true, encoding: .utf8)

        let lookHash = "00112233445566778899AABBCCDDEEFF"
        let lookEncoded = compressBigTable(buildLookTable())
        let enhancedLookDc = xmpSourceDir.appendingPathComponent("FallbackStemLook.xmp")
        try """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            xmlns:dc="http://purl.org/dc/elements/1.1/"
            crs:PresetType="Look"
            crs:Table_\(lookHash)="\(lookEncoded)">
           <dc:title><rdf:Alt><rdf:li xml:lang="x-default">Fuji Chrome DC</rdf:li></rdf:Alt></dc:title>
           <crs:Look>
            <rdf:Description
              crs:SupportsAmount="True"
              crs:Amount="1.0"
              crs:LookTable="\(lookHash)"/>
           </crs:Look>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """.write(to: enhancedLookDc, atomically: true, encoding: .utf8)

        let photoURL = photoDir.appendingPathComponent("sample.dng")
        try Data("synthetic-photo-bytes".utf8).write(to: photoURL)

        let sourceFilesBefore = try fm.contentsOfDirectory(atPath: xmpSourceDir.path).sorted()
        let sourceHashesBefore = Dictionary(uniqueKeysWithValues: try sourceFilesBefore.map {
            ($0, sha256(try Data(contentsOf: xmpSourceDir.appendingPathComponent($0))))
        })
        let photoFilesBefore = try fm.contentsOfDirectory(atPath: photoDir.path).sorted()
        let photoHashBefore = sha256(try Data(contentsOf: photoURL))

        // 2. Supported look UTType check
        let xmpType = UTType(filenameExtension: "xmp") ?? .xml
        check(PhotoImportFile.supportedLookContentTypes.contains(xmpType),
              "iOS supportedLookContentTypes includes .xmp alongside .cube/.vlt/.rlook/.dcp")

        // 3. XXE DTD rejection & Native XMP inspection checks
        do {
            _ = try XmpImportNative.inspect(fileAt: xxeFile)
            check(false, "XXE DTD input must be rejected")
        } catch let err as XmpImportError {
            if case .securityLimit(let code, _) = err {
                check(code == "xml_doctype_rejected", "XXE DTD rejected with xml_doctype_rejected")
            } else {
                check(false, "Expected securityLimit for XXE, got \(err)")
            }
        }

        let mixedInspection = try XmpImportNative.inspect(fileAt: parametricMixed)
        check(mixedInspection.report.kind == .parametricPreset, "mixed XMP detected as parametricPreset")
        check(mixedInspection.displayName == "暖调胶片预设", "crs:Name wins for parametric preset")
        check(mixedInspection.report.hasRawOnlyWhiteBalance, "Custom Temperature/Tint marks RAW-only WB")
        check(mixedInspection.report.warningItems.contains { $0.code == "raw_only_white_balance" } &&
              mixedInspection.report.localizedWarnings.contains(where: { $0.contains("RAW") }),
              "RAW-only white balance emits structured localized warning")
        check(mixedInspection.report.presetPayload?[.highlights] == .number(0.8),
              "Highlights2012=-80 maps to inverted protocol +0.8")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_adobe_camera_profile" && !$0.localizedReason.isEmpty },
              "CameraProfile skipped with localized reason")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_local_or_ai_mask" },
              "MaskGroupBasedCorrections skipped")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_point_color_encoding" },
              "PointColors skipped")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_geometry_or_denoise" },
              "LuminanceSmoothing skipped")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_xmp_tag" },
              "Unknown crs:* tag skipped instead of silently dropped")

        let posInspection = try XmpImportNative.inspect(fileAt: positiveHighlights)
        check(posInspection.report.presetPayload?[.highlights] == .number(-0.6),
              "Highlights2012=+60 maps to inverted protocol -0.6")
        let posSummary = AdjustmentTransferSummary(payload: posInspection.report.presetPayload!)
        check(posSummary.valueText(for: .highlights, lookName: { _, _ in nil }) == "+60%",
              "AdjustmentTransferSummary formats inverted highlights back to +60%")

        let dcInspection = try XmpImportNative.inspect(fileAt: dcTitlePreset)
        check(dcInspection.report.dcTitle == "DC Title 预设" && dcInspection.displayName == "DC Title 预设",
              "dc:title fallback comes from core report when crs:Name absent")

        let stemInspection = try XmpImportNative.inspect(fileAt: stemOnlyPreset)
        check(stemInspection.displayName == "FilenameStemLook", "filename stem fallback resolves when crs:Name and dc:title absent")

        let emptyInspection = try XmpImportNative.inspect(fileAt: emptyNoOp)
        check(emptyInspection.report.presetPayload == nil, "zero-mappable XMP yields nil presetPayload")

        // 4. Parametric preset SQLite presets.db persistence + duplicate overwrite
        let presetStore = AdjustmentPresetStore(directory: presetDir)
        let payload = mixedInspection.report.presetPayload!
        let savedPreset = try presetStore.create(name: mixedInspection.displayName, payload: payload)
        check(fm.fileExists(atPath: presetDir.appendingPathComponent("presets.db").path),
              "AdjustmentPresetStore persists imported XMP preset to SQLite presets.db")
        check(savedPreset.name == "暖调胶片预设" && savedPreset.payload.source.identifier == "preset:\(savedPreset.id)",
              "XMP preset detaches identifier to preset:<id>")
        do {
            _ = try presetStore.create(name: "暖调胶片预设", payload: payload)
            check(false, "Duplicate preset name must throw duplicateName")
        } catch AdjustmentPresetError.duplicateName(let existing) {
            check(existing?.id == savedPreset.id, "Duplicate name exposes existing preset for overwrite")
            let updatedPayload = posInspection.report.presetPayload!
            let updated = try presetStore.overwrite(existing!, payload: updatedPayload)
            check(updated.id == savedPreset.id && updated.payload[.highlights] == .number(-0.6),
                  "Duplicate overwrite updates SQLite preset cleanly")
        }
        let reloadedStore = AdjustmentPresetStore(directory: presetDir)
        let reloadedPresets = try reloadedStore.list()
        check(reloadedPresets.count == 1 && reloadedPresets[0].id == savedPreset.id && reloadedPresets[0].payload[.highlights] == .number(-0.6),
              "Imported XMP preset survives AdjustmentPresetStore restart (presets.db)")

        // 5. Enhanced Profile .cube conversion + approximate-base persistence + guard preservation
        let lookLib = try LookLibrary(directory: lookDir)
        let compatConversion = try XmpImportNative.convertEnhancedProfile(fileAt: enhancedRgb)
        check(compatConversion.report.kind == .enhancedProfile, "RGBTable XMP converts as enhancedProfile")
        check(compatConversion.report.cubeContractState == 8, "Converted .cube reports SONY2FUJI_LUT_APPROXIMATE_BASE (8)")
        check(compatConversion.report.warningItems.contains { $0.code == "enhanced_profile_companion_parameters" } &&
              compatConversion.report.localizedWarnings.count >= 1,
              "Companion crs:Parameters emits structured localized warning")

        let unconfirmedCube = root.appendingPathComponent("unconfirmed-compat.cube")
        try compatConversion.cubeData.write(to: unconfirmedCube)
        do {
            _ = try lookLib.importLook(from: unconfirmedCube)
            check(false, "unconfirmed .cube carrying #RawLabCompatibility: must remain rejected")
        } catch let err as LookLibraryError {
            check(err == .missingReference, ".cube #RawLabCompatibility: guard preserved (missingReference)")
        }

        do {
            _ = try lookLib.importEnhancedProfileXmp(from: enhancedRgb, conversion: compatConversion, confirmed: false)
            check(false, "unconfirmed XMP Enhanced Profile must reject")
        } catch let err as LookLibraryError {
            check(err == .missingReference, "unconfirmed XMP Enhanced Profile rejected with missingReference")
        }

        let installedRgb = try lookLib.importEnhancedProfileXmp(from: enhancedRgb, conversion: compatConversion, confirmed: true)
        check(installedRgb.name == "Kodak Ektar XMP", "Enhanced Profile preserves crs:Name")
        check(installedRgb.colorState == "approximate-base", "Enhanced Profile persists colorState=approximate-base")
        check(installedRgb.isCompatibility && installedRgb.appearanceUnverified,
              "UserLook flags approximate-base as unverified compatibility")
        check(installedRgb.colorNotice == L10n.text("近似基础 · 未验证"),
              "UserLook colorNotice displays 近似基础 · 未验证")

        do {
            _ = try lookLib.importLook(from: lookLib.url(for: installedRgb))
            check(false, "re-importing managed XMP .cube without compatibility must reject")
        } catch let err as LookLibraryError {
            check(err == .missingReference, "managed XMP .cube re-import guard preserved")
        }

        let installedDcLook = try lookLib.importEnhancedProfileXmp(from: enhancedLookDc, confirmed: true)
        check(installedDcLook.name == "Fuji Chrome DC" && installedDcLook.colorState == "approximate-base",
              "LookTable Enhanced Profile uses dc:title fallback and approximate-base state")

        let reloadedLib = try LookLibrary(directory: lookDir)
        check(reloadedLib.looks.count == 2 && reloadedLib.looks.allSatisfy { $0.colorState == "approximate-base" },
              "approximate-base Enhanced Profiles survive LookLibrary restart")

        // 6. iOS LookImportCoordinator: confirmation, cancel, parametric routing, and error mapping
        let coordinator = LookImportCoordinator(directory: lookDir, delivery: { $0() })

        var sawEnhancedPrompt = false
        let cancelledLookBatch = try awaitResult { completion in
            coordinator.importLooks(
                from: [enhancedRgb],
                xmpLookPrompt: { _, conversion, reply in
                    sawEnhancedPrompt = conversion.displayName == "Kodak Ektar XMP"
                    reply(false)
                },
                completion: completion
            )
        }
        check(sawEnhancedPrompt && cancelledLookBatch.imported.isEmpty && cancelledLookBatch.failures.isEmpty,
              "Cancelling iOS Enhanced Profile confirmation leaves LookLibrary untouched without error")

        let confirmedLookBatch = try awaitResult { completion in
            coordinator.importLooks(
                from: [enhancedRgb],
                xmpLookPrompt: { _, _, reply in reply(true) },
                completion: completion
            )
        }
        check(confirmedLookBatch.imported.count == 1 && confirmedLookBatch.failures.isEmpty,
              "Confirming iOS Enhanced Profile imports managed .cube look")
        check(confirmedLookBatch.imported.first?.record.colorState == "approximate-base" &&
              confirmedLookBatch.imported.first?.record.colorNotice == L10n.text("近似基础 · 未验证"),
              "LookImportCoordinator preserves approximate-base and 近似基础 · 未验证 badge")

        let unpromptedEnhanced = try awaitResult { completion in
            coordinator.importLooks(from: [enhancedRgb], completion: completion)
        }
        check(unpromptedEnhanced.imported.isEmpty &&
              unpromptedEnhanced.failures.first?.reason == .missingReference,
              "Enhanced Profile without confirmation prompt fails closed with missingReference")

        let cancelledRouteBatch = try awaitResult { completion in
            coordinator.importLooks(
                from: [parametricMixed],
                xmpParametricRoutePrompt: { _, _, reply in reply(false) },
                completion: completion
            )
        }
        check(cancelledRouteBatch.imported.isEmpty &&
              cancelledRouteBatch.failures.isEmpty &&
              cancelledRouteBatch.routedPresetDrafts.isEmpty,
              "Cancelling parametric routing leaves LookLibrary and routed drafts empty")

        var sawRoutePrompt = false
        let routedBatch = try awaitResult { completion in
            coordinator.importLooks(
                from: [parametricMixed],
                xmpParametricRoutePrompt: { _, inspection, reply in
                    sawRoutePrompt = inspection.report.kind == .parametricPreset
                    reply(true)
                },
                completion: completion
            )
        }
        check(sawRoutePrompt &&
              routedBatch.imported.isEmpty &&
              routedBatch.failures.isEmpty &&
              routedBatch.routedPresetDrafts.count == 1 &&
              routedBatch.routedPresetDrafts[0].inspection.displayName == "暖调胶片预设",
              "Parametric XMP in iOS LookImportCoordinator routes cleanly to My Presets draft")

        let routedPreset = try reloadedStore.create(
            name: "\(routedBatch.routedPresetDrafts[0].inspection.displayName) - 路由",
            payload: routedBatch.routedPresetDrafts[0].inspection.report.presetPayload!
        )
        check((try AdjustmentPresetStore(directory: presetDir).list()).contains { $0.id == routedPreset.id },
              "Routed parametric draft saves into SQLite presets.db")

        // LookImportCoordinator error mapping checks
        let unroutedParametric = try awaitResult { completion in
            coordinator.importLooks(from: [parametricMixed], completion: completion)
        }
        check(unroutedParametric.failures.first?.reason == .xmp(.notEnhancedProfile) &&
              unroutedParametric.failures.first?.reason.localizedDescription == XmpImportError.notEnhancedProfile.localizedDescription,
              "LookImportCoordinator maps unrouted parametric XMP to .xmp(.notEnhancedProfile)")

        let zeroMappableBatch = try awaitResult { completion in
            coordinator.importLooks(from: [emptyNoOp], completion: completion)
        }
        check(zeroMappableBatch.failures.first?.reason == .xmp(.nothingMappable) &&
              zeroMappableBatch.failures.first?.reason.localizedDescription == XmpImportError.nothingMappable.localizedDescription,
              "LookImportCoordinator maps zero-mappable XMP to .xmp(.nothingMappable)")

        let xxeBatch = try awaitResult { completion in
            coordinator.importLooks(from: [xxeFile], completion: completion)
        }
        let xxeMappedCorrectly: Bool
        if case .xmp(.securityLimit(let code, _)) = xxeBatch.failures.first?.reason {
            xxeMappedCorrectly = (code == "xml_doctype_rejected")
        } else {
            xxeMappedCorrectly = false
        }
        check(xxeMappedCorrectly,
              "LookImportCoordinator maps XXE DTD error to .xmp(.securityLimit)")

        let mixedBatch = try awaitResult { completion in
            coordinator.importLooks(
                from: [enhancedLookDc, parametricMixed, emptyNoOp, xxeFile],
                xmpLookPrompt: { _, _, reply in reply(true) },
                xmpParametricRoutePrompt: { _, _, reply in reply(true) },
                completion: completion
            )
        }
        check(mixedBatch.imported.count == 1 &&
              mixedBatch.routedPresetDrafts.count == 1 &&
              mixedBatch.failures.count == 2,
              "Mixed XMP batch imports Enhanced Profile, routes parametric preset, and reports 2 typed failures")

        let loadedSnapshot = try awaitResult { coordinator.load(completion: $0) }
        guard case .success(let snapshot) = loadedSnapshot else {
            throw XmpTestError.message("LookImportCoordinator load failed")
        }
        check(snapshot.looks.count == 4 && snapshot.looks.allSatisfy { $0.record.colorState == "approximate-base" },
              "LookImportCoordinator snapshot preserves all imported approximate-base looks")

        // 7. Zero-sidecar & source file immutability assertions
        let sourceFilesAfter = try fm.contentsOfDirectory(atPath: xmpSourceDir.path).sorted()
        check(sourceFilesAfter == sourceFilesBefore, "Zero new files written in source XMP directory")
        for file in sourceFilesAfter {
            let hashAfter = sha256(try Data(contentsOf: xmpSourceDir.appendingPathComponent(file)))
            check(hashAfter == sourceHashesBefore[file], "Source XMP \(file) bytes untouched")
        }
        let photoFilesAfter = try fm.contentsOfDirectory(atPath: photoDir.path).sorted()
        let photoHashAfter = sha256(try Data(contentsOf: photoURL))
        check(photoFilesAfter == photoFilesBefore && photoHashAfter == photoHashBefore,
              "Zero sidecar files written next to photo and photo untouched")

        if failures != 0 { exit(1) }
    }
}
