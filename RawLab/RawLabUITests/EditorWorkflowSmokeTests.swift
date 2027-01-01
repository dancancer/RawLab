import XCTest

@MainActor
final class EditorWorkflowSmokeTests: XCTestCase {
    private let seedRawStem = "DJI_20250602164503_0444_D"

    override func setUpWithError() throws {
        continueAfterFailure = false
        XCUIDevice.shared.orientation = .portrait
    }

    override func tearDownWithError() throws {
        XCUIDevice.shared.orientation = .portrait
    }

    private func launchWithSeededPhoto(
        language: String = "en",
        arguments: [String] = [],
        preferDownloadsRaw: Bool = true
    ) throws -> (LibraryImportRobot, EditorRobot) {
        let importer = LibraryImportRobot.launch(language: language, arguments: arguments)
        if preferDownloadsRaw, importer.importFileFromDownloadsIfPresent(stem: seedRawStem) {
            return (importer, EditorRobot(app: importer.app))
        }
        let emptyImport = importer.app.buttons["editor.import.empty"]
        guard emptyImport.waitForExistence(timeout: 10) else {
            XCTFail("Missing empty import button")
            return (importer, EditorRobot(app: importer.app))
        }
        emptyImport.tap()
        let cell = importer.app.images.matching(identifier: "PXGGridLayout-Info").firstMatch
        guard cell.waitForExistence(timeout: 5) else {
            throw XCTSkip("Dedicated simulator with seeded Photos/Downloads fixture required")
        }
        cell.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5)).tap()
        importer.dismissPhotosPermissionIfNeeded()
        importer.waitForCondition(timeout: 45) {
            importer.dismissPhotosPermissionIfNeeded()
            return importer.app.descendants(matching: .any)["editor.photo"].exists || importer.app.buttons["editor.group.looks"].exists
        }
        return (importer, EditorRobot(app: importer.app))
    }

    func testWorkbenchGroupsToolsDraftApplyCancelUndoRedoResetSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto()
        editor.openTool("exposure", in: "light")
        let valueButton = editor.app.buttons["adjustment.value"]
        XCTAssertTrue(valueButton.waitForExistence(timeout: 10), editor.app.debugDescription)
        let before = valueButton.value as? String
        editor.dragRuler(increasing: true)
        let dragged = valueButton.value as? String
        XCTAssertNotEqual(dragged, before)
        editor.undoDraft()
        editor.redoDraft()
        editor.cancelDraft()

        editor.openTool("exposure", in: "light")
        XCTAssertEqual(valueButton.value as? String, before)
        editor.dragRuler(increasing: true)
        editor.applyDraft()
        editor.openTool("exposure", in: "light")
        editor.resetDraft()
        editor.applyDraft()
    }

    func testParameterRulerNumericWheelAndFineModeSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto()
        editor.openTool("exposure", in: "light")
        editor.toggleFineMode()
        let value = editor.app.buttons["adjustment.value"]
        XCTAssertTrue(value.waitForExistence(timeout: 5), editor.app.debugDescription)
        value.tap()
        let cancelWheel = editor.app.buttons["adjustment.wheel.cancel"]
        let applyWheel = editor.app.buttons["adjustment.wheel.apply"]
        XCTAssertTrue(applyWheel.waitForExistence(timeout: 5), editor.app.debugDescription)
        XCTAssertTrue(cancelWheel.waitForExistence(timeout: 5), editor.app.debugDescription)
        let title = editor.app.staticTexts["adjustment.wheel.title"]
        let draft = editor.app.staticTexts["adjustment.wheel.draft"]
        let wheel = editor.app.descendants(matching: .any)["adjustment.wheel"].firstMatch
        let defaultButton = editor.app.buttons["adjustment.wheel.default"]
        if wheel.exists && title.exists && wheel.frame.minY >= title.frame.maxY {
            let headerMidX = (cancelWheel.frame.minX + applyWheel.frame.maxX) / 2
            for element in [title, draft, wheel, defaultButton] where element.exists {
                XCTAssertEqual(element.frame.midX, headerMidX, accuracy: 4.0,
                               "Expected \(element.identifier) to be horizontally centered")
            }
        }
        defaultButton.tap()
        applyWheel.tap()
        editor.waitForCondition(timeout: 5) { !applyWheel.exists }
        editor.cancelDraft()
    }

    func testLooksSearchRecentAndMasterRecipeSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto()
        editor.openTool("film", in: "looks")
        let openSearch = editor.app.buttons["looks.search.open"]
        XCTAssertTrue(openSearch.waitForExistence(timeout: 5), editor.app.debugDescription)
        openSearch.tap()
        let search = editor.app.textFields["looks.search"]
        XCTAssertTrue(search.waitForExistence(timeout: 5), editor.app.debugDescription)
        search.tap()
        search.typeText("ACROS\n")
        let acros = editor.app.buttons["ACROS"]
        XCTAssertTrue(acros.waitForExistence(timeout: 5), editor.app.debugDescription)
        acros.tap()
        XCTAssertTrue(acros.isSelected, editor.app.debugDescription)
        editor.applyDraft()
        XCTAssertEqual(editor.app.buttons["tool.film"].value as? String, "ACROS")

        editor.openTool("masterRecipe", in: "looks")
        XCTAssertTrue(editor.app.scrollViews["masterRecipe.choices"].waitForExistence(timeout: 5), editor.app.debugDescription)
        editor.cancelDraft()
    }

    func testToneCurveHslGradingEffectsAndCropLockSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto()
        for (group, tool) in [("light", "toneCurve"), ("color", "hsl"), ("color", "colorGrading"), ("effects", "vignette"), ("geometry", "geometry")] {
            editor.openTool(tool, in: group)
            XCTAssertTrue(editor.app.scrollViews["editor.panel"].exists)
            editor.cancelDraft()
        }
    }

    func testMaskPanelSubjectEyeAndEnableControlsSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto(language: "zh-Hans")
        let app = editor.app
        editor.openTool("localMasks", in: "local")

        let subject = app.buttons["localMask.selectSubject"]
        let object = app.buttons["localMask.selectObject"]
        XCTAssertTrue(subject.waitForExistence(timeout: 10), app.debugDescription)
        XCTAssertTrue(object.exists, app.debugDescription)
        XCTAssertEqual(subject.label, "选择主体")
        XCTAssertEqual(object.label, "选择物体")
        #if targetEnvironment(simulator)
        XCTAssertFalse(object.isEnabled, app.debugDescription)
        let objectNotice = app.staticTexts["localMask.selectObject.notice"]
        XCTAssertTrue(objectNotice.exists, app.debugDescription)
        XCTAssertEqual(objectNotice.label, "此设备不支持选择物体。")
        subject.tap()
        let notice = app.staticTexts["localMask.selectSubject.notice"]
        XCTAssertTrue(notice.waitForExistence(timeout: 30), app.debugDescription)
        XCTAssertEqual(notice.label, "此设备不支持选择主体。")
        XCTAssertFalse(app.buttons["localMask.layer.0"].exists)
        #endif

        app.buttons["localMask.addLayer"].tap()
        app.buttons["线性渐变"].firstMatch.tap()
        let layerSwitch = app.buttons["localMask.layer.enabled.0"], eye = app.buttons["mask.overlay.toggle"]
        XCTAssertTrue(layerSwitch.waitForExistence(timeout: 10), app.debugDescription)
        for control in [subject, object, layerSwitch, eye, app.buttons["localMask.layer.0"], app.buttons["localMask.component.0"],
                        app.buttons["localMask.component.enabled"], app.buttons["localMask.layer.delete"]] {
            XCTAssertGreaterThanOrEqual(control.frame.height.rounded(), 44, control.identifier)
            XCTAssertGreaterThanOrEqual(control.frame.width.rounded(), 44, control.identifier)
        }

        eye.tap()
        editor.waitForCondition(timeout: 5) { eye.value as? String == "已关闭" }
        XCTAssertEqual(layerSwitch.label, "停用此图层的调整", "Hiding the mask area must leave the layer enabled")
        layerSwitch.tap()
        editor.waitForCondition(timeout: 5) { layerSwitch.label == "启用此图层的调整" }
        XCTAssertEqual(eye.value as? String, "已关闭")
        eye.tap()
        editor.waitForCondition(timeout: 5) { eye.value as? String == "已开启" }

        let enable = app.buttons["localMask.layer.enable"]
        for _ in 0..<6 where !enable.isHittable { app.scrollViews["editor.panel"].swipeUp() }
        XCTAssertTrue(app.staticTexts["此图层已停用，调整不会生效。"].exists, app.debugDescription)
        enable.tap()
        editor.waitForCondition(timeout: 5) { !enable.exists && layerSwitch.label == "停用此图层的调整" }
    }

    func testPortraitLandscapeAndAccessibilityLayoutSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto(arguments: ["-UIPreferredContentSizeCategoryName", "UICTContentSizeCategoryAccessibilityExtraLarge"])
        editor.openTool("exposure", in: "light")
        XCTAssertTrue(editor.app.buttons["editor.draft.apply"].isHittable)
        XCUIDevice.shared.orientation = .landscapeLeft
        XCTAssertTrue(editor.app.scrollViews["editor.panel"].waitForExistence(timeout: 10))
        editor.cancelDraft()
    }

    func testExportPrivacyAndAboutNavigationSmoke() throws {
        let (importer, editor) = try launchWithSeededPhoto()
        editor.openExportSheet()
        let cancel = editor.app.buttons["Cancel"].firstMatch
        XCTAssertTrue(cancel.waitForExistence(timeout: 5), editor.app.debugDescription)
        cancel.tap()

        editor.exportCurrentPhotoToLibrary(longEdge: 128)
        editor.exportCurrentPhotoToLibrary(longEdge: 1024)
        editor.exportCurrentPhotoToLibrary(longEdge: nil)

        importer.openMenuAction(identifier: "editor.privacy.open", labels: ["Settings…", "Privacy settings"])
        let usage = importer.app.switches["usage.consent"]
        XCTAssertTrue(usage.waitForExistence(timeout: 5), importer.app.debugDescription)
        XCTAssertTrue(usage.isHittable)
        XCTAssertEqual(usage.value as? String, "1")
        importer.app.buttons["usage.done"].tap()
    }

    func testProcessingVersionPickerAndRawDetailSheetSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto()
        editor.openProcessingSettings()

        let versionPicker = editor.app.descendants(matching: .any)["processing.version"].firstMatch
        XCTAssertTrue(versionPicker.waitForExistence(timeout: 5), editor.app.debugDescription)
        XCTAssertTrue(versionPicker.isEnabled, editor.app.debugDescription)

        let detailSwitch = editor.app.switches["processing.rawDetail"].firstMatch
        XCTAssertTrue(detailSwitch.waitForExistence(timeout: 5), editor.app.debugDescription)
        XCTAssertTrue(detailSwitch.isEnabled, editor.app.debugDescription)
        XCTAssertEqual(detailSwitch.value as? String, "1", editor.app.debugDescription)

        let detailCaption = editor.app.staticTexts["processing.rawDetail.caption"].firstMatch
        XCTAssertTrue(detailCaption.waitForExistence(timeout: 5), editor.app.debugDescription)

        let innerSwitch = detailSwitch.switches.firstMatch
        if innerSwitch.exists {
            innerSwitch.tap()
        } else {
            detailSwitch.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.5)).tap()
        }
        editor.waitForCondition(timeout: 5) { (detailSwitch.value as? String) == "0" }

        versionPicker.tap()
        let v3Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v3", "处理 v3"])).firstMatch
        XCTAssertTrue(v3Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v3Option.tap()
        editor.waitForCondition(timeout: 5) { !detailSwitch.exists }

        versionPicker.tap()
        let v4Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v4", "处理 v4"])).firstMatch
        XCTAssertTrue(v4Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v4Option.tap()
        XCTAssertTrue(detailSwitch.waitForExistence(timeout: 5), editor.app.debugDescription)
        editor.waitForCondition(timeout: 5) { (detailSwitch.value as? String) == "1" }

        editor.closeProcessingSettings()
    }

    func testCameraRawHDRProcessingVersionAndRawDetailSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto(language: "zh-Hans")
        editor.openProcessingSettings()

        let hdrSwitch = editor.app.switches["hdr.editMode"].firstMatch
        XCTAssertTrue(hdrSwitch.waitForExistence(timeout: 8), editor.app.debugDescription)
        if (hdrSwitch.value as? String) != "1" {
            editor.waitForCondition(timeout: 15) { hdrSwitch.isEnabled }
            let innerHDR = hdrSwitch.switches.firstMatch
            if innerHDR.exists {
                innerHDR.tap()
            } else {
                hdrSwitch.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.5)).tap()
            }
            editor.waitForCondition(timeout: 25) {
                (hdrSwitch.value as? String) == "1" && (
                    editor.app.switches.matching(NSPredicate(format: "label CONTAINS 'HDR 假色' OR label CONTAINS 'False Color'")).firstMatch.exists ||
                    editor.app.buttons.matching(NSPredicate(format: "label CONTAINS 'HDR RAW'")).firstMatch.exists
                )
            }
            editor.closeProcessingSettings()
            if editor.app.buttons["adjustment.value"].waitForExistence(timeout: 5) {
                editor.cancelDraft()
            }
            XCTAssertTrue(editor.app.buttons["editor.group.hdrRendition"].waitForExistence(timeout: 10), editor.app.debugDescription)
            editor.openProcessingSettings()
        }

        let grabber = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["表单控制柄", "Sheet grabber"])).firstMatch
        if grabber.exists {
            grabber.tap()
        }
        let versionPicker = editor.app.descendants(matching: .any)["processing.version"].firstMatch
        let form = editor.app.collectionViews.firstMatch
        for _ in 0..<4 {
            if versionPicker.exists && versionPicker.isHittable { break }
            if form.exists {
                form.swipeUp()
            } else {
                editor.app.swipeUp()
            }
        }

        XCTAssertTrue(versionPicker.waitForExistence(timeout: 8), editor.app.debugDescription)
        XCTAssertTrue(versionPicker.isEnabled, editor.app.debugDescription)

        let detailSwitch = editor.app.switches["processing.rawDetail"].firstMatch
        if !detailSwitch.exists && form.exists { form.swipeUp() }
        XCTAssertTrue(detailSwitch.waitForExistence(timeout: 8), editor.app.debugDescription)
        XCTAssertTrue(detailSwitch.isEnabled, editor.app.debugDescription)
        XCTAssertEqual(detailSwitch.value as? String, "1", editor.app.debugDescription)

        let detailCaption = editor.app.staticTexts["processing.rawDetail.caption"].firstMatch
        XCTAssertTrue(detailCaption.waitForExistence(timeout: 5), editor.app.debugDescription)

        let shotOn = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        shotOn.name = "ios-hdr-v4-raw-detail-on"
        shotOn.lifetime = .keepAlways
        add(shotOn)

        let innerSwitch = detailSwitch.switches.firstMatch
        if innerSwitch.exists {
            innerSwitch.tap()
        } else {
            detailSwitch.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.5)).tap()
        }
        editor.waitForCondition(timeout: 8) { (detailSwitch.value as? String) == "0" }

        let shotOff = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        shotOff.name = "ios-hdr-v4-raw-detail-off"
        shotOff.lifetime = .keepAlways
        add(shotOff)

        versionPicker.tap()
        let v3Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v3", "处理 v3"])).firstMatch
        XCTAssertTrue(v3Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v3Option.tap()
        editor.waitForCondition(timeout: 8) { !detailSwitch.exists }
        XCTAssertTrue(versionPicker.exists, editor.app.debugDescription)

        let shotV3 = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        shotV3.name = "ios-hdr-v3-no-raw-detail"
        shotV3.lifetime = .keepAlways
        add(shotV3)

        versionPicker.tap()
        let v4Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v4", "处理 v4"])).firstMatch
        XCTAssertTrue(v4Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v4Option.tap()
        XCTAssertTrue(detailSwitch.waitForExistence(timeout: 8), editor.app.debugDescription)
        editor.waitForCondition(timeout: 8) { (detailSwitch.value as? String) == "1" }

        let hdrSwitchReset = editor.app.switches["hdr.editMode"].firstMatch
        XCTAssertTrue(hdrSwitchReset.waitForExistence(timeout: 5), editor.app.debugDescription)
        if (hdrSwitchReset.value as? String) == "1" {
            let innerReset = hdrSwitchReset.switches.firstMatch
            if innerReset.exists {
                innerReset.tap()
            } else {
                hdrSwitchReset.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.5)).tap()
            }
            editor.waitForCondition(timeout: 15) { (hdrSwitchReset.value as? String) == "0" }
        }
        editor.closeProcessingSettings()
        if editor.app.buttons["editor.draft.cancel"].waitForExistence(timeout: 3) {
            editor.cancelDraft()
        }
    }

    func testAnalogDarkroomOutputModeAndNoticesSmoke() throws {
        let (importer, editor) = try launchWithSeededPhoto()
        editor.openTool("film", in: "looks")
        let analogTab = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Analog Darkroom", "光学暗房"])).firstMatch
        XCTAssertTrue(analogTab.waitForExistence(timeout: 8), editor.app.debugDescription)
        analogTab.tap()

        let filmSwitch = editor.app.switches["analog.film.enabled"].firstMatch
        XCTAssertTrue(filmSwitch.waitForExistence(timeout: 8), editor.app.debugDescription)
        let innerFilmSwitch = filmSwitch.switches.firstMatch
        if (filmSwitch.value as? String) != "1" {
            if innerFilmSwitch.exists { innerFilmSwitch.tap() } else { filmSwitch.tap() }
        }

        let stockPicker = editor.app.descendants(matching: .any)["analog.film.stock"].firstMatch
        XCTAssertTrue(stockPicker.waitForExistence(timeout: 5), editor.app.debugDescription)
        stockPicker.tap()
        let halationFreeOption = editor.app.buttons.matching(NSPredicate(format: "label CONTAINS %@", "800T Halation-Free")).firstMatch
        XCTAssertTrue(halationFreeOption.waitForExistence(timeout: 5), editor.app.debugDescription)
        halationFreeOption.tap()

        let scanSegment = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Negative Scan", "负片扫描"])).firstMatch
        XCTAssertTrue(scanSegment.waitForExistence(timeout: 5), editor.app.debugDescription)
        scanSegment.tap()

        let scanPresetPicker = editor.app.descendants(matching: .any)["analog.film.scanPreset"].firstMatch
        XCTAssertTrue(scanPresetPicker.waitForExistence(timeout: 5), editor.app.debugDescription)
        scanPresetPicker.tap()
        let cyanPreset = editor.app.buttons.matching(NSPredicate(format: "label CONTAINS %@", "Cyan +0.50 (Auto WB On)")).firstMatch
        XCTAssertTrue(cyanPreset.waitForExistence(timeout: 5), editor.app.debugDescription)
        cyanPreset.tap()

        editor.waitForCondition(timeout: 15) { editor.app.buttons["editor.draft.apply"].isEnabled }
        let analogShot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        analogShot.name = "ios-analog-presets"
        analogShot.lifetime = .keepAlways
        add(analogShot)

        editor.cancelDraft()

        importer.openMenuAction(identifier: "editor.about.open", labels: ["About RawLab", "关于 RawLab"])
        let noticesButton = editor.app.buttons["about.notices"].firstMatch
        XCTAssertTrue(noticesButton.waitForExistence(timeout: 5), editor.app.debugDescription)
        noticesButton.tap()
        let noticesSheet = editor.app.descendants(matching: .any)["notices.sheet"].firstMatch
        XCTAssertTrue(noticesSheet.waitForExistence(timeout: 5), editor.app.debugDescription)
        let noticesShot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        noticesShot.name = "ios-notices"
        noticesShot.lifetime = .keepAlways
        add(noticesShot)

        let closeButton = editor.app.buttons["notices.close"].firstMatch
        if closeButton.exists { closeButton.tap() }
    }

    func testMasterRecipeV6ApplyFromOriginalSmoke() throws {
        let (_, editor) = try launchWithSeededPhoto(language: "zh-Hans")
        let app = editor.app

        func attachShot(_ name: String) {
            let shot = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
            shot.name = name
            shot.lifetime = .keepAlways
            add(shot)
        }

        // 1. 没选配方：从原片套用置灰，列表不含已停用的 CineStill 800T。
        editor.openTool("masterRecipe", in: "looks")
        let applyFromOriginal = app.buttons["masterRecipe.applyFromOriginal"].firstMatch
        XCTAssertTrue(applyFromOriginal.waitForExistence(timeout: 8), app.debugDescription)
        XCTAssertFalse(applyFromOriginal.isEnabled, "Apply from original must be disabled when no recipe is selected")
        XCTAssertFalse(app.buttons["recipe.cinestill_800t"].exists, "Retired cinestill_800t must not appear in picker")
        usleep(400_000)
        attachShot("01-no-recipe")
        editor.cancelDraft()

        // 2. 先调非零基础曝光，再选 v6 配方：保留基础曝光，从原片套用启用。
        editor.openTool("exposure", in: "light")
        let valueButton = app.buttons["adjustment.value"]
        XCTAssertTrue(valueButton.waitForExistence(timeout: 8), app.debugDescription)
        let defaultExposureLabel = valueButton.value as? String
        editor.dragRuler(increasing: true)
        let modifiedExposureLabel = valueButton.value as? String
        XCTAssertNotEqual(modifiedExposureLabel, defaultExposureLabel)
        editor.applyDraft()

        editor.openTool("masterRecipe", in: "looks")
        let hamada = app.buttons["recipe.hamada_daylight_v2"].firstMatch
        XCTAssertTrue(hamada.waitForExistence(timeout: 8), app.debugDescription)
        hamada.tap()
        editor.waitForCondition(timeout: 15) { applyFromOriginal.isEnabled && hamada.isSelected }
        usleep(400_000)
        attachShot("02-v6-recipe-with-base")

        // 3. 点击“从原片套用”：五项基础值归回原片、当前配方保持选中、按钮重新置灰。
        applyFromOriginal.tap()
        editor.waitForCondition(timeout: 15) { !applyFromOriginal.isEnabled && hamada.isSelected }
        usleep(400_000)
        attachShot("03-after-apply-from-original")
        editor.applyDraft()

        editor.openTool("exposure", in: "light")
        XCTAssertTrue(valueButton.waitForExistence(timeout: 8), app.debugDescription)
        XCTAssertEqual(valueButton.value as? String, defaultExposureLabel, "Exposure must return to original after apply from original")
        editor.cancelDraft()
    }
}
