import RawLabKit
import RawLabNativeTypes
import Foundation
#if RAWLAB_NATIVE_RENDER_SCHEDULING
import CSony2Fuji
import CoreGraphics
import ImageIO
#endif

private struct Work: Equatable {
    let fileID: String
    let revision: Int
}

@main
struct RenderSchedulingTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError("FAIL: \(message)") }
        print("PASS: \(message)")
    }

    static func main() {
        latestOnlyCoalescesPendingWork()
        continuousDragKeepsLatestPreviewReady()
        fileSwitchDiscardsOldWork()
        releaseAlwaysSchedulesExactWork()
        proxyCannotWinAfterExactWork()
        numericChangesAreExact()
        busyCoversInteractiveAndPendingExactWork()
        invalidationWaitsForPreparedInputs()
        rfb1AtmosphereScaling()
        #if RAWLAB_NATIVE_RENDER_SCHEDULING
        rfb1AtmosphereNativeRoundTrip()
        rawDetailNativeChannels()
        gpuSurfaceStatsAndF3ClippingParity()
        #endif
    }

    private static func invalidationWaitsForPreparedInputs() {
        var scheduler = RenderScheduler<Work>()
        let old = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        _ = scheduler.startNext()
        _ = scheduler.submit(Work(fileID: "one", revision: 2), fileID: "one")
        scheduler.invalidatePending()
        check(!scheduler.hasPending && scheduler.finish(old) == .discard,
              "Waiting for AI discards old rendering and does not launch an unprepared frame")
        check(!scheduler.isBusy, "Discarded preparation does not leave the render queue busy")
        let ready = scheduler.submit(Work(fileID: "one", revision: 2), fileID: "one")
        check(scheduler.startNext() == ready && scheduler.finish(ready) == .publishExact,
              "Prepared inputs resume exact rendering")

        scheduler.setInteracting(true)
        let staleProxy = scheduler.submit(Work(fileID: "one", revision: 3), fileID: "one")
        _ = scheduler.startNext()
        scheduler.invalidatePending()
        scheduler.setInteracting(false)
        let prepared = scheduler.submit(Work(fileID: "one", revision: 4), fileID: "one")
        check(scheduler.finish(staleProxy) == .discard,
              "Invalidated interactive work cannot publish after AI preparation finishes")
        check(scheduler.startNext() == prepared && scheduler.finish(prepared) == .publishExact,
              "The prepared exact request follows the discarded interactive work")
    }

    private static func latestOnlyCoalescesPendingWork() {
        var scheduler = RenderScheduler<Work>()
        _ = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        let latest = scheduler.submit(Work(fileID: "one", revision: 2), fileID: "one")
        check(scheduler.pending == latest, "new settings replace the single pending request")
        check(scheduler.startNext() == latest, "the executor starts only the latest coalesced request")
    }

    private static func continuousDragKeepsLatestPreviewReady() {
        var scheduler = RenderScheduler<Work>()
        scheduler.setInteracting(true)
        let first = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        _ = scheduler.startNext()
        _ = scheduler.submit(Work(fileID: "one", revision: 2), fileID: "one")
        let latest = scheduler.submit(Work(fileID: "one", revision: 3), fileID: "one")
        check(scheduler.inFlight == first && scheduler.pending == latest,
              "continuous slider events keep one proxy in flight and replace pending work")
        check(scheduler.finish(first) == .publishInteractive, "the completed proxy remains displayable during a drag")
        check(scheduler.startNext() == latest, "the latest drag value starts as soon as the proxy finishes")
    }

    private static func fileSwitchDiscardsOldWork() {
        var scheduler = RenderScheduler<Work>()
        let old = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        _ = scheduler.startNext()
        let current = scheduler.submit(Work(fileID: "two", revision: 1), fileID: "two")
        check(scheduler.finish(old) == .discard, "a completed render from an old file never publishes")
        check(scheduler.startNext() == current, "the new file remains queued after the old render finishes")
        check(scheduler.finish(current) == .publishExact, "the current file can publish its exact result")
    }

    private static func releaseAlwaysSchedulesExactWork() {
        var scheduler = RenderScheduler<Work>()
        scheduler.setInteracting(true)
        let preview = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        check(preview.pass == .interactive, "slider changes use the interactive pass")
        scheduler.setInteracting(false)
        let exact = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        check(exact.pass == .exact, "slider release queues an exact pass even without a new value")
    }

    private static func proxyCannotWinAfterExactWork() {
        var scheduler = RenderScheduler<Work>()
        scheduler.setInteracting(true)
        let preview = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        _ = scheduler.startNext()
        scheduler.setInteracting(false)
        let exact = scheduler.submit(Work(fileID: "one", revision: 2), fileID: "one")
        check(scheduler.finish(preview) == .publishInteractive, "an in-flight proxy may remain visible while exact work is pending")
        check(scheduler.startNext() == exact, "the pending exact result follows the in-flight proxy")
        check(scheduler.finish(exact) == .publishExact, "the latest exact result wins after the proxy")
    }

    private static func numericChangesAreExact() {
        var scheduler = RenderScheduler<Work>()
        let typed = scheduler.submit(Work(fileID: "one", revision: 3), fileID: "one")
        check(typed.pass == .exact, "numeric input remains an exact render request")
        _ = scheduler.startNext()
        check(scheduler.finish(typed) == .publishExact, "numeric input publishes an exact result")
    }

    private static func busyCoversInteractiveAndPendingExactWork() {
        var scheduler = RenderScheduler<Work>()
        scheduler.setInteracting(true)
        let preview = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        check(scheduler.isBusy, "export stays blocked while interaction is active")
        _ = scheduler.startNext()
        _ = scheduler.finish(preview)
        check(scheduler.isBusy, "export stays blocked while interaction remains active")
        scheduler.setInteracting(false)
        let exact = scheduler.submit(Work(fileID: "one", revision: 1), fileID: "one")
        check(scheduler.isBusy, "export stays blocked while the release exact render is pending")
        _ = scheduler.startNext()
        _ = scheduler.finish(exact)
        check(!scheduler.isBusy, "export is unblocked only after exact rendering finishes")
    }

    private static func readU16LE(_ data: Data, _ offset: Int) -> UInt16 {
        UInt16(data[offset]) | (UInt16(data[offset + 1]) << 8)
    }

    private static func readU32LE(_ data: Data, _ offset: Int) -> UInt32 {
        UInt32(data[offset])
            | (UInt32(data[offset + 1]) << 8)
            | (UInt32(data[offset + 2]) << 16)
            | (UInt32(data[offset + 3]) << 24)
    }

    private static func rfb1F32Records(_ frame: Data) -> [UInt16: Float] {
        var out: [UInt16: Float] = [:]
        var offset = 16
        while offset + 8 <= frame.count {
            let tag = readU16LE(frame, offset)
            let vtype = frame[offset + 2]
            let flags = frame[offset + 3]
            let len = Int(readU32LE(frame, offset + 4))
            offset += 8
            if vtype == 3 && flags == 0 && len == 4 && offset + 4 <= frame.count {
                out[tag] = Float(bitPattern: readU32LE(frame, offset))
            }
            offset += len
        }
        return out
    }

    private static func rfb1AtmosphereScaling() {
        var settings = Adjustments()
        settings.atmosphere = AtmosphereSettings(clarity: 20, dehaze: -15, texture: 35)
        guard let snapshot = try? RFB1Snapshot.sdr(settings) else {
            fatalError("FAIL: RFB1Snapshot.sdr threw for valid AtmosphereSettings")
        }
        check(abs(snapshot.atmosphereClarity - 0.20) < 1e-6,
              "RFB1Snapshot.sdr scales clarity=20 to 0.20")
        check(abs(snapshot.atmosphereDehaze - (-0.15)) < 1e-6,
              "RFB1Snapshot.sdr scales dehaze=-15 to -0.15")
        check(abs(snapshot.atmosphereTexture - 0.35) < 1e-6,
              "RFB1Snapshot.sdr scales texture=35 to 0.35")
        check(snapshot.schemaVersion == 20,
              "RFB1Snapshot.sdr emits schemaVersion 20 when atmosphere.texture != 0")

        let frame = RFB1ParamEncoder.encodeFullSnapshot(snapshot)
        let f32 = rfb1F32Records(frame)
        check(abs((f32[0x040A] ?? 99) - 0.20) < 1e-6,
              "RFB1 wire tag 0x040A encodes scaled clarity 0.20")
        check(abs((f32[0x040B] ?? 99) - (-0.15)) < 1e-6,
              "RFB1 wire tag 0x040B encodes scaled dehaze -0.15")
        check(abs((f32[0x040C] ?? 99) - 0.35) < 1e-6,
              "RFB1 wire tag 0x040C encodes scaled texture 0.35")
    }

    #if RAWLAB_NATIVE_RENDER_SCHEDULING
    private static func rfb1AtmosphereNativeRoundTrip() {
        var session: OpaquePointer?
        let createStatus = sony2fuji_session_create(&session)
        check(createStatus == SONY2FUJI_STATUS_OK && session != nil,
              "sony2fuji_session_create succeeds for RFB1 atmosphere round-trip")
        defer { sony2fuji_session_destroy(session) }

        let channel = RFB1SessionChannelState()
        var settings = Adjustments()
        settings.atmosphere = AtmosphereSettings(clarity: 20, dehaze: -15, texture: 35)
        guard let snap1 = try? RFB1Snapshot.sdr(settings) else {
            fatalError("FAIL: RFB1Snapshot.sdr failed")
        }
        let status1 = channel.apply(snap1) { ptr, count in
            sony2fuji_apply_params_binary(session, ptr, count)
        }
        check(status1 == SONY2FUJI_STATUS_OK,
              "sony2fuji_apply_params_binary accepts RFB1 SDR snapshot with AtmosphereSettings(20, -15, 35)")

        settings.atmosphere = AtmosphereSettings(clarity: 25, dehaze: -10, texture: 40)
        guard let snap2 = try? RFB1Snapshot.sdr(settings) else {
            fatalError("FAIL: RFB1Snapshot.sdr patch failed")
        }
        let status2 = channel.apply(snap2) { ptr, count in
            sony2fuji_apply_params_binary(session, ptr, count)
        }
        check(status2 == SONY2FUJI_STATUS_OK,
              "sony2fuji_apply_params_binary accepts RFB1 incremental patch for atmosphere")

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-rfb1-atm-\(UUID().uuidString)", isDirectory: true)
        do {
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        } catch {
            fatalError("FAIL: could not create temp dir: \(error)")
        }
        defer { try? FileManager.default.removeItem(at: dir) }

        let width = 64, height = 64
        var pixels = [UInt8]()
        pixels.reserveCapacity(width * height * 4)
        for y in 0..<height {
            for x in 0..<width {
                let wave = Int(20.0 * sin(Double(x) * .pi / 8.0))
                pixels.append(UInt8(clamping: 90 + x + wave))
                pixels.append(UInt8(clamping: 80 + y + wave))
                pixels.append(UInt8(clamping: 70 + (x + y) / 2))
                pixels.append(255)
            }
        }
        let url = dir.appendingPathComponent("atm.png")
        let cgImg = CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: width * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
        let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, cgImg, nil)
        check(CGImageDestinationFinalize(dest), "synthetic atmosphere PNG saved")

        guard let engine = try? RenderEngine(gpuMode: SONY2FUJI_GPU_OFF) else {
            fatalError("FAIL: RenderEngine(gpuMode: SONY2FUJI_GPU_OFF) failed")
        }
        settings.atmosphere = AtmosphereSettings(clarity: 20, dehaze: -15, texture: 35)
        let baseline = try? engine.render(url, settings: Adjustments(), lut: nil, edge: 64)?.image.dataProvider?.data as Data?
        let interactive = try? engine.render(url, settings: settings, lut: nil, edge: 64, interactive: true)?.image.dataProvider?.data as Data?
        let exact = try? engine.render(url, settings: settings, lut: nil, edge: 64, interactive: false)?.image.dataProvider?.data as Data?
        check(interactive != nil && exact != nil && baseline != nil,
              "RenderEngine renders baseline, interactive RFB1, and exact JSON paths")
        check(interactive == exact && interactive != baseline,
              "RFB1 interactive atmosphere render matches canonical JSON pixels and differs from neutral")
    }

    // 真实核心接受 Swift 编码的 raw_detail：v4 关闭的快照、关 → v3 / 关 → 开的补丁和会话 JSON；
    // 反向对照证明核心确实在校验（v3 + 关闭被拒绝）。
    private static func rawDetailNativeChannels() {
        var session: OpaquePointer?
        check(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK && session != nil,
              "sony2fuji_session_create succeeds for raw_detail channels")
        defer { sony2fuji_session_destroy(session) }
        func apply(_ frame: Data) -> sony2fuji_status {
            frame.withUnsafeBytes { sony2fuji_apply_params_binary(session, $0.baseAddress, $0.count) }
        }
        func applyJSON(_ json: String) -> sony2fuji_status {
            json.withCString { sony2fuji_apply_params_json(session, $0) }
        }
        var offSettings = Adjustments()
        offSettings.rawDetail = false
        var v3Settings = offSettings
        v3Settings.processing = .v3
        guard let off = try? RFB1Snapshot.sdr(offSettings), let on = try? RFB1Snapshot.sdr(Adjustments()),
              let v3 = try? RFB1Snapshot.sdr(v3Settings) else {
            fatalError("FAIL: RFB1Snapshot.sdr failed for raw_detail")
        }
        check(apply(RFB1ParamEncoder.encodeFullSnapshot(off)) == SONY2FUJI_STATUS_OK,
              "core accepts a v4 RFB1 full snapshot with RawDetail off")
        var stale = v3
        stale.rawDetail = 0
        check(apply(RFB1ParamEncoder.encodePatch(from: off, to: stale)!) != SONY2FUJI_STATUS_OK,
              "negative control: a v4-off -> v3 patch without RawDetail = 1 is rejected by the core")
        check(apply(RFB1ParamEncoder.encodePatch(from: off, to: v3)!) == SONY2FUJI_STATUS_OK,
              "core accepts the Swift v4-off -> v3 patch (it carries RawDetail = 1)")
        check(apply(RFB1ParamEncoder.encodePatch(from: v3, to: off)!) == SONY2FUJI_STATUS_OK,
              "core accepts the v3 -> v4-off patch")
        check(apply(RFB1ParamEncoder.encodePatch(from: off, to: on)!) == SONY2FUJI_STATUS_OK,
              "core accepts the off -> on patch")
        var onToV3 = Adjustments()
        onToV3.processing = .v3
        guard let onV3 = try? RFB1Snapshot.sdr(onToV3) else { fatalError("FAIL: v3 snapshot") }
        check(apply(RFB1ParamEncoder.encodePatch(from: on, to: onV3)!) == SONY2FUJI_STATUS_OK,
              "after off -> on the committed core state is on: a version-only patch to v3 is accepted")

        guard let offJSON = try? offSettings.sdrSessionStateJSON(), let v3JSON = try? v3Settings.sdrSessionStateJSON() else {
            fatalError("FAIL: session JSON encoding failed for raw_detail")
        }
        check(applyJSON(offJSON) == SONY2FUJI_STATUS_OK, "core accepts v4 session JSON with raw_detail off (schema 23)")
        check(applyJSON(v3JSON) == SONY2FUJI_STATUS_OK, "core accepts v3 session JSON after leaving v4")
        let forged = v3JSON.replacingOccurrences(of: #""schema_version":17"#, with: #""raw_detail":"off","schema_version":23"#)
        check(forged != v3JSON && applyJSON(forged) != SONY2FUJI_STATUS_OK,
              "negative control: session JSON with v3 and raw_detail off is rejected by the core")
    }

    private static func gpuSurfaceStatsAndF3ClippingParity() {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("surface-f3-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let width = 64, height = 64
        var pixels = [UInt8]()
        pixels.reserveCapacity(width * height * 4)
        for y in 0..<height {
            for x in 0..<width {
                if x == 0 && y == 0 {
                    pixels.append(contentsOf: [255, 255, 255, 255])
                } else if x == 1 && y == 0 {
                    pixels.append(contentsOf: [0, 0, 0, 255])
                } else {
                    pixels.append(UInt8((40 + x * 2) % 240))
                    pixels.append(UInt8((50 + y * 2) % 240))
                    pixels.append(UInt8((60 + x + y) % 240))
                    pixels.append(255)
                }
            }
        }
        let url = dir.appendingPathComponent("surface.png")
        let cgImg = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!,
            decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, cgImg, nil)
        check(CGImageDestinationFinalize(dest), "synthetic surface PNG saved")

        guard let autoEngine = try? RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO),
              let cpuEngine = try? RenderEngine(gpuMode: SONY2FUJI_GPU_OFF) else {
            fatalError("FAIL: RenderEngine creation failed")
        }
        var settings = Adjustments()
        settings.exposure = 0.25

        // Warm dimension cache on first render, then verify zero-copy IOSurface + GPU stats + F3 clipping
        _ = try? autoEngine.render(url, settings: settings, lut: nil, edge: 64, includeClipping: false)
        settings.exposure = 0.5
        guard let noClipFrame = try? autoEngine.render(url, settings: settings, lut: nil, edge: 64, includeClipping: false),
              let cpuFrame = try? cpuEngine.render(url, settings: settings, lut: nil, edge: 64, includeClipping: true) else {
            fatalError("FAIL: RenderEngine surface/cpu render failed")
        }
        if noClipFrame.gpuSurface != nil {
            check(!noClipFrame.hasMaterializedCGImage, "IOSurface preview render avoids eager CPU CGImage readback")
        }
        check(noClipFrame.clipping == nil, "F3 invariant: includeClipping == false omits clipping mask on surface path")
        check(noClipFrame.histogram == cpuFrame.histogram, "GPU surface histogram matches CPU reference")

        guard let withClipFrame = try? autoEngine.render(url, settings: settings, lut: nil, edge: 64, includeClipping: true) else {
            fatalError("FAIL: RenderEngine surface render with clipping failed")
        }
        check(withClipFrame.clipping != nil, "includeClipping == true produces clipping mask on surface path")
        check(withClipFrame.histogram == cpuFrame.histogram, "GPU surface histogram with clipping matches CPU reference")
    }
    #endif
}
