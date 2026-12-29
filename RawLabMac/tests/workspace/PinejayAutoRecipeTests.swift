import Foundation
import RawLabKit

/// 第三步第三件事：接着松鸦的自动修图往下修（Groups 43–46）。
enum PinejayAutoRecipeTests {
    @MainActor
    static func runAll(root: URL) async throws {
        try testMapping()
        print("PASS: 43. 自动修图参数换算：数值和正负号对，认不出的留着，处理方式不对或越界的不套用")
        try await testLookingDoesNotCreateEdit(root: root)
        print("PASS: 44. 只看不改、选从原图开始都不产生编辑；已经手动修过的不问")
        try await testContinueIsOneUndoableEdit(root: root)
        print("PASS: 45. 接着修算一次能撤销的修改，之后按普通编辑同步，认不出的参数原样带上")
        try await testUnsupportedRecipeLeavesPhotoUntouched(root: root)
        print("PASS: 46. 不支持的自动修图不套用并说明；用户先动了手就以用户的为准")
    }

    private static func recipe(_ edits: [String: Any], version: Int = 4, extra: [String: Any] = [:]) -> [String: Any] {
        [
            "schema_version": 29, "processing": ["family": "rawlab", "version": version, "quality": "standard"],
            "input": ["path": "/照片/IMG_0012.DNG", "type": "raw"], "edits": edits
        ].merging(extra) { $1 }
    }

    private static func parse(_ recipe: [String: Any], canUseAI: Bool = false) -> PinejayAutoRecipe? {
        PinejayAutoRecipe(json: PinejayEditCodec.parseJSONObjectString(recipe)!, base: Adjustments(), canUseAI: canUseAI)
    }

    private static let full: [String: Any] = [
        "exposure": ["mode": "preview_display", "ev": 0.15],
        "white_balance": ["mode": "temperature", "temperature_kelvin": 5200, "tint": -6],
        "tone": ["highlights": 0.06, "shadows": 0.12, "black_point": -0.19, "white_point": 0.07],
        "color": ["vibrance": 0.11]
    ]

    // MARK: - 43

    static func testMapping() throws {
        var expected = Adjustments()
        expected.exposureMode = .previewDisplay
        expected.exposure = 0.15
        expected.whiteBalanceMode = .custom
        expected.temperature = 5200
        expected.tint = -6
        // 命令行的 recipe 和编辑器内部都是正值压暗高光
        expected.highlights = 0.06
        expected.shadows = 0.12
        expected.blackPoint = -19
        expected.whitePoint = 7
        expected.vibrance = 11
        let parsed = parse(recipe(full))
        try check(parsed?.settings == expected, "整份参数换算，得到 \(String(describing: parsed?.settings))")
        try check(parsed?.unknownSlicesJSON == nil, "都认得出就没有剩下的，路径和版本号不算")
        try check(parse(recipe(["exposure": ["mode": "preview", "ev": 0.2]]))?.settings.exposureMode == .preview, "旧的自动修图照原来的亮度算法")

        try testFullLookMapping()

        let x3f = parse(recipe(["exposure": ["mode": "preview", "ev": 0.2]], version: 3, extra: ["x3f_mode": "normal-v1"]))
        try check(x3f?.settings.x3fMode == .normal && x3f?.settings.exposure == 0.2, "X3F 用正常显影")

        let partly = parse(recipe([
            "exposure": ["mode": "preview", "ev": 0.2, "rolloff": 0.5], "clarity_v9": ["amount": 3], "tone": ["shadows": 0.1]
        ], extra: ["future": "x"]))
        try check(partly?.settings.exposure == 0.2 && partly?.settings.shadows == 0.1, "认得出的照样套用")
        let kept = PinejayEditCodec.parseJSONObjectDict(partly?.unknownSlicesJSON)?["auto_recipe"] as? NSDictionary
        try check(kept == ["future": "x", "edits": ["exposure": ["rolloff": 0.5], "clarity_v9": ["amount": 3]]] as NSDictionary,
                  "认不出的原样留着，得到 \(String(describing: kept))")

        try check(parse(recipe(full, version: 5)) == nil, "处理版本不同，不能套用")
        try check(parse(recipe(full, extra: ["required_features": ["新效果"]])) == nil, "有必需的新效果，不能套用")
        try check(parse(recipe(["exposure": ["mode": "preview", "ev": 40]])) == nil, "数值越界，不能套用")
        try check(parse(recipe(["clarity_v9": ["amount": 3]])) == nil, "一项都认不出，不能套用")
    }

