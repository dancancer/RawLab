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

        // Toggle RAW detail off
        let innerSwitch = detailSwitch.switches.firstMatch
        if innerSwitch.exists {
            innerSwitch.tap()
        } else {
            detailSwitch.coordinate(withNormalizedOffset: CGVector(dx: 0.9, dy: 0.5)).tap()
        }
        editor.waitForCondition(timeout: 5) { (detailSwitch.value as? String) == "0" }

        // Switch processing version from v4+off to v3 -> toggle hides
        versionPicker.tap()
        let v3Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v3", "处理 v3"])).firstMatch
        XCTAssertTrue(v3Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v3Option.tap()
        editor.waitForCondition(timeout: 5) { !detailSwitch.exists }

        // Switch back to v4 -> toggle reappears reset to on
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
            // activateHDRMode opens the exposure draft tool directly; close sheet, cancel draft, then reopen sheet.
            editor.closeProcessingSettings()
            if editor.app.buttons["adjustment.value"].waitForExistence(timeout: 5) {
                editor.cancelDraft()
            }
            XCTAssertTrue(editor.app.buttons["editor.group.hdrRendition"].waitForExistence(timeout: 10), editor.app.debugDescription)
            editor.openProcessingSettings()
        }

        // Expand sheet to large detent so HDR 编辑, HDR RAW, 处理版本, and RAW 细节优化 are all visible together.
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

        // Toggle RAW detail off in Camera RAW HDR v4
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

        // Switch processing version from v4+off to v3 -> toggle hides while picker stays visible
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

        // Switch back to v4 -> toggle reappears reset to on
        versionPicker.tap()
        let v4Option = editor.app.buttons.matching(NSPredicate(format: "label IN %@", ["Processing v4", "处理 v4"])).firstMatch
        XCTAssertTrue(v4Option.waitForExistence(timeout: 5), editor.app.debugDescription)
        v4Option.tap()
        XCTAssertTrue(detailSwitch.waitForExistence(timeout: 8), editor.app.debugDescription)
        editor.waitForCondition(timeout: 8) { (detailSwitch.value as? String) == "1" }

        // Restore SDR mode so HDR state in edits.db does not leak into subsequent tests on the shared simulator.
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
}
