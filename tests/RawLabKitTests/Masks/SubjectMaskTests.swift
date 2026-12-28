import XCTest
@testable import RawLabKit

final class SubjectMaskTests: XCTestCase {
    private let raster = LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "apple-vision/subject/1")!

    private func stack(_ rasters: LocalMaskRaster...) -> LocalMaskStackSettings {
        .init(layers: rasters.enumerated().map { index, raster in
            LocalMaskLayer(id: "\(index)", components: [LocalMaskComponent(id: "c\(index)", payload: .raster(raster))])
        })
    }

    /// 记录写进了用户的修图文件，换一种算法会让旧蒙版全部误报；期望值按 SHA-256 另行算出。
    func testMarksKeepTheSavedFormat() {
        func source(_ lens: LensCorrectionSettings, available: Bool = true) -> String? {
            raster.marked(SubjectMaskLensMark(lens, correctionAvailable: available)).source
        }
        XCTAssertEqual(source(.init()), "apple-vision/subject/1;lens=off")
        XCTAssertEqual(source(.init(distortion: true), available: false), "apple-vision/subject/1;lens=off")
        XCTAssertEqual(source(.init(distortion: true)), "apple-vision/subject/1;lens=ed07aff9")
        XCTAssertEqual(source(.init(distortion: true, autoCrop: false)), "apple-vision/subject/1;lens=120443e4")
        XCTAssertEqual(source(.init(distortion: true, mode: .manual, profileID: "profile-1", focalLength: 35, cropFactor: 1.5)),
                       "apple-vision/subject/1;lens=ba5724f5")
    }

    /// C 接口（Windows、Linux）按同一份用例检查。
    func testMarksMatchTheOtherPlatforms() throws {
        struct Fixture: Decodable {
            struct Case: Decodable {
                let distortion, autoCrop: Bool
                let profile: String?
                let focalLength, cropFactor: Double?
                let mark: String
            }
            let cases: [Case]
        }
        let url = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/fixtures/subject-lens-marks-v1.json")
        let cases = try JSONDecoder().decode(Fixture.self, from: Data(contentsOf: url)).cases
        XCTAssertFalse(cases.isEmpty)
        for item in cases {
            let lens = LensCorrectionSettings(distortion: true, autoCrop: item.autoCrop, mode: item.profile == nil ? .automatic : .manual,
                                              profileID: item.profile, focalLength: item.focalLength, cropFactor: item.cropFactor)
            XCTAssertEqual(SubjectMaskLensMark(lens, correctionAvailable: item.distortion).text, item.mark, "\(item)")
        }
    }

    func testMisalignmentFollowsTheLensSettingsThatMoveThePicture() {
        let made = LensCorrectionSettings(distortion: true)
        let masks = stack(raster.marked(SubjectMaskLensMark(made, correctionAvailable: true)))
        func misaligned(_ lens: LensCorrectionSettings, available: Bool = true, _ stack: LocalMaskStackSettings) -> Bool {
            SubjectMaskLensMark(lens, correctionAvailable: available).isMisaligned(with: stack)
        }
        XCTAssertFalse(misaligned(made, masks))
        XCTAssertFalse(misaligned(.init(distortion: true, tca: true, vignetting: true, defringePurpleAmount: 5), masks))
        XCTAssertTrue(misaligned(.init(), masks))
        XCTAssertTrue(misaligned(.init(distortion: true, autoCrop: false), masks))
        XCTAssertTrue(misaligned(made, available: false, masks))

        let plain = SubjectMaskLensMark(.init(), correctionAvailable: true)
        XCTAssertFalse(misaligned(.init(), stack(raster.marked(SubjectMaskLensMark(made, correctionAvailable: true)), raster.marked(plain))),
                       "one mask made with the current lens settings is enough")
        XCTAssertFalse(misaligned(made, stack(raster)), "a mask without a record is not judged")
        for source in ["tool;lens=wide", "tool;lens=ED07AFF9", "tool;lens=ed07aff91"] {
            let foreign = LocalMaskRaster(width: 1, height: 1, data: "eA==", source: source)!
            XCTAssertFalse(misaligned(.init(), stack(foreign)), source)
        }
    }

    func testMarkingKeepsEverythingElse() throws {
        let rect = try XCTUnwrap(LocalMaskRasterRect(edges: [0.1, 0.2, 0.3, 0.4]))
        let part = try XCTUnwrap(LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "a", feather: 5, rect: rect))
        XCTAssertEqual(part.marked(SubjectMaskLensMark(.init(), correctionAvailable: true)),
                       LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "a;lens=off", feather: 5, rect: rect))
    }

    func testAnOverlongSourceKeepsTheMask() {
        let long = LocalMaskRaster(width: 1, height: 1, data: "eA==", source: String(repeating: "x", count: LocalMaskLimits.maxRasterSourceBytes))!
        XCTAssertEqual(long.marked(SubjectMaskLensMark(.init(), correctionAvailable: true)), long)
    }

    func testCancellingReachesTheRunningDetection() throws {
        let request = SubjectMaskRequest()
        var stopped = 0
        try request.checkCancellation()
        try request.onCancel { stopped += 1 }
        request.cancel()
        XCTAssertTrue(request.isCancelled)
        XCTAssertEqual(stopped, 1)
        XCTAssertThrowsError(try request.checkCancellation())
        XCTAssertThrowsError(try request.onCancel { stopped += 1 }, "a cancelled request never starts")
        XCTAssertEqual(stopped, 1)
    }

    func testInputImageKeepsTheLensAndDropsGeometryAndLooks() {
        var settings = Adjustments()
        settings.flipGeometry(horizontal: true)
        settings.lensCorrection = LensCorrectionSettings(distortion: true)
        settings.contrast = 1.4
        settings.saturation = 0.2
        settings.localMaskSettings = stack(raster)
        let input = settings.subjectMaskInputSettings()
        XCTAssertEqual(input.geometrySettings, GeometrySettings())
        XCTAssertEqual(input.lensCorrection, settings.lensCorrection)
        XCTAssertEqual(input.contrast, 1)
        XCTAssertEqual(input.saturation, 1)
        XCTAssertTrue(input.localMaskSettings.isEmpty)
    }
}