    /// 看图调色留下的参数比 `--auto-adjust` 多：少套一项，接着修时画面就和松鸦里不一样。
    private static func testFullLookMapping() throws {
        var edits = full
        edits["tone"] = ["contrast": 1.26, "highlights": 0.2]
        edits["effects"] = ["dehaze": 0.07]
        edits["geometry"] = ["straighten_degrees": -1.77]
        edits["lens_correction"] = ["distortion": true, "tca": true]
        edits["denoise"] = ["chroma_mode": 1, "wavelet": ["enabled": true, "chroma": 30]]
        let ai = ["ai_denoise_mode": "quality"]

        let parsed = parse(recipe(edits, extra: ai), canUseAI: true)
        let settings = parsed?.settings
        try check(settings?.contrast == 1.26 && settings?.highlights == 0.2 && settings?.dehaze == 7, "对比度原样，去雾换成百分数")
        try check(settings?.geometry == GeometrySettings(straightenDegrees: -1.77), "只转正，不裁不翻")
        try check(settings?.lensCorrection?.distortion == true && settings?.lensCorrection?.tca == true
                  && settings?.lensCorrection?.vignetting == false, "镜头校正只开写了的两项")
        try check(settings?.chromaNoiseReduction == 1
                  && settings?.waveletNoiseReduction == WaveletDenoiseSettings(enabled: true, chroma: 30), "降噪没写的项用默认值")
        try check(settings?.aiDenoiseEnabled == true && settings?.aiDenoiseMode == .quality && settings?.aiDenoiseStrength == 100, "AI 降噪")
        try check(parsed?.unknownSlicesJSON == nil, "全都认得出，得到 \(String(describing: parsed?.unknownSlicesJSON))")

        let withoutAI = parse(recipe(edits, extra: ai))
        try check(withoutAI?.settings.aiDenoiseEnabled == false && withoutAI?.settings.waveletNoiseReduction.enabled == true, "跑不了 AI 就只用普通降噪")
        let kept = PinejayEditCodec.parseJSONObjectDict(withoutAI?.unknownSlicesJSON)?["auto_recipe"] as? NSDictionary
        try check(kept == ai as NSDictionary, "没套用的 AI 降噪要留着，才会告诉用户画面不完全一样，得到 \(String(describing: kept))")

        try check(parse(recipe(["geometry": ["straighten_degrees": 80]])) == nil, "转正角度越界，不能套用")
        try check(parse(recipe(["denoise": ["chroma_mode": 9]])) == nil, "降噪档位越界，不能套用")
    }

    // MARK: - 夹具

    /// 用 JPEG 代替 RAW 走流程：这里只看编辑怎么产生和同步，画面由真 RAW 另外对过。
    @MainActor
    private static func setUp(_ name: String, recipe: [String: Any], root: URL) async throws
        -> (FakePinejay, PinejayRenderTests.Device, FakePinejay.Photo, FakePinejay.Photo) {
        let fake = FakePinejay(host: "pinejay-\(name).test", libraryID: "lib-\(name)", root: root)
        let first = try fake.addPhoto(1, bytes: try PinejayRenderTests.photo(90)), second = try fake.addPhoto(2, bytes: try PinejayRenderTests.photo(140))
        fake.write { $0.autoRecipes[first.fingerprint] = recipe }
        let mac = try PinejayRenderTests.device(fake, root, spy: .init())
        return (fake, mac, first, second)
    }

    private static let simple: [String: Any] = ["exposure": ["ev": 0.35], "tone": ["shadows": 0.2]]

    // MARK: - 44

