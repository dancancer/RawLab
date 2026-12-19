import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

@main
struct MacScopesTests {
    static func check(_ condition: @autoclosure () -> Bool, _ message: String) {
        guard condition() else { fatalError("FAIL: \(message)") }
        print("PASS: \(message)")
    }

    static func makeGradientAndPatchImage(width: Int, height: Int) -> CGImage {
        var data = Data(count: width * height * 4)
        data.withUnsafeMutableBytes { raw in
            let ptr = raw.baseAddress!.assumingMemoryBound(to: UInt8.self)
            for y in 0..<height {
                for x in 0..<width {
                    let off = (y * width + x) * 4
                    let r: UInt8
                    let g: UInt8
                    let b: UInt8
                    if x < width / 4 {
                        // Saturated red-ish patch
                        r = 225; g = 55; b = 45
                    } else if x < width / 2 {
                        // Warm skin-tone patch (~123 deg Cb/Cr quadrant)
                        r = 212; g = 152; b = 122
                    } else if x < (width * 3) / 4 {
                        // Green foliage patch
                        r = 65; g = 195; b = 85
                    } else {
                        // Cool blue sky gradient
                        r = 55; g = 135; b = UInt8(160 + (y * 85) / max(1, height))
                    }
                    ptr[off] = r
                    ptr[off + 1] = g
                    ptr[off + 2] = b
                    ptr[off + 3] = 255
                }
            }
        }
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let info = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.last.rawValue
        let provider = CGDataProvider(data: data as CFData)!
        return CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: CGBitmapInfo(rawValue: info),
            provider: provider,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
    }

    static func writePNG(_ image: CGImage, to url: URL) throws {
        guard let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else {
            throw RenderError.failed("Cannot create PNG destination")
        }
        CGImageDestinationAddImage(dest, image, nil)
        guard CGImageDestinationFinalize(dest) else {
            throw RenderError.failed("Cannot finalize PNG")
        }
    }

    @MainActor
    static func settle(_ model: EditorModel) async throws {
        try await Task.sleep(for: .milliseconds(250))
        for _ in 0..<400 {
            if !model.busy, !model.workerActive, model.result != nil {
                return
            }
            try await Task.sleep(for: .milliseconds(50))
        }
        throw RenderError.failed("Editor render timed out")
    }

    @MainActor
    static func waitForScopes(_ model: EditorModel, matching predicate: (ScopesSnapshot) -> Bool) async throws -> ScopesSnapshot {
        for _ in 0..<200 {
            if let snap = model.scopesSnapshot, predicate(snap) {
                return snap
            }
            try await Task.sleep(for: .milliseconds(25))
        }
        throw RenderError.failed("Timed out waiting for matching scopes snapshot")
    }

