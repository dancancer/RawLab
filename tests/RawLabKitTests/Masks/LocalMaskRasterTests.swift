import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class LocalMaskRasterTests: XCTestCase {
    private var directory: URL!

    override func setUpWithError() throws {
        directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("LocalMaskRasterTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let directory { try? FileManager.default.removeItem(at: directory) }
    }

    // MARK: 文档格式

    func testContractDocumentDecodesAndEncodesTheSameFields() throws {
        let json = #"""
        {"id":"c1","kind":"raster","op":"subtract","enabled":false,"inverted":true,"opacity":62.5,
         "raster":{"width":1536,"height":1024,"encoding":"zlib-r8","data":"eJxjYGBg","source":"apple-vision/subject/1"}}
        """#
        let component = try JSONDecoder().decode(LocalMaskComponent.self, from: Data(json.utf8))
        guard case .raster(let raster) = component.payload else { return XCTFail("raster payload expected") }
        XCTAssertEqual(component.kind.rawValue, "raster")
        XCTAssertEqual(component.op, .subtract)
        XCTAssertEqual(raster.width, 1536)
        XCTAssertEqual(raster.height, 1024)
        XCTAssertEqual(raster.data, "eJxjYGBg")
        XCTAssertEqual(raster.source, "apple-vision/subject/1")
        XCTAssertEqual(try jsonObject(JSONEncoder().encode(component)), try jsonObject(Data(json.utf8)))

        let withoutSource = #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA=="}"#
        let minimal = try JSONDecoder().decode(LocalMaskRaster.self, from: Data(withoutSource.utf8))
        XCTAssertNil(minimal.source)
        XCTAssertEqual(try jsonObject(JSONEncoder().encode(minimal)), try jsonObject(Data(withoutSource.utf8)))

        let emptySource = #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","source":""}"#
        let unnamed = try JSONDecoder().decode(LocalMaskRaster.self, from: Data(emptySource.utf8))
        XCTAssertEqual(unnamed, minimal)
        XCTAssertEqual(try jsonObject(JSONEncoder().encode(unnamed)), try jsonObject(Data(withoutSource.utf8)))

        let feathered = #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","feather":12.5}"#
        let soft = try JSONDecoder().decode(LocalMaskRaster.self, from: Data(feathered.utf8))
        XCTAssertEqual(soft.feather, 12.5)
        XCTAssertEqual(try jsonObject(JSONEncoder().encode(soft)), try jsonObject(Data(feathered.utf8)))
        XCTAssertNotEqual(soft, minimal)
        XCTAssertEqual(minimal.feathered(12.5), soft)
        XCTAssertEqual(soft.feathered(0), minimal)
        XCTAssertEqual(soft.feathered(140).feather, 100)
    }

    func testRectIsKeptAndLeftOutForTheWholePhoto() throws {
        let json = #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","rect":[0.1,0.25,0.7,1]}"#
        let part = try JSONDecoder().decode(LocalMaskRaster.self, from: Data(json.utf8))
        XCTAssertEqual(part.rect.edges, [0.1, 0.25, 0.7, 1])
        XCTAssertEqual(try jsonObject(JSONEncoder().encode(part)), try jsonObject(Data(json.utf8)))
        XCTAssertEqual(part.feathered(5).rect, part.rect)
        XCTAssertEqual(part.pixelCount, 1)

        let whole = try JSONDecoder().decode(LocalMaskRaster.self, from: Data(json.replacingOccurrences(of: "0.1,0.25,0.7,1", with: "0,0,1,1").utf8))
        XCTAssertEqual(whole, try raster(1, 1))
        XCTAssertNil(try jsonObject(JSONEncoder().encode(whole))["rect"])
        XCTAssertNotEqual(part, whole)
        XCTAssertEqual(Set([part, whole, part]).count, 2)

        for rect in ["[0,0,1]", "[0,0,1,1,1]", "[]", "null", "1", #"["0",0,1,1]"#, "[0.5,0,0.5,1]", "[0,0.5,1,0.5]", "[0.6,0,0.4,1]",
                     "[0,0.6,1,0.4]", "[-0.1,0,1,1]", "[0,0,1,1.5]", "[0,0,1e-6,1]", "[0.5,0,0.5000000001,1]"] {
            let bad = #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","rect":\#(rect)}"#
            XCTAssertThrowsError(try JSONDecoder().decode(LocalMaskRaster.self, from: Data(bad.utf8)), rect)
        }
        for edge in [Double.nan, .infinity, -.infinity] { XCTAssertNil(LocalMaskRasterRect(edges: [0, 0, edge, 1])) }
    }

    func testRejectsFieldsOutsideTheContract() {
        let longData = String(repeating: "A", count: 262_145)
        let longSource = String(repeating: "s", count: 65)
        let rejected = [
            #"{"width":0,"height":1,"encoding":"zlib-r8","data":"eA=="}"#,
            #"{"width":2049,"height":1,"encoding":"zlib-r8","data":"eA=="}"#,
            #"{"width":1,"height":0,"encoding":"zlib-r8","data":"eA=="}"#,
            #"{"width":1,"height":2049,"encoding":"zlib-r8","data":"eA=="}"#,
            #"{"width":1.5,"height":1,"encoding":"zlib-r8","data":"eA=="}"#,
            #"{"width":1,"height":1,"encoding":"png","data":"eA=="}"#,
            #"{"width":1,"height":1,"data":"eA=="}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8"}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":""}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"\#(longData)"}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","source":"\#(longSource)"}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","source":"主体"}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","source":"a\nb"}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","extra":1}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","feather":-1}"#,
            #"{"width":1,"height":1,"encoding":"zlib-r8","data":"eA==","feather":100.5}"#
        ]
        for json in rejected {
            XCTAssertThrowsError(try JSONDecoder().decode(LocalMaskRaster.self, from: Data(json.utf8)), String(json.prefix(90)))
        }
        XCTAssertThrowsError(try JSONDecoder().decode(
            LocalMaskComponent.self, from: Data(#"{"kind":"raster","linear":{}}"#.utf8)))

        XCTAssertNotNil(LocalMaskRaster(width: 2048, height: 2048, data: String(repeating: "A", count: 262_144),
                                        source: String(repeating: "s", count: 64)))
    }

    func testStackTotalsAcceptTheLimitAndRejectOneMore() throws {
        let fullData = String(repeating: "A", count: 262_144)
        let atDataLimit = try stack([
            raster(1, 1, fullData), raster(1, 1, fullData), raster(1, 1, String(repeating: "A", count: 131_072))
        ])
        XCTAssertTrue(atDataLimit.isValid)
        XCTAssertFalse(atDataLimit.hasRasterBudget(for: try raster(1, 1, "A")))

        let atPixelLimit = try stack([raster(2048, 2048), raster(2048, 2048)])
        XCTAssertTrue(atPixelLimit.isValid)
        XCTAssertFalse(atPixelLimit.hasRasterBudget(for: try raster(1, 1)))
        XCTAssertTrue(try stack([raster(2048, 2048)]).hasRasterBudget(for: try raster(2048, 2048)))

        for full in [atDataLimit, atPixelLimit] {
            var over = full
            over.layers.append(LocalMaskLayer(id: "extra", components: [
                .init(id: "linear", payload: .linear(.init())), .init(id: "raster", payload: .raster(try raster(1, 1)))
            ]))
            XCTAssertFalse(over.isValid)
            XCTAssertThrowsError(try JSONDecoder().decode(LocalMaskStackSettings.self, from: JSONEncoder().encode(over)))
            let clamped = over.canonicalClamped()
            XCTAssertTrue(clamped.isValid)
            XCTAssertEqual(clamped.layers.last?.components.map(\.id), ["linear"])
            XCTAssertEqual(Array(clamped.layers.dropLast()), full.layers)
        }
    }

    func testEditingAComponentKeepsTheMaskAndDifferentDataIsNotEqual() throws {
        let payload = LocalMaskComponentPayload.raster(try raster(8, 8, "eJxjYGBg"))
        var component = LocalMaskComponent(id: "c", payload: payload)
        component.inverted = true
        component.opacity = 140
        component.op = .intersect
        XCTAssertEqual(component.canonicalClamped().payload, payload)
        XCTAssertEqual(component.canonicalClamped().opacity, 100)

        // 尺寸和长度都相同、只有内容不同的蒙版不能当成同一个缓存键。
        XCTAssertNotEqual(try raster(8, 8, "eJxjYGBg"), try raster(8, 8, "eJxjYGBh"))
        XCTAssertEqual(Set([try raster(8, 8, "eJxjYGBg"), try raster(8, 8, "eJxjYGBh"), try raster(8, 8, "eJxjYGBg")]).count, 2)
    }

    // MARK: 配方版本

    func testSchema28IsSentOnlyWithARasterComponent() throws {
        var base = Adjustments()
        base.processing = .current
        base.exposureMode = .preview
        var tiff = ExportFormat?.none
        let check = { (settings: Adjustments, expected: Int, label: String) in
            let file = try settings.canonicalParamsJSON(outputFormat: tiff)
            let session = try settings.sdrSessionStateJSON(outputFormat: tiff)
            XCTAssertEqual(try self.schemaVersion(file), expected, label)
            XCTAssertEqual(try self.schemaVersion(session), expected, label)
            XCTAssertEqual(try RFB1Snapshot.sdr(settings, outputFormat: tiff).schemaVersion, UInt32(expected), label)
        }
        var gradient = base
        gradient.localMaskSettings = LocalMaskStackSettings(layers: [.init(id: "l", components: [.init(payload: .linear(.init()))])])
        try check(gradient, 22, "gradient")
        var sharpening = gradient
        sharpening.captureSharpening = CaptureSharpeningSettings(enabled: true, iterations: 7)
        try check(sharpening, 27, "gradient + capture sharpening")

        var masked = base
        masked.localMaskSettings = try stack([raster(8, 8)])
        try check(masked, 28, "raster")
        sharpening.localMaskSettings = masked.localMaskSettings
        try check(sharpening, 28, "raster + capture sharpening")
        tiff = .tiff
        try check(masked, 28, "raster + TIFF")
        XCTAssertEqual(try schemaVersion(masked.canonicalParamsJSON(isRaster: true)), 28)

        var plain = masked
        plain.localMaskSettings = .init()
        tiff = nil
        XCTAssertEqual(try plain.canonicalParamsJSON(), try base.canonicalParamsJSON())
    }

    // MARK: RFB1

    func testRFB1RasterComponentMatchesTheContractBytes() throws {
        var settings = Adjustments()
        settings.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "l", components: [
            LocalMaskComponent(id: "c", op: .subtract, enabled: true, inverted: true, opacity: 50,
                               payload: .raster(try raster(1536, 2, "eJxjYGBg", source: "a/1").feathered(12.5)))
        ])])
        var expected: [UInt8] = [
            0x01, 0x00, 0x00, 0x00,                         // 载荷版本 1
            0x01, 0x00, 0x00, 0x00,                         // 1 个图层
            0x01, 0x00, 0x00, 0x00, 0x6C,                   // 图层 id "l"
            0x00, 0x00, 0x00, 0x00,                         // 空名称
            0x01,                                           // 启用
            0x00, 0x00, 0xC8, 0x42,                         // 数量 100.0
            0x01, 0x00, 0x00, 0x00,                         // 1 个组件
            0x01, 0x00, 0x00, 0x00, 0x63,                   // 组件 id "c"
            0x06, 0x00, 0x00, 0x00,                         // kind = 6
            0x01, 0x00, 0x00, 0x00,                         // op = subtract
            0x03,                                           // 启用 | 反相
            0x00, 0x00, 0x48, 0x42,                         // 不透明度 50.0
            0x00, 0x06, 0x00, 0x00,                         // 宽 1536
            0x02, 0x00, 0x00, 0x00,                         // 高 2
            0x00, 0x00, 0x48, 0x41,                         // 羽化 12.5
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // 范围：整张
            0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F,
            0x03, 0x00, 0x00, 0x00, 0x61, 0x2F, 0x31,       // source "a/1"
            0x08, 0x00, 0x00, 0x00,                         // 数据长度 8
            0x65, 0x4A, 0x78, 0x6A, 0x59, 0x47, 0x42, 0x67  // "eJxjYGBg"
        ]
        expected += [UInt8](repeating: 0, count: 15 * 4 + 2 * 4) // 15 个中性调整 + 空曲线
        let frame = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(settings))
        XCTAssertEqual(try record(0x0A00, in: frame).map(Array.init), expected)

        settings.localMaskSettings.layers[0].components[0].payload = .raster(try raster(1536, 2, "eJxjYGBg").feathered(12.5))
        let withoutSource = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(settings))
        var empty = expected
        empty.replaceSubrange(72..<79, with: [0x00, 0x00, 0x00, 0x00])
        XCTAssertEqual(try record(0x0A00, in: withoutSource).map(Array.init), empty)

        let rect = try XCTUnwrap(LocalMaskRasterRect(edges: [0.25, 0.5, 0.75, 1]))
        settings.localMaskSettings.layers[0].components[0].payload = .raster(
            try XCTUnwrap(LocalMaskRaster(width: 1536, height: 2, data: "eJxjYGBg", source: "a/1", feather: 12.5, rect: rect)))
        var part = expected
        part.replaceSubrange(56..<72, with: [0x00, 0x00, 0x80, 0x3E, 0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x40, 0x3F, 0x00, 0x00, 0x80, 0x3F])
        let partial = RFB1ParamEncoder.encodeFullSnapshot(try RFB1Snapshot.sdr(settings))
        XCTAssertEqual(try record(0x0A00, in: partial).map(Array.init), part)
    }

    func testMovingAnUnrelatedSliderDoesNotResendTheMask() throws {
        var settings = Adjustments()
        settings.localMaskSettings = try stack([raster(2048, 2048, String(repeating: "A", count: 262_144))])
        let before = try RFB1Snapshot.sdr(settings)
        settings.exposure = 0.5
        let patch = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: before, to: try RFB1Snapshot.sdr(settings)))
        XCTAssertNil(try record(0x0A00, in: patch))
        XCTAssertLessThan(patch.count, 1024)

        settings.localMaskSettings.layers[0].components[0].inverted = true
        let edited = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: before, to: try RFB1Snapshot.sdr(settings)))
        XCTAssertGreaterThan(try XCTUnwrap(record(0x0A00, in: edited)).count, 262_144)
    }

    // MARK: 保存、快照、预设和传输

    func testStoresSnapshotsPresetsAndHistoryKeepTheMask() throws {
        var settings = Adjustments()
        let rect = try XCTUnwrap(LocalMaskRasterRect(edges: [0.1, 1.0 / 3, 0.123456789012345, 1]))
        settings.localMaskSettings = try stack([
            raster(1536, 1024, "eJx+/w==", source: "apple-vision/subject/1"),
            XCTUnwrap(LocalMaskRaster(width: 512, height: 300, data: "eJx+/w==", feather: 8, rect: rect))
        ])
        let state = PhotoEditState(settings: settings)

        let store = try EditPersistence(directory: directory.appendingPathComponent("ios"))
        let source = PhotoIdentity(resourceIdentifier: "s", contentIdentifier: "s")
        _ = try store.saveState(identity: source, state: state)
        XCTAssertEqual(try store.readState(for: source, isX3f: false).state?.settings.localMaskSettings, settings.localMaskSettings)

        let photo = directory.appendingPathComponent("photo.ARW")
        try Data("raw".utf8).write(to: photo)
        let macStore = try MacEditPersistence(directory: directory.appendingPathComponent("mac"))
        _ = try macStore.saveState(identity: OriginalFileIdentity(photo),
                                   state: PhotoEditState(settings: settings, filmID: "", masterRecipeID: nil))
        XCTAssertEqual(try macStore.readState(for: photo).state?.settings.localMaskSettings, settings.localMaskSettings)

        let snapshot = EditSnapshotEntry(
            snapshotID: "id", photoKey: "p", rendition: .sdr, name: "n", schemaVersion: 23,
            payloadJSON: try EditSnapshotEntry.encodeCanonicalPayload(state, rendition: .sdr), createdAtMs: 0, updatedAtMs: 0)
        XCTAssertEqual(try snapshot.decodeState().settings.localMaskSettings, settings.localMaskSettings)

        let captured = try AdjustmentTransfer.capture(
            scope: .custom([], includeMasks: true), snapshot: state, context: .init(identifier: "s", isRaw: true))
        let payload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: captured.encodeTransferJSONData(prettyPrinted: false))
        XCTAssertEqual(payload.localMasks, settings.localMaskSettings)

        let target = PhotoIdentity(resourceIdentifier: "t", contentIdentifier: "t")
        _ = try store.saveState(identity: target, state: PhotoEditState(settings: Adjustments()))
        let session = IOSAdjustmentTransferSession(store: store)
        let operation = try session.prepare(
            payload: payload,
            targets: [IOSAdjustmentTransferTarget(identity: target, displayName: "t.ARW", defaultState: PhotoEditState(),
                                                  context: .init(identifier: target.key, isRaw: true))],
            action: .preset)
        XCTAssertEqual(session.apply(operation).first?.status, .applied)
        XCTAssertEqual(try store.readState(for: target, isX3f: false).state?.settings.localMaskSettings, settings.localMaskSettings)
        XCTAssertEqual(session.undoPhoto(target).first?.status, .applied)
        XCTAssertEqual(try store.readState(for: target, isX3f: false).state?.settings.localMaskSettings.isEmpty, true)
        XCTAssertEqual(session.redoPhoto(target).first?.status, .applied)
        XCTAssertEqual(try store.readState(for: target, isX3f: false).state?.settings.localMaskSettings, settings.localMaskSettings)
    }

    // MARK: 工具

    private func raster(_ width: Int, _ height: Int, _ data: String = "eA==", source: String? = nil) throws -> LocalMaskRaster {
        try XCTUnwrap(LocalMaskRaster(width: width, height: height, data: data, source: source))
    }

    private func stack(_ rasters: [LocalMaskRaster]) throws -> LocalMaskStackSettings {
        LocalMaskStackSettings(layers: rasters.enumerated().map { index, raster in
            LocalMaskLayer(id: "l\(index)", components: [LocalMaskComponent(id: "c\(index)", payload: .raster(raster))])
        })
    }

    private func jsonObject(_ data: Data) throws -> NSDictionary {
        try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? NSDictionary)
    }

    private func schemaVersion(_ json: String) throws -> Int {
        try XCTUnwrap(jsonObject(Data(json.utf8))["schema_version"] as? Int)
    }

    private func record(_ wanted: UInt16, in frame: Data) throws -> Data? {
        let bytes = [UInt8](frame)
        func u32(_ at: Int) -> Int { (0..<4).reduce(0) { $0 | Int(bytes[at + $1]) << ($1 * 8) } }
        var offset = 16
        while offset < bytes.count {
            let tag = UInt16(bytes[offset]) | UInt16(bytes[offset + 1]) << 8
            let length = u32(offset + 4)
            if tag == wanted { return Data(bytes[(offset + 8)..<(offset + 8 + length)]) }
            offset += 8 + length
        }
        return nil
    }
}
