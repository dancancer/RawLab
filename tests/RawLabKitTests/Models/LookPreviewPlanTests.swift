import XCTest
@testable import RawLabKit

final class LookPreviewPlanTests: XCTestCase {
    func testFilmKeyTracksUserAdjustmentsAndIgnoresSelectedFilm() {
        var base = Adjustments()
        base.exposureMode = .preview
        base.whiteBalanceMode = .camera
        let initialKey = LookPreviewPlan.makeFilmKey(
            sourceID: "photo-a.ARW#1",
            settings: base,
            isRaw: true,
            analogAvailable: true
        )
        XCTAssertNotNil(initialKey)

        // 缺失来源或处于 HDR 编辑模式时返回 nil
        XCTAssertNil(LookPreviewPlan.makeFilmKey(sourceID: nil, settings: base, isRaw: true))
        XCTAssertNil(LookPreviewPlan.makeFilmKey(sourceID: "", settings: base, isRaw: true))
        var hdrEditing = base
        var hdrOn = HDRSettings()
        hdrOn.mode = .hdr
        hdrEditing.hdr = hdrOn
        XCTAssertNil(LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: hdrEditing, isRaw: true))

        // HDR 照片切到 SDR 模式后应正常生成键
        var hdrInSDR = base
        var hdrOff = HDRSettings()
        hdrOff.mode = .sdr
        hdrInSDR.hdr = hdrOff
        XCTAssertEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: hdrInSDR, isRaw: true),
            initialKey
        )

        // 只切换当前选中的 LUT（lutID）不应让胶片小图缓存失效
        var switchedFilm = base
        switchedFilm.lutID = "builtin:PROVIA.cube"
        XCTAssertEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: switchedFilm, isRaw: true),
            initialKey
        )

        // 换照片必须作废
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-b.ARW#2", settings: base, isRaw: true),
            initialKey
        )

        // 曝光、白平衡、裁切方向、镜头、蒙版、外观强度、Analog 可用性改变时，键必须变化
        var exposureChanged = base
        exposureChanged.exposure = 0.45
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: exposureChanged, isRaw: true),
            initialKey
        )

        var wbChanged = base
        wbChanged.whiteBalanceMode = .custom
        wbChanged.temperature = 5200
        wbChanged.tint = 9
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: wbChanged, isRaw: true),
            initialKey
        )

        var geometryChanged = base
        geometryChanged.geometry = GeometrySettings(quarterTurns: 1)
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: geometryChanged, isRaw: true),
            initialKey
        )

        var masked = base
        masked.localMasks = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "mask-1", name: "Sky")])
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: masked, isRaw: true),
            initialKey
        )

        var strengthChanged = base
        strengthChanged.strength = 0.6
        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: strengthChanged, isRaw: true),
            initialKey
        )

        XCTAssertNotEqual(
            LookPreviewPlan.makeFilmKey(sourceID: "photo-a.ARW#1", settings: base, isRaw: true, analogAvailable: false),
            initialKey
        )

        // 切出大师配方后，胶片预览参数与点选胶片后保持一致（含原强度与蒙版）
        var withRecipe = base
        withRecipe.exposure = 0.3
        withRecipe.localMasks = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "m1", name: "Subject")])
        _ = withRecipe.applyMasterRecipe(.hamadaDaylightV2, fromOriginal: false, isRaw: true)
        withRecipe.strength = 0.7
        let preview = LookPreviewPlan.filmPreviewSettings(from: withRecipe, isRaw: true, analogAvailable: true)
        XCTAssertNil(preview.masterRecipeID)
        XCTAssertNil(preview.recipeOverlay)
        XCTAssertNil(preview.lutID)
        XCTAssertEqual(preview.exposure, 0.3, accuracy: 1e-6)
        XCTAssertEqual(preview.strength, 0.7, accuracy: 1e-6)
        XCTAssertEqual(preview.localMasks, withRecipe.localMasks)
    }

    func testPrioritizedFilmWindowOrdersVisibleBeforeNearbyAndDropsOffscreen() {
        let ordered = (0..<40).map { "film-\($0)" }
        // 什么都不可见时不算
        let empty = LookPreviewPlan.prioritizedFilmWindow(ordered: ordered, visible: [], neighborPadding: 6)
        XCTAssertTrue(empty.visible.isEmpty && empty.nearby.isEmpty)

        // 第 10..15 项可见，邻近扩展 6 项 -> 只算 4..21，0..3 与 22..39 不进队列
        let visibleSet = Set((10...15).map { "film-\($0)" })
        let window = LookPreviewPlan.prioritizedFilmWindow(ordered: ordered, visible: visibleSet, neighborPadding: 6)
        XCTAssertEqual(window.visible, (10...15).map { "film-\($0)" })
        XCTAssertEqual(window.nearby.count, 12)
        // 紧邻可见区下方一项优先于上方同距离一项，且所有邻近项都比远处项靠前
        XCTAssertEqual(window.nearby.first, "film-16")
        XCTAssertEqual(window.nearby[1], "film-9")
        let allQueued = Set(window.visible + window.nearby)
        for idx in 0..<4 {
            XCTAssertFalse(allQueued.contains("film-\(idx)"), "远在可视区外的项不应进入队列")
        }
        for idx in 22..<40 {
            XCTAssertFalse(allQueued.contains("film-\(idx)"), "远在可视区外的项不应进入队列")
        }
    }

    func testUnifiedCacheEnforcesCapProtectsVisibleAndInvalidatesOnPhotoSwitch() {
        var cache = LookPreviewCache<String>(maxEntries: 6)
        let filmKeyA = LookPreviewPlan.makeFilmKey(sourceID: "a.dng#1", settings: Adjustments(), isRaw: true)!
        let filmKeyB = LookPreviewPlan.makeFilmKey(sourceID: "b.dng#2", settings: Adjustments(), isRaw: true)!
        let recipeKeyA = MasterRecipePreviewPlan.makeKey(sourceID: "a.dng#1", settings: Adjustments(), isRaw: true)!

        XCTAssertTrue(cache.syncFilmKey(filmKeyA))
        XCTAssertTrue(cache.syncMasterRecipeKey(recipeKeyA))
        let filmGenA = cache.filmGeneration
        let recipeGenA = cache.masterRecipeGeneration

        let visibleProtected: Set<LookPreviewItemID> = [
            LookPreviewItemID(domain: .film, itemID: "film-0"),
            LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.hamadaDaylightV2.id),
        ]

        // 同时写入大师配方与胶片小图，总数始终不超过上限 6
        XCTAssertTrue(cache.acceptMasterRecipe(
            "recipe-hamada",
            for: MasterRecipe.hamadaDaylightV2.id,
            generation: recipeGenA,
            key: recipeKeyA,
            protectedVisible: visibleProtected
        ))
        for idx in 0..<10 {
            XCTAssertTrue(cache.acceptFilm(
                "img-\(idx)",
                for: "film-\(idx)",
                generation: filmGenA,
                key: filmKeyA,
                protectedVisible: visibleProtected
            ))
            XCTAssertLessThanOrEqual(cache.totalCount, 6, "缓存总数必须受 maxEntries 严格限制")
        }
        // 受保护的当前可见项仍留在缓存中
        XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-0")), "img-0")
        XCTAssertEqual(
            cache.image(for: LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.hamadaDaylightV2.id)),
            "recipe-hamada"
        )

        // 换照片后旧缓存立即清空，旧代号回写被丢弃
        XCTAssertTrue(cache.syncFilmKey(filmKeyB))
        XCTAssertTrue(cache.filmImages.isEmpty)
        XCTAssertFalse(cache.acceptFilm("stale", for: "film-0", generation: filmGenA, key: filmKeyA))

        // 内存清理清空两个域
        cache.clear()
        XCTAssertEqual(cache.totalCount, 0)
        XCTAssertNil(cache.filmKey)
        XCTAssertNil(cache.masterRecipeKey)
    }

    func testSharedSchedulerPrioritizesVisibleSkipsAnalogWhenUnavailableAndAvoidsFailureLoop() {
        var cache = LookPreviewCache<String>(maxEntries: 24)
        let filmKey = LookPreviewPlan.makeFilmKey(sourceID: "a.dng#1", settings: Adjustments(), isRaw: true, analogAvailable: false)!
        let recipeKey = MasterRecipePreviewPlan.makeKey(sourceID: "a.dng#1", settings: Adjustments(), isRaw: true)!
        cache.syncFilmKey(filmKey)
        cache.syncMasterRecipeKey(recipeKey)

        let orderedFilms = ["", "film-1", "film-analog", "film-3", "film-4"]
        let visibleFilms: Set<String> = ["film-1", "film-analog"]
        let visibleRecipes: Set<String> = [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.iwonaFairyTale.id]

        // 未装 Analog 时：film-analog 与 iwona_fairy_tale / billy_dinh_cinema 都会被跳过
        let first = cache.nextPendingItem(
            masterPanelVisible: true,
            visibleMasterRecipeIDs: visibleRecipes,
            filmPanelVisible: true,
            orderedFilmIDs: orderedFilms,
            visibleFilmIDs: visibleFilms,
            filmNeighborPadding: 1,
            analogAvailable: false,
            isFilmEligible: { $0 != "film-analog" }
        )
        XCTAssertEqual(first, LookPreviewItemID(domain: .film, itemID: "film-1"))

        // 标记 film-1 失败后不再死循环重试，转而先算另一个可见的大师配方
        cache.markFilmFailed("film-1", generation: cache.filmGeneration, key: filmKey)
        let second = cache.nextPendingItem(
            masterPanelVisible: true,
            visibleMasterRecipeIDs: visibleRecipes,
            filmPanelVisible: true,
            orderedFilmIDs: orderedFilms,
            visibleFilmIDs: visibleFilms,
            filmNeighborPadding: 1,
            analogAvailable: false,
            isFilmEligible: { $0 != "film-analog" }
        )
        XCTAssertEqual(second, LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.hamadaDaylightV2.id))

        let pendingFilms = cache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: true,
            orderedFilmIDs: orderedFilms,
            visibleFilmIDs: visibleFilms,
            filmNeighborPadding: 1,
            analogAvailable: false,
            isFilmEligible: { $0 != "film-analog" }
        )
        XCTAssertFalse(pendingFilms.contains("film-analog"), "需要 Analog 但未安装时必须跳过该胶片")
        XCTAssertFalse(pendingFilms.contains("film-1"), "已失败的胶片不再重入队列")
        XCTAssertTrue(pendingFilms.contains(""), "可见区附近的合格胶片继续排队")

        let pendingRecipes = cache.pendingIDs(
            for: .masterRecipe,
            masterPanelVisible: true,
            visibleMasterRecipeIDs: visibleRecipes,
            filmPanelVisible: false,
            analogAvailable: false
        )
        XCTAssertEqual(pendingRecipes.first, MasterRecipe.hamadaDaylightV2.id)
        XCTAssertEqual(pendingRecipes.count, MasterRecipe.selectableRecipes.count)
    }
}
