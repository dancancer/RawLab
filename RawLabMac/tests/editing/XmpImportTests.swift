import AppKit
import CryptoKit
import ImageIO
import RawLabKit
import RawLabNative
import SwiftUI
import UniformTypeIdentifiers
import Vision

@_silgen_name("compress2")
private func zlib_compress2(
    _ dest: UnsafeMutablePointer<UInt8>,
    _ destLen: UnsafeMutablePointer<UInt>,
    _ source: UnsafePointer<UInt8>,
    _ sourceLen: UInt,
    _ level: Int32
) -> Int32

@main
struct XmpImportTests {
    private static var failures = 0

    static func check(_ condition: Bool, _ message: String) {
        print("\(condition ? "PASS" : "FAIL") \(message)")
        if !condition { failures += 1 }
    }

    static func settleLooks(_ model: EditorModel) {
        let deadline = Date().addingTimeInterval(15)
        while model.lookLibraryBusy && Date() < deadline {
            RunLoop.current.run(until: Date().addingTimeInterval(0.01))
        }
        check(!model.lookLibraryBusy, "look library operation completes without deadlock")
    }

    static func settleRender(_ model: EditorModel) {
        let deadline = Date().addingTimeInterval(20)
        while (model.busy || model.importing || model.result == nil) && Date() < deadline {
            RunLoop.current.run(until: Date().addingTimeInterval(0.02))
        }
        check(!model.busy && model.result != nil, "photo render completes")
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

    static func makeRasterPhoto(at url: URL) throws {
        let w = 64, h = 48
        var pixels = [UInt8](repeating: 255, count: w * h * 4)
        for y in 0..<h {
            for x in 0..<w {
                let idx = (y * w + x) * 4
                pixels[idx] = UInt8(60 + x * 2)
                pixels[idx + 1] = UInt8(80 + y * 2)
                pixels[idx + 2] = UInt8(160 - x)
            }
        }
        let provider = CGDataProvider(data: Data(pixels) as CFData)!
        let image = CGImage(
            width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32,
            bytesPerRow: w * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, image, nil)
        precondition(CGImageDestinationFinalize(dest))
    }

    @MainActor
    static func renderSnapshot<V: View>(_ view: V, width: CGFloat, height: CGFloat, to outputURL: URL?) throws -> String {
        let dark = NSAppearance(named: .darkAqua)
        let framed = view
            .frame(width: width, height: height)
            .background(Color(nsColor: .windowBackgroundColor))
            .environment(\.colorScheme, .dark)
        let host = NSHostingView(rootView: framed)
        host.frame = NSRect(x: 0, y: 0, width: width, height: height)
        host.appearance = dark
        let window = NSWindow(
            contentRect: host.frame,
            styleMask: [.titled],
            backing: .buffered,
            defer: false
        )
        window.appearance = dark
        window.backgroundColor = .windowBackgroundColor
        window.isReleasedWhenClosed = false
        window.contentView = host
        window.orderFront(nil)
        RunLoop.current.run(until: Date().addingTimeInterval(0.35))
        host.layoutSubtreeIfNeeded()
        guard let bitmap = host.bitmapImageRepForCachingDisplay(in: host.bounds) else {
            window.contentView = nil; window.close()
            throw XmpImportError.processingError(code: "bitmap", message: "No bitmap")
        }
        host.cacheDisplay(in: host.bounds, to: bitmap)
        if let outputURL, let png = bitmap.representation(using: .png, properties: [:]) {
            try FileManager.default.createDirectory(at: outputURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            try png.write(to: outputURL)
        }
        let textRequest = VNRecognizeTextRequest()
        textRequest.recognitionLanguages = ["zh-Hans", "en-US"]
        try VNImageRequestHandler(cgImage: bitmap.cgImage!, options: [:]).perform([textRequest])
        let recognized = (textRequest.results ?? []).compactMap { $0.topCandidates(1).first?.string }.joined(separator: " ")
        window.contentView = nil
        window.close()
        return recognized
    }

    static func main() throws {
        RawLabNativeBootstrap.registerAll()
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        UserDefaults.standard.setVolatileDomain(
            [L10n.preferenceKey: "zh-Hans", "photoFolders": [String]()],
            forName: UserDefaults.argumentDomain
        )

        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent("rawlab-xmp-mac-\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }

        let xmpSourceDir = root.appendingPathComponent("xmp-sources", isDirectory: true)
        let lookDir = root.appendingPathComponent("looks", isDirectory: true)
        let editDir = root.appendingPathComponent("edits", isDirectory: true)
        let batchDir = root.appendingPathComponent("batch", isDirectory: true)
        let presetDir = root.appendingPathComponent("presets", isDirectory: true)
        try fm.createDirectory(at: xmpSourceDir, withIntermediateDirectories: true)

        // 1. Build deterministic XMP fixtures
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

        let screenshotPreset = xmpSourceDir.appendingPathComponent("WarmFilmShowcase.xmp")
        let screenshotPresetXML = """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            xmlns:dc="http://purl.org/dc/elements/1.1/"
            crs:PresetType="Normal"
            crs:ProcessVersion="15.4"
            crs:Name="暖调胶片预设"
            crs:Exposure2012="+0.45"
            crs:Highlights2012="-80"
            crs:Shadows2012="+30"
            crs:WhiteBalance="Custom"
            crs:Temperature="6200"
            crs:Tint="-15"
            crs:CameraProfile="Adobe Standard"
            crs:PointColors="opaque"
            crs:LuminanceSmoothing="25">
           <crs:MaskGroupBasedCorrections><rdf:Seq/></crs:MaskGroupBasedCorrections>
           <dc:rights><rdf:Alt><rdf:li xml:lang="x-default">RawLab QA</rdf:li></rdf:Alt></dc:rights>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """
        try screenshotPresetXML.write(to: screenshotPreset, atomically: true, encoding: .utf8)

        let dcTitlePreset = xmpSourceDir.appendingPathComponent("IgnoredStem.xmp")
        let dcTitlePresetXML = """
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
        """
        try dcTitlePresetXML.write(to: dcTitlePreset, atomically: true, encoding: .utf8)

        let stemOnlyPreset = xmpSourceDir.appendingPathComponent("FilenameStemLook.xmp")
        let stemOnlyXML = """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:ProcessVersion="15.4"
            crs:Exposure2012="+0.25"/>
         </rdf:RDF>
        </x:xmpmeta>
        """
        try stemOnlyXML.write(to: stemOnlyPreset, atomically: true, encoding: .utf8)

        let emptyNoOp = xmpSourceDir.appendingPathComponent("EmptyNoOp.xmp")
        let emptyNoOpXML = """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about=""
            xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
            crs:ProcessVersion="15.4"/>
         </rdf:RDF>
        </x:xmpmeta>
        """
        try emptyNoOpXML.write(to: emptyNoOp, atomically: true, encoding: .utf8)

        let xxeFile = xmpSourceDir.appendingPathComponent("BadXXE.xmp")
        try """
        <!DOCTYPE foo [<!ENTITY xxe SYSTEM "file:///etc/passwd">]>
        <x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description/></rdf:RDF></x:xmpmeta>
        """.write(to: xxeFile, atomically: true, encoding: .utf8)

        let rgbHash = "A1B2C3D4E5F60718293A4B5C6D7E8F90"
        let rgbEncoded = compressBigTable(buildRgbTable())
        let enhancedRgb = xmpSourceDir.appendingPathComponent("KodakEktar.xmp")
        let enhancedRgbXML = """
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
        """
        try enhancedRgbXML.write(to: enhancedRgb, atomically: true, encoding: .utf8)

        let lookHash = "00112233445566778899AABBCCDDEEFF"
        let lookEncoded = compressBigTable(buildLookTable())
        let enhancedLookDc = xmpSourceDir.appendingPathComponent("FallbackStemLook.xmp")
        let enhancedLookDcXML = """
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
        """
        try enhancedLookDcXML.write(to: enhancedLookDc, atomically: true, encoding: .utf8)

        let photoDir = root.appendingPathComponent("photos", isDirectory: true)
        try fm.createDirectory(at: photoDir, withIntermediateDirectories: true)
        let photoURL = photoDir.appendingPathComponent("sample.png")
        try makeRasterPhoto(at: photoURL)

        // Record original digests for zero-sidecar assertion
        let sourceFilesBefore = try fm.contentsOfDirectory(atPath: xmpSourceDir.path).sorted()
        let sourceHashesBefore = Dictionary(uniqueKeysWithValues: try sourceFilesBefore.map {
            ($0, sha256(try Data(contentsOf: xmpSourceDir.appendingPathComponent($0))))
        })
        let photoFilesBefore = try fm.contentsOfDirectory(atPath: photoDir.path).sorted()
        let photoHashBefore = sha256(try Data(contentsOf: photoURL))

        // 2. Native XMP inspection & security checks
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
        check(mixedInspection.report.presetPayload?[.highlights] == .number(0.8), "Highlights2012=-80 maps to +0.8")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_adobe_camera_profile" }, "CameraProfile skipped")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_local_or_ai_mask" }, "MaskGroupBasedCorrections skipped")
        check(mixedInspection.report.skippedItems.contains { $0.reason == "unsupported_point_color_encoding" }, "PointColors skipped")

        check(mixedInspection.report.warningItems.contains { $0.code == "raw_only_white_balance" },
              "RAW-only white balance emits structured warning code")
        let dcInspection = try XmpImportNative.inspect(fileAt: dcTitlePreset)
        check(dcInspection.report.dcTitle == "DC Title 预设" && dcInspection.displayName == "DC Title 预设",
              "dc:title fallback comes from core report when crs:Name absent")

        let stemInspection = try XmpImportNative.inspect(fileAt: stemOnlyPreset)
        check(stemInspection.displayName == "FilenameStemLook", "filename stem fallback resolves when crs:Name and dc:title absent")

        let emptyInspection = try XmpImportNative.inspect(fileAt: emptyNoOp)
        check(emptyInspection.report.presetPayload == nil, "zero-mappable XMP yields nil presetPayload")

        // Also test bytes entrypoints
        let bytesInspection = try XmpImportNative.inspect(data: Data(parametricMixedXML.utf8), sourceName: "WarmFilm.xmp")
        check(bytesInspection.report.mappedFields.count == mixedInspection.report.mappedFields.count, "inspect bytes matches inspect file")

        // 3. LookLibrary Enhanced Profile import & .cube compatibility guard preservation
        let lookLib = try LookLibrary(directory: lookDir)
        let unconfirmedCube = root.appendingPathComponent("unconfirmed-compat.cube")
        let compatConversion = try XmpImportNative.convertEnhancedProfile(fileAt: enhancedRgb)
        check(compatConversion.report.kind == .enhancedProfile, "RGBTable XMP converts as enhancedProfile")
        check(compatConversion.report.cubeContractState == 8, "Converted .cube reports SONY2FUJI_LUT_APPROXIMATE_BASE (8)")
        check(compatConversion.report.warningItems.contains { $0.code == "enhanced_profile_companion_parameters" } &&
              compatConversion.report.localizedWarnings.count >= 1,
              "Companion crs:Parameters emits structured localized warning")
        try compatConversion.cubeData.write(to: unconfirmedCube)

        do {
            _ = try lookLib.importLook(from: unconfirmedCube)
            check(false, "unconfirmed .cube carrying #RawLabCompatibility: must remain rejected")
        } catch let err as LookLibraryError {
            check(err == .missingReference, ".cube #RawLabCompatibility: guard preserved (missingReference)")
        }

        do {
            _ = try lookLib.importEnhancedProfileXmp(from: enhancedRgb, conversion: compatConversion, confirmed: false)
            check(false, "unconfirmed XMP Enhanced Profile call must reject")
        } catch let err as LookLibraryError {
            check(err == .missingReference, "unconfirmed XMP Enhanced Profile rejected with missingReference")
        }

        let installedRgb = try lookLib.importEnhancedProfileXmp(from: enhancedRgb, conversion: compatConversion, confirmed: true)
        check(installedRgb.name == "Kodak Ektar XMP", "Enhanced Profile preserves crs:Name")
        check(installedRgb.colorState == "approximate-base", "Enhanced Profile persists colorState=approximate-base")
        check(installedRgb.isCompatibility && installedRgb.appearanceUnverified, "UserLook flags approximate-base as unverified compatibility")
        check(installedRgb.colorNotice == L10n.text("近似基础 · 未验证"), "UserLook colorNotice displays 近似基础 · 未验证")

        // Re-importing the managed .cube via standard importLook without compatibility still rejects!
        do {
            _ = try lookLib.importLook(from: lookLib.url(for: installedRgb))
            check(false, "re-importing managed XMP .cube without compatibility must reject")
        } catch let err as LookLibraryError {
            check(err == .missingReference, "managed XMP .cube re-import guard preserved")
        }

        let installedDcLook = try lookLib.importEnhancedProfileXmp(from: enhancedLookDc, confirmed: true)
        check(installedDcLook.name == "Fuji Chrome DC", "LookTable Enhanced Profile uses dc:title fallback")

        let reloadedLib = try LookLibrary(directory: lookDir)
        check(reloadedLib.looks.count == 2 && reloadedLib.looks.allSatisfy { $0.colorState == "approximate-base" },
              "approximate-base Enhanced Profiles survive LookLibrary restart")

        // 4. EditorModel Look import & Parametric routing + Preset persistence (presets.db)
        let model = EditorModel(
            lookDirectory: lookDir,
            editDirectory: editDir,
            batchDirectory: batchDir,
            presetDirectory: presetDir
        )
        model.open(photoURL)
        settleRender(model)

        var sawEnhancedPrompt = false
        model.importLooks(
            [enhancedRgb],
            xmpLookPrompt: { _, conversion, finish in
                sawEnhancedPrompt = conversion.displayName == "Kodak Ektar XMP"
                finish(false) // Cancel first
            }
        )
        settleLooks(model)
        check(sawEnhancedPrompt && model.films.filter { $0.managedID != nil }.count == 2,
              "Cancelling Enhanced Profile confirmation leaves LookLibrary untouched")

        model.importLooks(
            [enhancedRgb],
            xmpLookPrompt: { _, _, finish in finish(true) }
        )
        settleLooks(model)
        check(model.films.filter { $0.managedID != nil }.count == 3, "Confirmed Enhanced Profile adds look to EditorModel")
        check(model.selectedFilm?.colorNotice == L10n.text("近似基础 · 未验证"), "Selected film exposes 近似基础 · 未验证")
        model.selectedFilmID = model.selectedFilm?.id ?? ""
        settleRender(model)
        check(model.result != nil, "Photo renders cleanly with imported XMP Enhanced Profile .cube")

        var routedToPreset = false
        model.importLooks(
            [parametricMixed],
            xmpParametricRoutePrompt: { _, inspection, finish in
                routedToPreset = inspection.report.kind == .parametricPreset
                finish(true)
            }
        )
        settleLooks(model)
        RunLoop.current.run(until: Date().addingTimeInterval(0.05))
        check(routedToPreset && model.pendingXmpPresetImport?.inspection.displayName == "暖调胶片预设",
              "Parametric XMP in Look Import routes cleanly to My Presets")
        check(model.films.filter { $0.managedID != nil }.count == 3,
              "Parametric XMP routing does not pollute LookLibrary")
        model.pendingXmpPresetImport = nil
        model.adjustmentSheet = nil

        model.importLooks([emptyNoOp])
        settleLooks(model)
        check(model.lookImportReport?.contains("EmptyNoOp.xmp") == true,
              "Zero-mappable XMP reports error instead of silently ignoring")

        // Preset persistence via presets.db + duplicate overwrite
        let payload = mixedInspection.report.presetPayload!
        let savedPreset = try model.presetStore.create(name: mixedInspection.displayName, payload: payload)
        check(savedPreset.name == "暖调胶片预设" && savedPreset.payload.source.identifier == "preset:\(savedPreset.id)",
              "XMP preset persists into AdjustmentPresetStore detached from source file")
        do {
            _ = try model.presetStore.create(name: "暖调胶片预设", payload: payload)
            check(false, "Duplicate preset name must throw duplicateName")
        } catch AdjustmentPresetError.duplicateName(let existing) {
            check(existing?.id == savedPreset.id, "Duplicate name exposes existing preset for overwrite")
            let updated = try model.presetStore.overwrite(existing!, payload: payload)
            check(updated.id == savedPreset.id, "Overwrite succeeds cleanly")
        }
        let reloadedStore = AdjustmentPresetStore(directory: presetDir)
        check((try reloadedStore.list()).contains { $0.id == savedPreset.id },
              "Imported XMP preset survives AdjustmentPresetStore restart (presets.db)")

        // 5. Real Chinese Mac UI Rendering & Screenshot Verification
        let screenshotDir = ProcessInfo.processInfo.environment["RAWLAB_XMP_UI_OUTPUT_DIR"]
            .map { URL(fileURLWithPath: $0, isDirectory: true) }

        let showcaseInspection = try XmpImportNative.inspect(fileAt: screenshotPreset)
        let presetDraft = XmpPresetImportDraft(sourceURL: screenshotPreset, inspection: showcaseInspection)
        let presetView = XmpPresetImportView(model: model, draft: presetDraft, onCancel: {}, onImported: {})
        let presetText = try MainActor.assumeIsolated {
            try renderSnapshot(
                presetView,
                width: 600,
                height: 740,
                to: screenshotDir?.appendingPathComponent("01-xmp-preset-import-summary.png")
            )
        }
        check(presetText.contains("导入 XMP 预设") && presetText.contains("近似映射") && presetText.contains("不支持"),
              "XmpPresetImportView renders Chinese summary headings and badges")

        let enhancedView = XmpEnhancedProfileImportView(source: enhancedRgb, conversion: compatConversion) { _ in }
        let enhancedText = try MainActor.assumeIsolated {
            try renderSnapshot(
                enhancedView,
                width: 540,
                height: 460,
                to: screenshotDir?.appendingPathComponent("02-xmp-enhanced-profile-dialog.png")
            )
        }
        check(enhancedText.contains("近似基础") && enhancedText.contains("Kodak Ektar XMP"),
              "XmpEnhancedProfileImportView renders 近似基础 · 未验证 badge and profile name")

        let dockView = FilmDock(model: model)
            .padding(12)
            .background(Color(nsColor: .windowBackgroundColor))
        let dockText = try MainActor.assumeIsolated {
            try renderSnapshot(
                dockView,
                width: 340,
                height: 540,
                to: screenshotDir?.appendingPathComponent("03-xmp-look-library-badge.png")
            )
        }
        check(dockText.contains("Kodak") && dockText.contains("近似基础"),
              "FilmDock renders imported XMP Enhanced Profile with 近似基础 · 未验证 badge")

        // 6. Zero-sidecar invariant check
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