    static func main() async throws {
        // 1. Direct ScopesBridge.computeScopes & Tone Curve projection
        let img = makeGradientAndPatchImage(width: 128, height: 96)
        let customCurve = ToneCurveSettings(
            mode: .custom,
            points: [
                ToneCurvePoint(x: 0.0, y: 0.0),
                ToneCurvePoint(x: 0.25, y: 0.38),
                ToneCurvePoint(x: 0.75, y: 0.88),
                ToneCurvePoint(x: 1.0, y: 1.0),
            ],
            parametric: ToneCurveParametric(lights: 15)
        )
        let anchorQueries = [
            ScopeProbeQuery(normX: 0.125, normY: 0.5, radiusPx: 1, active: true),
            ScopeProbeQuery(normX: 0.375, normY: 0.5, radiusPx: 1, active: true),
            ScopeProbeQuery(normX: 0.625, normY: 0.5, radiusPx: 1, active: true),
            ScopeProbeQuery(normX: 0.875, normY: 0.5, radiusPx: 1, active: true),
        ]
        let liveQuery = ScopeProbeQuery(normX: 0.375, normY: 0.25, radiusPx: 1, active: true)
        guard let snap = ScopesBridge.computeScopes(
            from: img,
            options: ScopesComputeOptions(waveformCols: 128, waveformRows: 64, paradeCols: 96, paradeRows: 64, vectorscopeSize: 128),
            toneCurve: customCurve,
            toneCurveSampleMode: .sampleIsOutput,
            anchors: anchorQueries,
            liveProbe: liveQuery,
            generation: 42
        ) else {
            fatalError("FAIL: ScopesBridge.computeScopes returned nil")
        }

        check(snap.generation == 42, "Snapshot retains generation token")
        check(snap.lumaWaveform.count == 128 * 64 && snap.lumaWaveform.contains(where: { $0 > 0 }),
              "Luma waveform populated")
        check(snap.paradeR.count == 96 * 64 && snap.paradeG.count == 96 * 64 && snap.paradeB.count == 96 * 64,
              "RGB parade buffers populated")
        check(snap.vectorscope.count == 128 * 128 && snap.vectorscope.contains(where: { $0 > 0 }),
              "Vectorscope density populated")
        check(snap.vectorscopeTargets.count == 6 && snap.vectorscopeTargets.map(\.label) == ["R", "Yl", "G", "Cy", "B", "Mg"],
              "Vectorscope Rec.709 75%/100% targets populated")
        check(snap.skinLineStart == CGPoint(x: 0.5, y: 0.5) && snap.skinLineEnd.x < 0.5 && snap.skinLineEnd.y < 0.5,
              "Vectorscope 123 deg skin line oriented in upper-left (+Cr, -Cb) quadrant")
        check(snap.waveformColStats.count == 128 && snap.waveformColStats.allSatisfy {
            $0.minLuma <= $0.p10Luma + 1e-5 && $0.p10Luma <= $0.p50Luma + 1e-5 &&
            $0.p50Luma <= $0.p90Luma + 1e-5 && $0.p90Luma <= $0.maxLuma + 1e-5
        }, "Waveform column stats quantiles monotonic")
        check(snap.anchors.count == 4 && snap.anchors.allSatisfy(\.valid), "All 4 pinned anchors sampled cleanly")
        check(snap.liveProbe?.valid == true, "Live probe sampled cleanly")

        // Verify Tone Curve locus inversion: lifted curve has input < output for midtones
        let skinAnchor = snap.anchors[1]
        if let masterPt = skinAnchor.toneCurvePoint(for: .rgb) {
            check(masterPt.x < masterPt.y && abs(masterPt.y - Double(skinAnchor.luma)) < 1e-3,
                  "Tone curve sample-is-output locus inverts lifted curve accurately")
        } else {
            fatalError("FAIL: Missing master tone curve locus")
        }

        // Verify projectRGB matches direct RGB projection
        let projected = ScopesBridge.projectRGB(
            r: 0.5, g: 0.5, b: 0.5, normX: 0.5, toneCurve: customCurve, sampleMode: .sampleIsInput
        )
        check(projected != nil && (projected!.toneCurvePoint(for: .rgb)?.y ?? 0) > 0.5,
              "ScopesBridge.projectRGB evaluates custom+parametric tone curve")

        // Verify core trace colorization produces CGImages whose RGBA bytes match lutools directly
        let renderedTraces = ScopesBridge.renderTraceImages(snapshot: snap)
        let wfRgba = ScopesBridge.renderLumaWaveformRGBA(
            lumaWaveform: snap.lumaWaveform,
            cols: snap.waveformCols,
            rows: snap.waveformRows
        )
        let pdRgba = ScopesBridge.renderRGBParadeRGBA(
            paradeR: snap.paradeR,
            paradeG: snap.paradeG,
            paradeB: snap.paradeB,
            cols: snap.paradeCols,
            rows: snap.paradeRows
        )
        let vecRgba = ScopesBridge.renderVectorscopeRGBA(
            vectorscope: snap.vectorscope,
            size: snap.vectorscopeSize
        )
        check(renderedTraces.lumaWaveform?.width == 128 && renderedTraces.lumaWaveform?.height == 64 &&
              (renderedTraces.lumaWaveform?.dataProvider?.data as Data?) == wfRgba &&
              wfRgba?.contains(where: { $0 > 0 }) == true,
              "Luma waveform CGImage matches lutools core RGBA8 output byte-for-byte")
        check(renderedTraces.rgbParade?.width == 96 * 3 && renderedTraces.rgbParade?.height == 64 &&
              (renderedTraces.rgbParade?.dataProvider?.data as Data?) == pdRgba &&
              pdRgba?.contains(where: { $0 > 0 }) == true,
              "RGB parade CGImage matches lutools core RGBA8 output byte-for-byte")
        check(renderedTraces.vectorscope?.width == 128 && renderedTraces.vectorscope?.height == 128 &&
              (renderedTraces.vectorscope?.dataProvider?.data as Data?) == vecRgba &&
              vecRgba?.contains(where: { $0 > 0 }) == true,
              "Vectorscope CGImage matches lutools core RGBA8 output byte-for-byte")

        // 2. Background coordinator coalescing, off-main-thread trace rendering, generation cancellation & cache purge
        final class LockedBox<T>: @unchecked Sendable {
            private let lock = NSLock()
            var value: T
            init(_ value: T) { self.value = value }
            func withLock<R>(_ body: (inout T) -> R) -> R {
                lock.lock()
                defer { lock.unlock() }
                return body(&value)
            }
        }
        let traceRenderThreadMainFlags = LockedBox<[Bool]>([])
        let coordinator = ScopesComputeCoordinator { snapshot in
            traceRenderThreadMainFlags.withLock { $0.append(Thread.isMainThread) }
            return ScopesBridge.renderTraceImages(snapshot: snapshot)
        }
        let receivedGensBox = LockedBox<[UInt64]>([])
        let targetGenBox = LockedBox<UInt64>(0)
        let receivedTracesBox = LockedBox<ScopesTraceImages?>(nil)
        let callbackOnMainBox = LockedBox<Bool>(false)
        let latestArrived = await withCheckedContinuation { (continuation: CheckedContinuation<Bool, Never>) in
            let resumedBox = LockedBox(false)
            for i in 0..<8 {
                let nx = Double(i + 1) / 10.0
                let req = ScopesComputeCoordinator.Request(
                    image: img,
                    options: ScopesComputeOptions(waveformCols: 64, waveformRows: 32, paradeCols: 64, paradeRows: 32, vectorscopeSize: 64),
                    toneCurve: nil,
                    anchors: [],
                    liveProbe: ScopeProbeQuery(normX: nx, normY: 0.5)
                )
                let gen = coordinator.scheduleWithTraces(req) { result in
                    if let result {
                        receivedGensBox.withLock { $0.append(result.snapshot.generation) }
                        receivedTracesBox.withLock { $0 = result.traceImages }
                        callbackOnMainBox.withLock { $0 = Thread.isMainThread }
                    }
                    let expected = targetGenBox.withLock { $0 }
                    if result?.snapshot.generation == expected {
                        let shouldResume = resumedBox.withLock { flag -> Bool in
                            if flag { return false }
                            flag = true
                            return true
                        }
                        if shouldResume {
                            continuation.resume(returning: true)
                        }
                    }
                }
                targetGenBox.withLock { $0 = gen }
            }
        }
        let receivedGens = receivedGensBox.withLock { $0 }
        let renderMainFlags = traceRenderThreadMainFlags.withLock { $0 }
        let deliveredTraces = receivedTracesBox.withLock { $0 }
        check(latestArrived && !receivedGens.isEmpty && receivedGens.last == coordinator.currentGeneration,
              "Coalesced background coordinator publishes latest generation only")
        check(!renderMainFlags.isEmpty && renderMainFlags.allSatisfy { !$0 },
              "Scope trace colorization runs strictly off the main thread")
        check(callbackOnMainBox.withLock { $0 } &&
              deliveredTraces?.lumaWaveform?.width == 64 &&
              deliveredTraces?.rgbParade?.width == 64 * 3 &&
              deliveredTraces?.vectorscope?.width == 64,
              "Pre-rendered core trace CGImages arrive on main thread with expected dimensions")
        check(coordinator.cachedBufferCount > 0, "Coordinator caches pixel buffer for fast hover updates")

        // Rapid cancelAll discards any in-flight work & clears pixel cache
        let cancelledReq = ScopesComputeCoordinator.Request(
            image: img,
            options: ScopesComputeOptions(),
            toneCurve: nil,
            anchors: [],
            liveProbe: nil
        )
        let staleBox = LockedBox(false)
        coordinator.schedule(cancelledReq) { _ in
            staleBox.withLock { $0 = true }
        }
        coordinator.cancelAll(purgeCaches: true)
        try await Task.sleep(for: .milliseconds(150))
        let stalePublished = staleBox.withLock { $0 }
        check(!stalePublished && coordinator.cachedBufferCount == 0,
              "cancelAll(purgeCaches: true) suppresses stale delivery and purges pixel buffer cache")

        // 3. Full EditorModel integration: 4 anchors, canvas tap, A/B side switch, Tone Curve loci, photo switch & memory pressure
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-scopes-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let photo1 = root.appendingPathComponent("photo1.png")
        let photo2 = root.appendingPathComponent("photo2.png")
        try writePNG(img, to: photo1)
        try writePNG(makeGradientAndPatchImage(width: 96, height: 72), to: photo2)

        let suiteName = "rawlab.mac.scopes.test.\(UUID().uuidString)"
        let isolatedDefaults = UserDefaults(suiteName: suiteName)!
        defer { isolatedDefaults.removePersistentDomain(forName: suiteName) }

        await MainActor.run {
            UserDefaults.standard.setVolatileDomain(["photoFolders": [String]()], forName: UserDefaults.argumentDomain)
        }

        let model = await MainActor.run {
            let m = EditorModel(
                lookDirectory: root.appendingPathComponent("looks", isDirectory: true),
                editDirectory: root.appendingPathComponent("edits", isDirectory: true),
                batchDirectory: root.appendingPathComponent("batch", isDirectory: true),
                presetDirectory: root.appendingPathComponent("presets", isDirectory: true)
            )
            m.configureScopesPreferencesDefaults(isolatedDefaults)
            return m
        }

        await MainActor.run { model.open(photo1) }
        try await settle(model)

        // Expand scopes, apply exposure boost to separate Before vs After
        await MainActor.run {
            model.settings.exposure = 1.2
            model.setScopesPanelExpanded(true)
        }
        try await settle(model)

        // Pin 4 anchors and test 5th cap + canvas tap select/remove
        await MainActor.run {
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.125, y: 0.5))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.375, y: 0.5))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.625, y: 0.5))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.875, y: 0.5))
            let fifth = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.5, y: 0.5))
            check(fifth == nil && model.inspection.anchors.count == 4, "EditorModel caps pinned anchors at 4")

            model.inspection.pinModeEnabled = true
            model.handleInspectionAnchorCanvasTap(index: 2, optionClick: false)
            check(model.inspection.selectedAnchorID == model.inspection.anchors[1].id,
                  "Canvas tap selects unselected anchor badge")
            model.handleInspectionAnchorCanvasTap(index: 2, optionClick: false)
            check(model.inspection.anchors.count == 3,
                  "Second canvas tap on selected badge in pinMode removes anchor")
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.375, y: 0.5))
            check(model.inspection.anchors.count == 4, "Re-pinned 4th anchor")
            model.updateInspectionHover(CGPoint(x: 0.5, y: 0.5))
            model.settings.editingCurveSettings = customCurve
        }

        let afterSnap = try await waitForScopes(model) { snap in
            snap.side == .after && snap.anchors.count == 4 && snap.liveProbe?.valid == true
        }
        let (afterLociCount, hasAllTraceImages) = await MainActor.run {
            (
                model.toneCurveScopeLoci.count,
                model.scopesTraceImages?.lumaWaveform != nil &&
                model.scopesTraceImages?.rgbParade != nil &&
                model.scopesTraceImages?.vectorscope != nil
            )
        }
        check(afterLociCount == 5, "Tone curve scope loci carries 4 pinned anchors + 1 live probe")
        check(hasAllTraceImages, "EditorModel publishes pre-rendered waveform/parade/vectorscope trace CGImages")

        // Switch A/B side to Before without mutating viewing/settings
        let viewingBeforeSwitch = await MainActor.run { model.canComparePreview }
        await MainActor.run { model.setScopesComparisonSide(.before) }
        let beforeSnap = try await waitForScopes(model) { snap in
            snap.side == .before && snap.anchors.count == 4
        }
        check(beforeSnap.anchors[0].luma < afterSnap.anchors[0].luma - 0.05,
              "Scopes A/B Before side samples unadjusted neutral frame cleanly")
        await MainActor.run {
            check(model.canComparePreview == viewingBeforeSwitch && abs(model.settings.exposure - 1.2) < 1e-6,
                  "Scopes A/B toggle does not mutate render settings or viewing state")
        }

        // Card reorder + collapse persistence
        await MainActor.run {
            model.moveScopeCard(.vectorscope, before: .lumaWaveform)
            model.toggleScopeCardCollapsed(.rgbParade)
            check(model.orderedScopeCards == [.vectorscope, .lumaWaveform, .rgbParade],
                  "Scope cards reorder cleanly")
            check(model.isScopeCardCollapsed(.rgbParade), "Scope card collapse persists")
        }
        let persistedPrefs = ScopeCardPreferences.load(defaults: isolatedDefaults)
        check(persistedPrefs.order == [.vectorscope, .lumaWaveform, .rgbParade] && persistedPrefs.isCollapsed(.rgbParade),
              "Scope order and collapse state persisted to UserDefaults")

        // Memory pressure purge
        await MainActor.run {
            model.reclaimPreviewCaches()
            check(model.scopesSnapshot == nil && model.scopesTraceImages == nil &&
                  model.scopesCoordinator.cachedBufferCount == 0,
                  "reclaimPreviewCaches purges scopes snapshot, trace images, and coordinator pixel buffers")
        }

        // Collapsed-Scopes + Tone Curve hover & collapsedExclusiveTool regression
        await MainActor.run {
            model.setScopesPanelExpanded(false)
            model.selectAdjustmentTool(.toneCurve)
            model.updateInspectionHover(CGPoint(x: 0.5, y: 0.5))
        }
        _ = try await waitForScopes(model) { snap in
            snap.liveProbe?.valid == true && snap.anchors.count == 4
        }
        let hoverWithAnchorsCount = await MainActor.run { model.toneCurveScopeLoci.count }
        check(hoverWithAnchorsCount == 5, "Collapsed Scopes + Tone Curve retains 4 pinned anchors + 1 live probe")

        await MainActor.run {
            model.updateInspectionHover(nil)
            let lociAfterExit = model.toneCurveScopeLoci
            check(lociAfterExit.count == 4 && !lociAfterExit.contains(where: \.isLive),
                  "updateInspectionHover(nil) drops live probe immediately while preserving pinned anchors")
            model.collapsedExclusiveTool = .toneCurve
            check(model.scopesSnapshot == nil && model.toneCurveScopeLoci.isEmpty,
                  "Collapsing exclusive Tone Curve tool clears Tone Curve loci when Scopes is collapsed")
            model.collapsedExclusiveTool = nil
        }
        _ = try await waitForScopes(model) { snap in
            snap.anchors.count == 4
        }
        await MainActor.run {
            check(model.toneCurveScopeLoci.count == 4,
                  "Re-expanding exclusive Tone Curve tool restores pinned anchor loci")
            model.inspection.clearAnchors()
            model.updateInspectionHover(CGPoint(x: 0.5, y: 0.5))
        }
        _ = try await waitForScopes(model) { snap in
            snap.liveProbe?.valid == true && snap.anchors.isEmpty
        }
        await MainActor.run {
            check(model.toneCurveScopeLoci.count == 1 && model.toneCurveScopeLoci.first?.isLive == true,
                  "Collapsed Scopes + Tone Curve computes live probe locus on hover")
            model.updateInspectionHover(nil)
            check(model.toneCurveScopeLoci.isEmpty && model.scopesSnapshot == nil,
                  "updateInspectionHover(nil) clears live Tone Curve locus and snapshot when Scopes is collapsed")
        }

        // Photo switch purge
        await MainActor.run {
            model.setScopesPanelExpanded(true)
            model.setScopesComparisonSide(.after)
            model.open(photo2)
        }
        try await settle(model)
        let photo2Snap = try await waitForScopes(model) { snap in
            snap.side == .after && snap.anchors.isEmpty
        }
        check(photo2Snap.anchors.isEmpty, "Photo switch clears anchors and computes fresh scopes")

        print("ALL MacScopesTests PASSED")
    }
}