    @MainActor
    static func testLookingDoesNotCreateEdit(root: URL) async throws {
        let (fake, mac, first, second) = try await setUp("auto44", recipe: recipe(simple), root: root)
        defer { fake.close() }
        let c = mac.controller
        try await mac.open(fake.item(first))
        try check(c.autoRecipePrompt?.fingerprint == first.fingerprint, "自动修过、没手动修过的要问一句")
        let untouched = mac.model.settings
        try await mac.open(fake.item(second))
        try check(c.autoRecipePrompt == nil, "没有自动修图的不问")
        try await mac.open(fake.item(first))
        try check(c.autoRecipePrompt != nil && mac.model.settings == untouched, "回来还问，画面仍是原图")
        c.declineAutoRecipe()
        try await mac.open(fake.item(second))
        try await mac.open(fake.item(first))
        try check(c.autoRecipePrompt == nil, "选了从原图开始，这次运行里不再问")
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(fake.version(of: first) == 0 && c.pendingSyncCount == 0, "只看不改不能产生编辑")
        try check(try mac.model.editStore?.readState(for: mac.model.file!).state == nil, "本机编辑库里也没有")

        try await mac.edit(exposure: 0.1)
        try await mac.open(fake.item(second))
        let other = try PinejayRenderTests.device(fake, root, spy: .init())
        try await other.open(fake.item(first))
        try check(other.controller.autoRecipePrompt == nil && other.model.settings.exposure == 0.1, "手动修过的不问")
        mac.quit(); other.quit()
    }

    // MARK: - 45

    @MainActor
    static func testContinueIsOneUndoableEdit(root: URL) async throws {
        var edits = simple
        edits["clarity_v9"] = ["amount": 3]
        let (fake, mac, first, _) = try await setUp("auto45", recipe: recipe(edits), root: root)
        defer { fake.close() }
        let c = mac.controller
        try await mac.open(fake.item(first))
        let untouched = mac.model.settings
        c.acceptAutoRecipe(in: mac.model)
        try check(mac.model.settings.exposure == 0.35 && mac.model.settings.shadows == 0.2 && c.autoRecipePrompt == nil, "套用了自动修图")
        try check(c.noticeBanner?.kind == .autoRecipe, "有认不出的参数要告诉用户")
        try await PinejayRenderTests.eventually("按普通编辑同步") { c.pendingSyncCount == 0 && fake.version(of: first) == 1 }
        let stored = fake.read { $0.edits[first.fingerprint] }
        try check(((stored?.state as? [String: Any])?["settings"] as? [String: Any])?["exposure"] as? Double == 0.35, "松鸦收到的是套用后的编辑")
        let kept = (stored?.unknown as? [String: Any])?["auto_recipe"] as? NSDictionary
        try check(kept == ["edits": ["clarity_v9": ["amount": 3]]] as NSDictionary, "认不出的参数原样带上，得到 \(String(describing: kept))")

        // 接着往下修，原先认不出的还在
        try await mac.edit(exposure: 0.6)
        try check(fake.read { ($0.edits[first.fingerprint]?.unknown as? [String: Any])?["auto_recipe"] } != nil, "接着改也不能丢")
        mac.model.undoAdjustment()
        try check(mac.model.settings.exposure == 0.35, "先撤回后来的修改")
        mac.model.undoAdjustment()
        try check(mac.model.settings == untouched, "再撤销一次就回到原图")
        try await PinejayRenderTests.eventually("撤销也同步") { c.pendingSyncCount == 0 && fake.read { $0.edits[first.fingerprint]?.cleared } == true }
        mac.quit()
    }

    // MARK: - 46

    @MainActor
    static func testUnsupportedRecipeLeavesPhotoUntouched(root: URL) async throws {
        let (fake, mac, first, second) = try await setUp("auto46", recipe: recipe(simple, version: 9), root: root)
        defer { fake.close() }
        let c = mac.controller
        try await mac.open(fake.item(first))
        let untouched = mac.model.settings
        c.acceptAutoRecipe(in: mac.model)
        try check(mac.model.settings == untouched && c.noticeBanner?.kind == .autoRecipe && c.autoRecipePrompt == nil, "不套用，说明原因")
        try await Task.sleep(nanoseconds: 200_000_000)
        try check(fake.version(of: first) == 0 && c.pendingSyncCount == 0, "不产生编辑")

        fake.write { $0.autoRecipes[second.fingerprint] = recipe(simple) }
        try await mac.open(fake.item(second))
        try check(c.autoRecipePrompt != nil, "要问一句")
        mac.model.settings.exposure = -0.4
        c.acceptAutoRecipe(in: mac.model)
        try check(mac.model.settings.exposure == -0.4 && mac.model.settings.shadows == 0 && c.autoRecipePrompt == nil, "用户先动了手，以用户的为准")
        mac.quit()
    }
}
