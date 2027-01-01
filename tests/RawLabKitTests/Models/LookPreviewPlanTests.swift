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

    func testSameSourceBaselineChangeKeepsStalePreviewsUntilReplacedOrFailed() {
        var cache = LookPreviewCache<String>(maxEntries: 24)
        var settingsA = Adjustments()
        settingsA.exposure = 0.0
        var settingsB = settingsA
        settingsB.exposure = 0.65
        settingsB.strength = 0.55

        let filmKey1 = LookPreviewPlan.makeFilmKey(sourceID: "photo-a.RAF#1", settings: settingsA, isRaw: true)!
        let filmKey2 = LookPreviewPlan.makeFilmKey(sourceID: "photo-a.RAF#1", settings: settingsB, isRaw: true)!
        let filmKeyOtherPhoto = LookPreviewPlan.makeFilmKey(sourceID: "photo-b.RAF#2", settings: settingsB, isRaw: true)!

        let recipeKey1 = MasterRecipePreviewPlan.makeKey(sourceID: "photo-a.RAF#1", settings: settingsA, isRaw: true)!
        let recipeKey2 = MasterRecipePreviewPlan.makeKey(sourceID: "photo-a.RAF#1", settings: settingsB, isRaw: true)!
        let recipeKeyOtherPhoto = MasterRecipePreviewPlan.makeKey(sourceID: "photo-b.RAF#2", settings: settingsB, isRaw: true)!

        let orderedFilms = ["", "film-1", "film-2", "film-3"]
        let visibleFilms: Set<String> = ["", "film-1", "film-2"]
        let visibleRecipes: Set<String> = [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.takashiYasuiZen.id]

        cache.syncFilmKey(filmKey1)
        cache.syncMasterRecipeKey(recipeKey1)
        for id in visibleFilms {
            XCTAssertTrue(cache.acceptFilm("old-\(id)", for: id, generation: cache.filmGeneration, key: filmKey1))
        }
        for id in visibleRecipes {
            XCTAssertTrue(cache.acceptMasterRecipe("old-\(id)", for: id, generation: cache.masterRecipeGeneration, key: recipeKey1))
        }

        // 同一张照片改参数：旧图保留显示，但标为待更新，待算列表包含全部可见项
        XCTAssertTrue(cache.syncFilmKey(filmKey2))
        XCTAssertTrue(cache.syncMasterRecipeKey(recipeKey2))
        for id in visibleFilms {
            XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: id)), "old-\(id)")
            XCTAssertTrue(cache.isStale(LookPreviewItemID(domain: .film, itemID: id)))
        }
        for id in visibleRecipes {
            XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .masterRecipe, itemID: id)), "old-\(id)")
            XCTAssertTrue(cache.isStale(LookPreviewItemID(domain: .masterRecipe, itemID: id)))
        }

        let pendingFilms = cache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: true,
            orderedFilmIDs: orderedFilms,
            visibleFilmIDs: visibleFilms,
            filmNeighborPadding: 0
        )
        XCTAssertEqual(Set(pendingFilms), visibleFilms, "改参数后待算列表必须包含全部可见胶片项")

        let pendingRecipes = cache.pendingIDs(
            for: .masterRecipe,
            masterPanelVisible: true,
            visibleMasterRecipeIDs: visibleRecipes,
            filmPanelVisible: false
        )
        XCTAssertEqual(Array(pendingRecipes.prefix(visibleRecipes.count)).sorted(), visibleRecipes.sorted(),
                       "改参数后可见大师配方必须排在待算队列最前")

        // 算好一张替换一张，其余仍保留旧图
        XCTAssertTrue(cache.acceptFilm("new-film-1", for: "film-1", generation: cache.filmGeneration, key: filmKey2))
        XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-1")), "new-film-1")
        XCTAssertFalse(cache.isStale(LookPreviewItemID(domain: .film, itemID: "film-1")))
        XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-2")), "old-film-2")

        XCTAssertTrue(cache.acceptMasterRecipe(
            "new-hamada",
            for: MasterRecipe.hamadaDaylightV2.id,
            generation: cache.masterRecipeGeneration,
            key: recipeKey2
        ))
        XCTAssertEqual(
            cache.image(for: LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.hamadaDaylightV2.id)),
            "new-hamada"
        )
        XCTAssertEqual(
            cache.image(for: LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.takashiYasuiZen.id)),
            "old-\(MasterRecipe.takashiYasuiZen.id)"
        )

        // 被取消的渲染不算失败：cancelInFlight 后旧图仍在且继续排在待算队列中
        cache.cancelInFlight()
        XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-2")), "old-film-2")
        XCTAssertTrue(cache.isStale(LookPreviewItemID(domain: .film, itemID: "film-2")))
        let pendingAfterCancel = cache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: true,
            orderedFilmIDs: orderedFilms,
            visibleFilmIDs: visibleFilms,
            filmNeighborPadding: 0
        )
        XCTAssertTrue(pendingAfterCancel.contains("film-2"), "取消后的待更新项必须保留旧图并等待后续重算")

        // 重算失败：该项退回图标（移出旧图），不再重入队列，其他项不受影响
        cache.markFilmFailed("film-2", generation: cache.filmGeneration, key: filmKey2)
        XCTAssertNil(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-2")),
                     "胶片重算失败后必须清除过时旧图以退回图标")
        XCTAssertEqual(cache.image(for: LookPreviewItemID(domain: .film, itemID: "film-1")), "new-film-1")

        cache.markMasterRecipeFailed(
            MasterRecipe.takashiYasuiZen.id,
            generation: cache.masterRecipeGeneration,
            key: recipeKey2
        )
        XCTAssertNil(
            cache.image(for: LookPreviewItemID(domain: .masterRecipe, itemID: MasterRecipe.takashiYasuiZen.id)),
            "大师配方重算失败后必须清除过时旧图以退回图标"
        )

        // 换照片：两栏旧图马上全部清空
        XCTAssertTrue(cache.syncFilmKey(filmKeyOtherPhoto))
        XCTAssertTrue(cache.syncMasterRecipeKey(recipeKeyOtherPhoto))
        XCTAssertTrue(cache.filmImages.isEmpty, "换照片后胶片小图必须立即清空")
        XCTAssertTrue(cache.masterRecipeImages.isEmpty, "换照片后大师配方小图必须立即清空")
    }
}
