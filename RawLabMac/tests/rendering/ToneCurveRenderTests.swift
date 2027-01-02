import RawLabKit
import RawLabNative
import AppKit
import ImageIO

@main enum ToneCurveRenderTests {
    static func require(_ condition: Bool, _ message: String) {
        if !condition { fatalError(message) }; print("PASS: \(message)")
    }
    static func main() throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-curve-\(UUID())")
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("source.png")
        var pixels = [UInt8]()
        for y in 0..<12 { for x in 0..<16 {
            pixels.append(contentsOf: [200, UInt8(40 + x * 4), UInt8(10 + y * 2), 255])
        } }
        let image = CGImage(width: 16, height: 12, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 64,
            space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(destination, image, nil)
        require(CGImageDestinationFinalize(destination), "curve fixture saved")
        let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        func bytes(_ settings: Adjustments) throws -> Data {
            try engine.render(url, settings: settings, lut: nil, edge: nil)!.image.dataProvider!.data! as Data
        }
        let baseline = try bytes(Adjustments())
        var settings = Adjustments(); settings.toneCurve = 0.65
        let legacy = try bytes(settings)
        require(legacy != baseline, "legacy S curve remains effective")
        settings.curveSettings = .identity
        require(try bytes(settings) == baseline, "custom identity bypasses inactive legacy scalar exactly")
        settings.curveSettings = .identity.inserting(x: 0.25, y: 0.4).inserting(x: 0.75, y: 0.9)
        let changed = try bytes(settings)
        require(changed != baseline && changed != legacy, "custom curve reaches native render and cache key")
        let sample = try engine.sampleHSL(url, settings: settings, lut: nil, edge: nil, interactive: false,
            revision: .init(source: 1, request: 1), point: .zero)
        let curve = settings.curveSettings.sampledPoints(count: 256)
        require(curve.count == 256 && sample.isUsable, "native curve sampling and pre-HSL probe succeed")
        for (channel, input) in [200, 40, 10].enumerated() {
            require(abs(sample.rgb[channel] - curve[input].y) < 0.00001, "canvas evaluator agrees with rendered curve channel \(channel)")
        }
        _ = try engine.render(url, settings: settings, lut: nil, edge: 8, interactive: true)
        require(try bytes(settings) == changed, "FINAL curve pixels survive interactive preview")
        let output = directory.appendingPathComponent("output.png"), reference = directory.appendingPathComponent("reference.png")
        _ = try engine.render(url, settings: settings, lut: nil, edge: nil, output: output)
        let fresh = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        _ = try fresh.render(url, settings: settings, lut: nil, edge: nil, output: reference)
        require(try Data(contentsOf: output) == Data(contentsOf: reference), "FINAL export is independent of preview history")
        if let path = ProcessInfo.processInfo.environment["RAWLAB_TEST_CLI"] {
            let agent = directory.appendingPathComponent("agent.png"), recipe = directory.appendingPathComponent("curve.json")
            let data = try engine.agentRecipe(url, settings: settings, lut: nil, output: agent)
            let object = try JSONSerialization.jsonObject(with: data) as! [String: Any]
            let tone = (object["edits"] as! [String: Any])["tone"] as! [String: Any]
            require((tone["s_curve"] as! NSNumber).doubleValue == 0 && (tone["curve"] as! [String: Any])["mode"] as? String == "custom",
                "Mac Agent emits custom curve with scalar zero")
            try data.write(to: recipe)
            let process = Process(); process.executableURL = URL(fileURLWithPath: path); process.arguments = ["--recipe", recipe.path, "--gpu", "off"]
            try process.run(); process.waitUntilExit(); require(process.terminationStatus == 0, "Mac curve Agent recipe succeeds")
            let nativeImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(output as CFURL, nil)!, 0, nil)!
            let agentImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(agent as CFURL, nil)!, 0, nil)!
            require(nativeImage.bitsPerComponent == 16 && agentImage.bitsPerComponent == 16 &&
                nativeImage.dataProvider!.data! as Data == agentImage.dataProvider!.data! as Data,
                "Mac native and Agent FINAL 16-bit pixels agree exactly")
        } else { print("SKIP: RAWLAB_TEST_CLI unavailable; Agent comparison not run") }
        settings.curveSettings = ToneCurveSettings()
        require(try bytes(settings) == legacy, "returning to legacy clears custom session state")
        require(try bytes(Adjustments()) == baseline, "reset clears the complete curve state")

        var v2 = Adjustments()
        v2.exposureMode = .preview
        v2.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0.1), .init(x: 0.5, y: 0.55), .init(x: 1, y: 0.9)],
            channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.05), .init(x: 1, y: 0.95)])),
            applyToLuminosity: false,
            parametric: ToneCurveParametric(highlights: -10, lights: 15, darks: -5, shadows: 20, splitShadow: 0.2, splitMidtone: 0.5, splitHighlight: 0.8)
        )
        let rgbSamples = v2.curveSettings.sampledPoints(channel: .rgb, count: 256)
        let pointOnlySamples = v2.curveSettings.sampledPoints(channel: .rgb, includeParametric: false, count: 257)
        let parametricOnlySamples = ToneCurveSettings(
            mode: .custom,
            points: ToneCurveShape.identity.points,
            parametric: v2.curveSettings.parametric
        ).sampledPoints(channel: .rgb, includeParametric: true, count: 257)
        let redSamples = v2.curveSettings.sampledPoints(channel: .red, count: 256)
        require(abs(rgbSamples[0].y - 0.1) < 1e-5 && abs(rgbSamples[255].y - 0.9) < 1e-5,
            "v2 RGB sampling reflects unpinned matte-fade endpoints")
        require(abs(pointOnlySamples[128].y - 0.55) < 1e-9 && abs(rgbSamples[128].y - 0.55) > 1e-3,
            "Point-curve canvas sampling isolates control points from active parametric curve")
        require(abs(parametricOnlySamples[0].y - 0.0) < 1e-9 && abs(parametricOnlySamples[256].y - 1.0) < 1e-9 &&
            abs(parametricOnlySamples[64].y - 0.25) > 1e-3,
            "Parametric-curve canvas sampling isolates parametric bands from point-curve endpoints")
        require(abs(redSamples[0].y - 0.05) < 1e-5 && abs(redSamples[255].y - 0.95) < 1e-5,
            "v2 Red channel sampling reflects red unpinned endpoints without parametric")
        let v2RgbBytes = try bytes(v2)
        v2.curveSettings.applyToLuminosity = true
        let v2LumBytes = try bytes(v2)
        require(v2RgbBytes != v2LumBytes, "applyToLuminosity produces distinct chrominance-preserving render")
        if let path = ProcessInfo.processInfo.environment["RAWLAB_TEST_CLI"] {
            let v2Out = directory.appendingPathComponent("v2-native.png")
            let v2Agent = directory.appendingPathComponent("v2-agent.png")
            let v2Recipe = directory.appendingPathComponent("v2-curve.json")
            _ = try engine.render(url, settings: v2, lut: nil, edge: nil, output: v2Out)
            let data = try engine.agentRecipe(url, settings: v2, lut: nil, output: v2Agent)
            let obj = try JSONSerialization.jsonObject(with: data) as! [String: Any]
            require((obj["schema_version"] as? Int) == 17, "v2 Agent emits schema_version 17")
            try data.write(to: v2Recipe)
            let process = Process(); process.executableURL = URL(fileURLWithPath: path); process.arguments = ["--recipe", v2Recipe.path, "--gpu", "off"]
            try process.run(); process.waitUntilExit(); require(process.terminationStatus == 0, "Mac v2 curve Agent recipe succeeds")
            let nativeImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(v2Out as CFURL, nil)!, 0, nil)!
            let agentImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(v2Agent as CFURL, nil)!, 0, nil)!
            require(nativeImage.dataProvider!.data! as Data == agentImage.dataProvider!.data! as Data,
                "Mac v2 native and Agent FINAL 16-bit pixels agree exactly")
        }

        var freeX = Adjustments()
        freeX.exposureMode = .preview
        freeX.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0.2, y: 0.0), .init(x: 0.8, y: 1.0)],
            channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: [.init(x: 0.15, y: 0.05), .init(x: 0.85, y: 0.95)]))
        )
        let freeXSamples = freeX.curveSettings.sampledPoints(channel: .rgb, count: 256)
        require(freeXSamples[0].y == 0.0 && freeXSamples[255].y == 1.0,
            "free-X RGB sampling clamps flat outside [x0, x1]")
        let freeXRedSamples = freeX.curveSettings.sampledPoints(channel: .red, count: 256)
        require(abs(freeXRedSamples[0].y - 0.05) < 1e-5 && abs(freeXRedSamples[255].y - 0.95) < 1e-5,
            "free-X Red channel sampling clamps flat outside [x0, x1]")
        let freeXBytes = try bytes(freeX)
        require(freeXBytes != baseline && freeXBytes != v2RgbBytes, "free-X curve reaches Mac native render")
        if let path = ProcessInfo.processInfo.environment["RAWLAB_TEST_CLI"] {
            let fxOut = directory.appendingPathComponent("freex-native.png")
            let fxAgent = directory.appendingPathComponent("freex-agent.png")
            let fxRecipe = directory.appendingPathComponent("freex-curve.json")
            _ = try engine.render(url, settings: freeX, lut: nil, edge: nil, output: fxOut)
            let data = try engine.agentRecipe(url, settings: freeX, lut: nil, output: fxAgent)
            let obj = try JSONSerialization.jsonObject(with: data) as! [String: Any]
            require((obj["schema_version"] as? Int) == 18, "free-X Agent emits schema_version 18")
            try data.write(to: fxRecipe)
            let process = Process(); process.executableURL = URL(fileURLWithPath: path); process.arguments = ["--recipe", fxRecipe.path, "--gpu", "off"]
            try process.run(); process.waitUntilExit(); require(process.terminationStatus == 0, "Mac free-X Agent recipe succeeds")
            let nativeImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(fxOut as CFURL, nil)!, 0, nil)!
            let agentImage = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(fxAgent as CFURL, nil)!, 0, nil)!
            require(nativeImage.dataProvider!.data! as Data == agentImage.dataProvider!.data! as Data,
                "Mac free-X native and Agent FINAL 16-bit pixels agree exactly")
        }

        // === 新增 1：真实核心 sony2fuji_apply_params_binary 往返与 1 字节 u8 拒绝验证 ===
        try verifyRealCoreRFB1BinaryRoundTrip(width: 16, height: 12, rgba8Pixels: pixels)

        // === 新增 2：260 契约第 6 节采样核对值、示波器 &v3.base 反查与 GPU Auto 回退 / Force 拒绝 ===
        try verifyContractSection6SamplingScopesAndGPUFallback(fixtureURL: url)

        // === 新增 3：Swift 渲染 vs 命令行 sony2fuji 逐字节一致（25 组老曲线 + 22 组新曲线 × 两种总开关状态） ===
        try verifySwiftVsCliPixelParityAcrossSwitchStates(directory: directory, sourceURL: url)
    }

    private static func renderSessionRGBA16(
        session: OpaquePointer,
        rgba8Pixels: [UInt8],
        width: Int,
        height: Int
    ) throws -> Data {
        var opts = sony2fuji_render_options_v1()
        opts.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        opts.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
        opts.input_pixel_format = SONY2FUJI_PIXEL_RGBA8
        opts.input_width = UInt32(width)
        opts.input_height = UInt32(height)
        opts.input_color_space = SONY2FUJI_COLOR_SRGB
        opts.intent = SONY2FUJI_INTENT_FINAL
        opts.size_mode = SONY2FUJI_SIZE_NATIVE
        opts.output_target = SONY2FUJI_TARGET_BUFFER
        opts.output_format = SONY2FUJI_OUTPUT_RGB8

        var outBuf = sony2fuji_buffer()
        let status: sony2fuji_status = rgba8Pixels.withUnsafeBytes { raw in
            opts.input_pixels = raw.baseAddress
            return sony2fuji_session_render_rgba16_with_options(session, &opts, nil, &outBuf)
        }
        require(status == SONY2FUJI_STATUS_OK, "session_render_rgba16_with_options succeeds")
        defer { sony2fuji_release_buffer(&outBuf) }
        return Data(bytes: outBuf.data!, count: outBuf.size_bytes)
    }

    private static func verifyRealCoreRFB1BinaryRoundTrip(
        width: Int,
        height: Int,
        rgba8Pixels: [UInt8]
    ) throws {
        var binSession: OpaquePointer?
        var jsonSession: OpaquePointer?
        require(sony2fuji_session_create(&binSession) == SONY2FUJI_STATUS_OK, "create RFB1 binary session")
        require(sony2fuji_session_create(&jsonSession) == SONY2FUJI_STATUS_OK, "create JSON reference session")
        defer {
            sony2fuji_session_destroy(binSession)
            sony2fuji_session_destroy(jsonSession)
        }
        var gpuOff = sony2fuji_gpu_config(
            version: UInt32(SONY2FUJI_GPU_CONFIG_VERSION),
            struct_size: UInt32(MemoryLayout<sony2fuji_gpu_config>.size),
            mode: SONY2FUJI_GPU_OFF
        )
        _ = sony2fuji_session_set_gpu_config(binSession!, &gpuOff)
        _ = sony2fuji_session_set_gpu_config(jsonSession!, &gpuOff)

        let channel = RFB1SessionChannelState()

        func assertBinaryMatchesJSON(_ adj: Adjustments, label: String) throws {
            let snap = try RFB1Snapshot.sdr(adj, isRaster: true)
            let binStatus = channel.apply(snap) { ptr, len in
                sony2fuji_apply_params_binary(binSession!, ptr, len)
            }
            require(binStatus == SONY2FUJI_STATUS_OK, "RFB1 apply succeeds (\(label))")

            let stateJSON = try adj.sdrSessionStateJSON(isRaster: true)
            let jsonStatus = stateJSON.withCString { cstr in
                sony2fuji_apply_params_json(jsonSession!, cstr)
            }
            require(jsonStatus == SONY2FUJI_STATUS_OK, "JSON apply succeeds (\(label))")

            let binPixels = try renderSessionRGBA16(session: binSession!, rgba8Pixels: rgba8Pixels, width: width, height: height)
            let jsonPixels = try renderSessionRGBA16(session: jsonSession!, rgba8Pixels: rgba8Pixels, width: width, height: height)
            require(binPixels == jsonPixels, "RFB1 binary vs JSON RGBA16 pixels match byte-for-byte (\(label))")
        }

        // 1. 全量快照直接下发带下降段的新曲线 + refine_saturation = 42.5 + 红通道 + 参数曲线
        var hp42 = Adjustments()
        hp42.exposureMode = .sensor
        hp42.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [
                .init(x: 0.0, y: 0.0),
                .init(x: 88.0 / 255.0, y: 188.0 / 255.0),
                .init(x: 168.0 / 255.0, y: 76.0 / 255.0),
                .init(x: 1.0, y: 1.0),
            ],
            channels: ToneCurveChannels(
                red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.25, y: 0.16), .init(x: 0.75, y: 0.84), .init(x: 1, y: 1)])
            ),
            parametric: ToneCurveParametric(highlights: -20, lights: 15, darks: -10, shadows: 25),
            algorithm: .huePreserving,
            refineSaturation: 42.5
        )
        try assertBinaryMatchesJSON(hp42, label: "full-snapshot-hp-42.5")

        // 2. 增量补丁：refine_saturation 42.5 -> 100 -> 0 -> 切回旧算法 per_channel -> 再切回 hue_preserving (65)
        var hp100 = hp42
        hp100.curveSettings.refineSaturation = 100
        try assertBinaryMatchesJSON(hp100, label: "patch-refine-42.5-to-100")

        var hp0 = hp42
        hp0.curveSettings.refineSaturation = 0
        try assertBinaryMatchesJSON(hp0, label: "patch-refine-100-to-0")

        var legacyPC = Adjustments()
        legacyPC.exposureMode = .sensor
        legacyPC.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.25, y: 0.18), .init(x: 0.75, y: 0.82), .init(x: 1, y: 1)],
            algorithm: .perChannel
        )
        try assertBinaryMatchesJSON(legacyPC, label: "patch-hp-to-per_channel")

        var hp65 = hp42
        hp65.curveSettings.refineSaturation = 65
        try assertBinaryMatchesJSON(hp65, label: "patch-per_channel-to-hp-65")

        // 3. 构造把 0x0210 写成 1 字节 u8 的错误帧，真实核心 sony2fuji_apply_params_binary 必须拒绝返回 INVALID_ARGUMENT
        var badU8Frame = Data([0x52, 0x46, 0x42, 0x31]) // "RFB1"
        badU8Frame.append(contentsOf: [1, 0])           // version = 1
        badU8Frame.append(contentsOf: [1, 0])           // op = incrementalPatch (1), mode = sdr (0)
        badU8Frame.append(contentsOf: [1, 0, 0, 0])     // recordCount = 1
        badU8Frame.append(contentsOf: [9, 0, 0, 0])     // payloadLen = 8 header + 1 byte
        badU8Frame.append(contentsOf: [0x10, 0x02])     // tag = 0x0210 (CurveAlgorithm)
        badU8Frame.append(1)                            // valueType = u32 (1)
        badU8Frame.append(0)                            // flags = 0
        badU8Frame.append(contentsOf: [1, 0, 0, 0])     // valueLen = 1 (illegal 1-byte u8!)
        badU8Frame.append(1)                            // 1-byte payload
        let rejectStatus = badU8Frame.withUnsafeBytes { raw in
            sony2fuji_apply_params_binary(binSession!, raw.baseAddress!.assumingMemoryBound(to: UInt8.self), raw.count)
        }
        require(rejectStatus == SONY2FUJI_STATUS_INVALID_ARGUMENT,
            "sony2fuji_apply_params_binary rejects 1-byte 0x0210 tag with INVALID_ARGUMENT")
    }

    private static func verifyContractSection6SamplingScopesAndGPUFallback(fixtureURL: URL) throws {
        // 1. 契约第 6 节自然样条核对：先升后降 (0,0),(88,188),(168,76),(255,255)
        let nonMono = ToneCurveSettings(
            mode: .custom,
            points: [
                .init(x: 0.0, y: 0.0),
                .init(x: 88.0 / 255.0, y: 188.0 / 255.0),
                .init(x: 168.0 / 255.0, y: 76.0 / 255.0),
                .init(x: 1.0, y: 1.0),
            ],
            algorithm: .huePreserving
        )
        let samples201 = nonMono.sampledPoints(channel: .rgb, includeParametric: false, count: 201)
        let expectedNonMono: [(Int, Double)] = [
            (40, 0.588286), (70, 0.735592), (100, 0.522635), (130, 0.301641), (160, 0.432600),
        ]
        for (idx, expY) in expectedNonMono {
            require(abs(samples201[idx].y - expY) <= 1e-5, "Section 6 non-monotone spline at idx=\(idx) matches within 1e-5")
        }

        // 两端内移 (20,28),(128,128),(235,224)
        let inward = ToneCurveSettings(
            mode: .custom,
            points: [
                .init(x: 20.0 / 255.0, y: 28.0 / 255.0),
                .init(x: 128.0 / 255.0, y: 128.0 / 255.0),
                .init(x: 235.0 / 255.0, y: 224.0 / 255.0),
            ],
            algorithm: .huePreserving
        )
        let inwardSamples = inward.sampledPoints(channel: .rgb, includeParametric: false, count: 201)
        let expectedInward: [(Int, Double)] = [
            (10, 0.109804), (40, 0.223172), (100, 0.500173), (160, 0.770157), (190, 0.878431),
        ]
        for (idx, expY) in expectedInward {
            require(abs(inwardSamples[idx].y - expY) <= 1e-5, "Section 6 inward-endpoint spline at idx=\(idx) matches within 1e-5")
        }

        // 参数曲线核对值（误差 <= 1e-5）
        let paramCases: [(ToneCurveParametric, Double, Double)] = [
            (.init(shadows: -100), 0.25, 0.1433536),
            (.init(darks: 50), 0.375, 0.4674014),
            (.init(lights: 50), 0.72, 0.8584697),
            (.init(highlights: -100), 0.75, 0.6288354),
            (.init(lights: 75, darks: -75), 0.25, 0.1050250),
            (.init(lights: 75, darks: -75), 0.50, 0.5000503),
            (.init(lights: 75, darks: -75), 0.75, 0.9116761),
            (.init(darks: 50, splitShadow: 0.15, splitMidtone: 0.38, splitHighlight: 0.85), 0.25, 0.3251604),
            (.init(lights: 50, splitShadow: 0.15, splitMidtone: 0.38, splitHighlight: 0.85), 0.70, 0.8794902),
        ]
        for (p, x, expY) in paramCases {
            let actualY = ToneCurveSettings(parametric: p, algorithm: .huePreserving).sampledParametricValue(at: x)
            require(abs(actualY - expY) <= 1e-5, "Section 6 parametric x=\(x) expected=\(expY) actual=\(actualY)")
        }

        // 2. ScopesBridge.projectRGB 传 &v3.base 支持下降曲线正向与反求
        let probeIn = ScopesBridge.projectRGB(r: 0.35, g: 0.35, b: 0.35, toneCurve: nonMono, sampleMode: .sampleIsInput)
        require(probeIn != nil && abs(probeIn!.toneCurvePoints[0].y - 0.735592) <= 1e-4,
            "ScopesBridge.projectRGB sampleIsInput evaluates v3 hue_preserving spline")
        let probeOut = ScopesBridge.projectRGB(r: 0.50, g: 0.50, b: 0.50, toneCurve: nonMono, sampleMode: .sampleIsOutput)
        require(probeOut != nil, "ScopesBridge.projectRGB sampleIsOutput succeeds on non-monotone v3 curve")
        let checkInvY = nonMono.sampledPointCurveValue(at: probeOut!.toneCurvePoints[0].x)
        require(abs(checkInvY - probeOut!.toneCurvePoints[0].y) <= 1e-4,
            "ScopesBridge.projectRGB sampleIsOutput inverse satisfies f(x) == y")

        // 3. GPU Auto 自动回退 CPU 与 CPU 输出一致；GPU Force 干净报错不崩溃
        var hpAdj = Adjustments()
        hpAdj.exposureMode = .sensor
        hpAdj.curveSettings = nonMono
        let cpuEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let autoEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
        let cpuData = try cpuEngine.render(fixtureURL, settings: hpAdj, lut: nil, edge: nil)!.image.dataProvider!.data! as Data
        let autoData = try autoEngine.render(fixtureURL, settings: hpAdj, lut: nil, edge: nil)!.image.dataProvider!.data! as Data
        require(cpuData == autoData && autoEngine.lastBackend == SONY2FUJI_BACKEND_CPU,
            "GPU Auto falls back to CPU cleanly and matches CPU pixels byte-for-byte")
        let forceEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_FORCE)
        var forceFailedCleanly = false
        do {
            _ = try forceEngine.render(fixtureURL, settings: hpAdj, lut: nil, edge: nil)
        } catch {
            forceFailedCleanly = true
        }
        require(forceFailedCleanly, "GPU Force fails cleanly on hue_preserving curve")

        // 4. 真实核心 SQLite edits.db 快照 schema_version: 30 创建与读回
        RawLabNativeBootstrap.registerAll()
        let snapDir = fixtureURL.deletingLastPathComponent().appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: snapDir, withIntermediateDirectories: true)
        let macStore = try MacEditPersistence(directory: snapDir)
        var snapAdj = hpAdj
        snapAdj.curveSettings.refineSaturation = 55
        let snapState = MacPhotoEditState(settings: snapAdj, filmID: "")
        try macStore.save(fixtureURL, state: snapState)
        let photoKey = fixtureURL.resolvingSymlinksInPath().standardizedFileURL.path
        let snapVer = EditSnapshotEntry.recommendedSchemaVersion(for: snapState, rendition: .sdr, defaultVersion: 23)
        let snapPayload = try EditSnapshotEntry.encodeCanonicalPayload(snapState, rendition: .sdr)
        let snapCreated = try macStore.createSnapshot(for: photoKey, rendition: .sdr, name: "v30-hp", schemaVersion: snapVer, payloadData: snapPayload)
        let snapListed = try macStore.listSnapshots(for: photoKey, rendition: .sdr)
        let decodedSnapCurve = try snapListed.snapshots.first?.decodeState(flavor: .mac).settings.curveSettings
        require(snapCreated.schemaVersion == 30 && snapListed.snapshots.count == 1 && snapListed.quarantined.isEmpty &&
                decodedSnapCurve == snapAdj.curveSettings,
            "Real SQLite CoreEditStore persists and lists v30 hue_preserving snapshot lossless")
    }

    private static func verifySwiftVsCliPixelParityAcrossSwitchStates(
        directory: URL,
        sourceURL: URL
    ) throws {
        guard let cliPath = ProcessInfo.processInfo.environment["RAWLAB_TEST_CLI"],
              FileManager.default.isExecutableFile(atPath: cliPath) else {
            print("SKIP: RAWLAB_TEST_CLI unavailable; 47-curve CLI parity matrix skipped")
            return
        }

        // 25 组老曲线（260 的 5 种老曲线形态 × 处理版本 1..5）
        let legacyShapes: [(String, Double, ToneCurveSettings)] = [
            ("pc_white", 0.0, ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.25, y: 0.18), .init(x: 0.75, y: 0.84), .init(x: 1, y: 1)]
            )),
            ("pc_rgb_channels", 0.0, ToneCurveSettings(
                channels: ToneCurveChannels(
                    red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.62), .init(x: 1, y: 1)]),
                    green: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.48), .init(x: 1, y: 1)]),
                    blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.38), .init(x: 1, y: 1)])
                )
            )),
            ("pc_parametric", 0.0, ToneCurveSettings(
                parametric: ToneCurveParametric(
                    highlights: -20, lights: 25, darks: -15, shadows: 30,
                    splitShadow: 0.20, splitMidtone: 0.50, splitHighlight: 0.80
                )
            )),
            ("pc_scurve", 0.45, ToneCurveSettings()),
            ("pc_luminosity", 0.0, ToneCurveSettings(
                mode: .custom,
                points: [.init(x: 0, y: 0), .init(x: 0.3, y: 0.15), .init(x: 0.7, y: 0.88), .init(x: 1, y: 1)],
                applyToLuminosity: true
            )),
        ]

        // 22 组多样化新曲线（覆盖下降段、内移端点、反相、优化饱和度 0/25/50/60/100、R/G/B 通道、参数四段与移分割点、处理版本 1..5）
        let steepS: [ToneCurvePoint] = [
            .init(x: 0, y: 0), .init(x: 64.0 / 255.0, y: 22.0 / 255.0),
            .init(x: 128.0 / 255.0, y: 128.0 / 255.0), .init(x: 192.0 / 255.0, y: 234.0 / 255.0), .init(x: 1, y: 1),
        ]
        let nonMonoPts: [ToneCurvePoint] = [
            .init(x: 0, y: 0), .init(x: 88.0 / 255.0, y: 188.0 / 255.0),
            .init(x: 168.0 / 255.0, y: 76.0 / 255.0), .init(x: 1, y: 1),
        ]
        let inwardPts: [ToneCurvePoint] = [
            .init(x: 20.0 / 255.0, y: 28.0 / 255.0), .init(x: 128.0 / 255.0, y: 128.0 / 255.0), .init(x: 235.0 / 255.0, y: 224.0 / 255.0),
        ]
        let newSpecs: [(String, Int, ToneCurveSettings)] = [
            ("hp01_steep_rs100_v1", 1, ToneCurveSettings(mode: .custom, points: steepS, algorithm: .huePreserving, refineSaturation: 100)),
            ("hp02_steep_rs60_v2", 2, ToneCurveSettings(mode: .custom, points: steepS, algorithm: .huePreserving, refineSaturation: 60)),
            ("hp03_steep_rs50_v3", 3, ToneCurveSettings(mode: .custom, points: steepS, algorithm: .huePreserving, refineSaturation: 50)),
            ("hp04_steep_rs25_v4", 4, ToneCurveSettings(mode: .custom, points: steepS, algorithm: .huePreserving, refineSaturation: 25)),
            ("hp05_steep_rs0_v5", 5, ToneCurveSettings(mode: .custom, points: steepS, algorithm: .huePreserving, refineSaturation: 0)),
            ("hp06_nonmono_rs100_v5", 5, ToneCurveSettings(mode: .custom, points: nonMonoPts, algorithm: .huePreserving, refineSaturation: 100)),
            ("hp07_nonmono_rs60_v4", 4, ToneCurveSettings(mode: .custom, points: nonMonoPts, algorithm: .huePreserving, refineSaturation: 60)),
            ("hp08_nonmono_rs0_v3", 3, ToneCurveSettings(mode: .custom, points: nonMonoPts, algorithm: .huePreserving, refineSaturation: 0)),
            ("hp09_inward_rs75_v5", 5, ToneCurveSettings(mode: .custom, points: inwardPts, algorithm: .huePreserving, refineSaturation: 75)),
            ("hp10_invert2_rs40_v5", 5, ToneCurveSettings(mode: .custom, points: [.init(x: 0, y: 1), .init(x: 1, y: 0)], algorithm: .huePreserving, refineSaturation: 40)),
            ("hp11_medium_preset_v5", 5, ToneCurveSettings(mode: .custom, points: ToneCurvePointPreset.mediumContrastShape.points, algorithm: .huePreserving, refineSaturation: 80)),
            ("hp12_strong_preset_v5", 5, ToneCurveSettings(mode: .custom, points: ToneCurvePointPreset.strongContrastShape.points, algorithm: .huePreserving, refineSaturation: 35)),
            ("hp13_red_only_v5", 5, ToneCurveSettings(channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: nonMonoPts)), algorithm: .huePreserving)),
            ("hp14_green_only_v4", 4, ToneCurveSettings(channels: ToneCurveChannels(green: ToneCurveShape(mode: .custom, points: inwardPts)), algorithm: .huePreserving)),
            ("hp15_blue_only_v3", 3, ToneCurveSettings(channels: ToneCurveChannels(blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.8), .init(x: 1, y: 0.2)])), algorithm: .huePreserving)),
            ("hp16_rgb_all3_v5", 5, ToneCurveSettings(channels: ToneCurveChannels(
                red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)]),
                green: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.42), .init(x: 1, y: 1)]),
                blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.1), .init(x: 0.6, y: 0.35), .init(x: 1, y: 0.9)])
            ), algorithm: .huePreserving)),
            ("hp17_param_shadows_v5", 5, ToneCurveSettings(parametric: .init(shadows: -65), algorithm: .huePreserving)),
            ("hp18_param_darks_v4", 4, ToneCurveSettings(parametric: .init(darks: 55), algorithm: .huePreserving)),
            ("hp19_param_lights_v3", 3, ToneCurveSettings(parametric: .init(lights: 60), algorithm: .huePreserving)),
            ("hp20_param_highlights_v2", 2, ToneCurveSettings(parametric: .init(highlights: -70), algorithm: .huePreserving)),
            ("hp21_param_splits_v1", 1, ToneCurveSettings(parametric: .init(highlights: -30, lights: 45, darks: -40, shadows: 25, splitShadow: 0.15, splitMidtone: 0.38, splitHighlight: 0.85), algorithm: .huePreserving)),
            ("hp22_full_composite_v5", 5, ToneCurveSettings(
                mode: .custom,
                points: nonMonoPts,
                channels: ToneCurveChannels(
                    red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.05), .init(x: 0.5, y: 0.58), .init(x: 1, y: 0.95)]),
                    blue: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.02), .init(x: 0.5, y: 0.44), .init(x: 1, y: 0.98)])
                ),
                parametric: .init(highlights: -15, lights: 25, darks: -20, shadows: 30, splitShadow: 0.20, splitMidtone: 0.52, splitHighlight: 0.78),
                algorithm: .huePreserving,
                refineSaturation: 48
            )),
        ]

        let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let parityDir = directory.appendingPathComponent("parity", isDirectory: true)
        try FileManager.default.createDirectory(at: parityDir, withIntermediateDirectories: true)

        func runOneCase(id: String, settings: Adjustments) throws -> Data {
            let nativeOut = parityDir.appendingPathComponent("\(id)-native.png")
            let cliOut = parityDir.appendingPathComponent("\(id)-cli.png")
            let recipeFile = parityDir.appendingPathComponent("\(id).json")
            _ = try engine.render(sourceURL, settings: settings, lut: nil, edge: nil, output: nativeOut)
            let recipeData = try engine.agentRecipe(sourceURL, settings: settings, lut: nil, output: cliOut)
            try recipeData.write(to: recipeFile)
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: cliPath)
            proc.arguments = ["--recipe", recipeFile.path, "--gpu", "off"]
            try proc.run()
            proc.waitUntilExit()
            guard proc.terminationStatus == 0 else {
                fatalError("CLI failed for \(id) with status \(proc.terminationStatus)")
            }
            let nativeImg = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(nativeOut as CFURL, nil)!, 0, nil)!
            let cliImg = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(cliOut as CFURL, nil)!, 0, nil)!
            let nativeBytes = nativeImg.dataProvider!.data! as Data
            let cliBytes = cliImg.dataProvider!.data! as Data
            guard nativeImg.bitsPerComponent == 16, cliImg.bitsPerComponent == 16, nativeBytes == cliBytes else {
                fatalError("16-bit pixel mismatch between Swift RenderEngine and CLI for \(id)")
            }
            try? FileManager.default.removeItem(at: nativeOut)
            try? FileManager.default.removeItem(at: cliOut)
            try? FileManager.default.removeItem(at: recipeFile)
            return nativeBytes
        }

        let processingByVersion: [Int: ProcessingIdentity] = [1: .legacy, 2: .c5, 3: .v3, 4: .v4, 5: .v5]
        var legacySwitch0Pixels: [String: Data] = [:]
        var newSwitch0Pixels: [String: Data] = [:]

        for (swIdx, swAlgo) in [ToneCurveAlgorithm.perChannel, .huePreserving].enumerated() {
            try RawLabCoreBackends.withDefaultNewToneCurveAlgorithm(swAlgo) {
                for pv in 1...5 {
                    for (name, sCurve, curve) in legacyShapes {
                        var adj = Adjustments()
                        adj.processing = processingByVersion[pv]!
                        adj.exposureMode = .sensor
                        adj.contrast = 1.15
                        adj.toneCurve = sCurve
                        adj.curveSettings = curve
                        let caseKey = "legacy_v\(pv)_\(name)"
                        let rendered = try runOneCase(id: "\(caseKey)_sw\(swIdx)", settings: adj)
                        if swIdx == 0 {
                            legacySwitch0Pixels[caseKey] = rendered
                        } else {
                            guard legacySwitch0Pixels[caseKey] == rendered else {
                                fatalError("Legacy curve \(caseKey) changed pixels when switch=1")
                            }
                        }
                    }
                }

                for (name, pv, curve) in newSpecs {
                    var adj = Adjustments()
                    adj.processing = processingByVersion[pv]!
                    adj.exposureMode = .sensor
                    adj.contrast = 1.20
                    adj.curveSettings = curve
                    let rendered = try runOneCase(id: "\(name)_sw\(swIdx)", settings: adj)
                    if swIdx == 0 {
                        newSwitch0Pixels[name] = rendered
                    } else {
                        guard newSwitch0Pixels[name] == rendered else {
                            fatalError("Explicit hue_preserving curve \(name) differed across switch state")
                        }
                    }
                }
            }
        }
        require(legacySwitch0Pixels.count == 25 && newSwitch0Pixels.count == 22,
            "25 legacy curves + 22 hue_preserving curves matched CLI 16-bit pixels byte-for-byte across both switch states")
    }
}
