import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class RFB1ParamEncoderV22Tests: XCTestCase {
    private struct DecodedTLVRecord {
        let tag: UInt16
        let valueType: UInt8
        let flags: UInt8
        let payload: Data
    }

    private struct ByteCursor {
        let data: Data
        var offset: Int = 0

        mutating func readU8() throws -> UInt8 {
            guard offset < data.count else { throw NSError(domain: "TLV", code: 1) }
            defer { offset += 1 }
            return data[offset]
        }

        mutating func readU32() throws -> UInt32 {
            guard offset + 4 <= data.count else { throw NSError(domain: "TLV", code: 2) }
            let v = UInt32(data[offset])
                | (UInt32(data[offset + 1]) << 8)
                | (UInt32(data[offset + 2]) << 16)
                | (UInt32(data[offset + 3]) << 24)
            offset += 4
            return v
        }

        mutating func readF32() throws -> Float {
            Float(bitPattern: try readU32())
        }

        mutating func readF64() throws -> Double {
            guard offset + 8 <= data.count else { throw NSError(domain: "TLV", code: 3) }
            var raw: UInt64 = 0
            for i in 0..<8 {
                raw |= UInt64(data[offset + i]) << (i * 8)
            }
            offset += 8
            return Double(bitPattern: raw)
        }

        mutating func readLabel() throws -> String {
            let len = Int(try readU32())
            guard offset + len <= data.count else { throw NSError(domain: "TLV", code: 4) }
            let s = String(decoding: data.subdata(in: offset..<(offset + len)), as: UTF8.self)
            offset += len
            return s
        }
    }

    func testFullSnapshotAndIncrementalPatchBinaryWireLayoutParity() throws {
        var settings = Adjustments()
        settings.processing = .current
        settings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "layer-1",
                name: "Portrait",
                enabled: true,
                inverted: false,
                amount: 90,
                components: [
                    LocalMaskComponent(
                        id: "c-lin", op: .add, enabled: true, inverted: false, opacity: 100,
                        payload: .linear(.init(start: .init(x: 0.1, y: 0.2), end: .init(x: 0.8, y: 0.9), feather: 50))
                    ),
                    LocalMaskComponent(
                        id: "c-rad", op: .intersect, enabled: true, inverted: true, opacity: 75,
                        payload: .radial(.init(center: .init(x: 0.5, y: 0.5), radiusX: 0.3, radiusY: 0.2, rotationDeg: 30, feather: 40, midpoint: 60))
                    ),
                    LocalMaskComponent(
                        id: "c-brush", op: .add, enabled: true, inverted: false, opacity: 100,
                        payload: .brush(.init(strokes: [
                            .init(radius: 0.03, feather: 50, flow: 90, density: 85, autoMask: true, erase: true, points: [.init(x: 0.3, y: 0.4), .init(x: 0.35, y: 0.42)])
                        ]))
                    ),
                    LocalMaskComponent(id: "c-lum", op: .intersect, payload: .luminanceRange(.init(low: 0.2, high: 0.8, lowFeather: 0.1, highFeather: 0.15))),
                    LocalMaskComponent(id: "c-col", op: .add, payload: .colorRange(.init(srcHue: 180, srcSaturation: 0.5, srcLuminance: 0.6, range: 50, hueRange: 45, satRange: 55, lumRange: 65))),
                    LocalMaskComponent(id: "c-lsp", op: .intersect, payload: .lowSatProtect(.init(threshold: 0.35, feather: 0.25, strength: 100)))
                ],
                adjustments: LocalMaskAdjustments(
                    exposureEv: 0.6, contrast: 0.1, highlights: -0.2, shadows: 0.3,
                    blackPoint: -0.05, whitePoint: 0.05, temperature: 10, tint: -5,
                    toneCurve: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.05), .init(x: 0.5, y: 0.58), .init(x: 1, y: 0.95)]),
                    saturation: 0.15, hueShift: -12, texture: 0.25, clarity: 0.2, dehaze: 0.1, sharpening: 0.3, denoise: 0.4
                )
            )
        ])
        settings.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "sp1", mode: .heal, shape: .circle, sourceMode: .auto, enabled: true, radius: 0.015, feather: 50, opacity: 100, target: .init(x: 0.3, y: 0.4)),
            SpotHealItem(id: "sp2", mode: .clone, shape: .stroke, sourceMode: .manual, enabled: false, radius: 0.02, feather: 40, opacity: 90, target: .init(x: 0.5, y: 0.5), source: .init(x: 0.2, y: 0.2), points: [.init(x: 0.5, y: 0.5), .init(x: 0.52, y: 0.54)])
        ])

        let snapV22 = try RFB1Snapshot.sdr(settings)
        XCTAssertEqual(snapV22.schemaVersion, 22)

        let fullFrame = RFB1ParamEncoder.encodeFullSnapshot(snapV22)
        let records = try parseRFB1(fullFrame)

        // Exact byte-by-byte verification of Tag::LocalMasks (0x0A00) matching params_binary_tlv.cpp
        let maskRecord = try XCTUnwrap(records.first { $0.tag == 0x0A00 })
        XCTAssertEqual(maskRecord.valueType, 6)
        XCTAssertEqual(maskRecord.flags, 0)
        var mc = ByteCursor(data: maskRecord.payload)
        XCTAssertEqual(try mc.readU32(), 1) // kLocalMasksBlobVersion
        XCTAssertEqual(try mc.readU32(), 1) // layerCount
        XCTAssertEqual(try mc.readLabel(), "layer-1")
        XCTAssertEqual(try mc.readLabel(), "Portrait")
        XCTAssertEqual(try mc.readU8(), 0x01) // enabled=true, inverted=false
        XCTAssertEqual(try mc.readF32(), 90, accuracy: 1e-5)
        XCTAssertEqual(try mc.readU32(), 6) // 6 components

        // Component 0: Linear
        XCTAssertEqual(try mc.readLabel(), "c-lin")
        XCTAssertEqual(try mc.readU32(), 0)
        XCTAssertEqual(try mc.readU32(), 0)
        XCTAssertEqual(try mc.readU8(), 0x01)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.1, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.2, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.8, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.9, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 50, accuracy: 1e-5)

        // Component 1: Radial
        XCTAssertEqual(try mc.readLabel(), "c-rad")
        XCTAssertEqual(try mc.readU32(), 1)
        XCTAssertEqual(try mc.readU32(), 2) // intersect
        XCTAssertEqual(try mc.readU8(), 0x03) // enabled + inverted
        XCTAssertEqual(try mc.readF32(), 75, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.3, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.2, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 30, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 40, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 60, accuracy: 1e-5) // midpoint

        // Component 2: Brush
        XCTAssertEqual(try mc.readLabel(), "c-brush")
        XCTAssertEqual(try mc.readU32(), 2)
        XCTAssertEqual(try mc.readU32(), 0)
        XCTAssertEqual(try mc.readU8(), 0x01)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try mc.readU32(), 1) // strokes
        XCTAssertEqual(try mc.readF32(), 0.03, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 50, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 90, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 85, accuracy: 1e-5)
        XCTAssertEqual(try mc.readU8(), 0x03) // autoMask + erase
        XCTAssertEqual(try mc.readU32(), 2)
        XCTAssertEqual(try mc.readF32(), 0.3, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.4, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.35, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.42, accuracy: 1e-5)

        // Component 3: LuminanceRange
        XCTAssertEqual(try mc.readLabel(), "c-lum")
        XCTAssertEqual(try mc.readU32(), 3)
        XCTAssertEqual(try mc.readU32(), 2)
        XCTAssertEqual(try mc.readU8(), 0x01)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.2, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.8, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.1, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.15, accuracy: 1e-5)

        // Component 4: ColorRange
        XCTAssertEqual(try mc.readLabel(), "c-col")
        XCTAssertEqual(try mc.readU32(), 4)
        XCTAssertEqual(try mc.readU32(), 0)
        XCTAssertEqual(try mc.readU8(), 0x01)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 180, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.6, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 50, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 45, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 55, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 65, accuracy: 1e-5)

        // Component 5: LowSatProtect
        XCTAssertEqual(try mc.readLabel(), "c-lsp")
        XCTAssertEqual(try mc.readU32(), 5)
        XCTAssertEqual(try mc.readU32(), 2)
        XCTAssertEqual(try mc.readU8(), 0x01)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.35, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 0.25, accuracy: 1e-5)
        XCTAssertEqual(try mc.readF32(), 100, accuracy: 1e-5)

        // 15 scalar adjustments + tone curve
        let expectedScalars: [Float] = [0.6, 0.1, -0.2, 0.3, -0.05, 0.05, 10, -5, 0.15, -12, 0.25, 0.2, 0.1, 0.3, 0.4]
        for expected in expectedScalars {
            XCTAssertEqual(try mc.readF32(), expected, accuracy: 1e-5)
        }
        XCTAssertEqual(try mc.readU32(), 1) // custom curve
        XCTAssertEqual(try mc.readU32(), 3) // 3 points
        XCTAssertEqual(try mc.readF64(), 0.0, accuracy: 1e-9)
        XCTAssertEqual(try mc.readF64(), 0.05, accuracy: 1e-9)
        XCTAssertEqual(try mc.readF64(), 0.5, accuracy: 1e-9)
        XCTAssertEqual(try mc.readF64(), 0.58, accuracy: 1e-9)
        XCTAssertEqual(try mc.readF64(), 1.0, accuracy: 1e-9)
        XCTAssertEqual(try mc.readF64(), 0.95, accuracy: 1e-9)
        XCTAssertEqual(mc.offset, maskRecord.payload.count)

        // Exact byte-by-byte verification of Tag::SpotHeal (0x0A01)
        let healRecord = try XCTUnwrap(records.first { $0.tag == 0x0A01 })
        XCTAssertEqual(healRecord.valueType, 6)
        XCTAssertEqual(healRecord.flags, 0)
        var hc = ByteCursor(data: healRecord.payload)
        XCTAssertEqual(try hc.readU32(), 1) // kSpotHealBlobVersion
        XCTAssertEqual(try hc.readU32(), 2) // 2 items

        XCTAssertEqual(try hc.readLabel(), "sp1")
        XCTAssertEqual(try hc.readU8(), 0) // heal
        XCTAssertEqual(try hc.readU8(), 0) // circle
        XCTAssertEqual(try hc.readU8(), 0) // auto
        XCTAssertEqual(try hc.readU8(), 1) // enabled
        XCTAssertEqual(try hc.readF32(), 0.015, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 50, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 100, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.3, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.4, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readU32(), 0) // 0 stroke points

        XCTAssertEqual(try hc.readLabel(), "sp2")
        XCTAssertEqual(try hc.readU8(), 1) // clone
        XCTAssertEqual(try hc.readU8(), 1) // stroke
        XCTAssertEqual(try hc.readU8(), 1) // manual
        XCTAssertEqual(try hc.readU8(), 0) // disabled
        XCTAssertEqual(try hc.readF32(), 0.02, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 40, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 90, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.2, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.2, accuracy: 1e-5)
        XCTAssertEqual(try hc.readU32(), 2)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.5, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.52, accuracy: 1e-5)
        XCTAssertEqual(try hc.readF32(), 0.54, accuracy: 1e-5)
        XCTAssertEqual(hc.offset, healRecord.payload.count)

        // Incremental no-op patch returns nil
        XCTAssertNil(RFB1ParamEncoder.encodePatch(from: snapV22, to: snapV22))

        // Clearing localMasks & spotHeal emits IS_NULL records for 0x0A00 & 0x0A01
        var clearedSettings = settings
        clearedSettings.localMaskSettings = .init()
        clearedSettings.spotHealSettings = .init()
        let snapCleared = try RFB1Snapshot.sdr(clearedSettings)
        XCTAssertEqual(snapCleared.schemaVersion, 17)

        let patchData = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapV22, to: snapCleared))
        let patchRecords = try parseRFB1(patchData)
        let nullMask = try XCTUnwrap(patchRecords.first { $0.tag == 0x0A00 })
        let nullHeal = try XCTUnwrap(patchRecords.first { $0.tag == 0x0A01 })
        XCTAssertEqual(nullMask.valueType, 6)
        XCTAssertEqual(nullMask.flags, 0x01)
        XCTAssertTrue(nullMask.payload.isEmpty)
        XCTAssertEqual(nullHeal.valueType, 6)
        XCTAssertEqual(nullHeal.flags, 0x01)
        XCTAssertTrue(nullHeal.payload.isEmpty)
    }

    func testHDRSnapshotNeverEmitsLocalMasksOrSpotHealTags() throws {
        var hdr = HDRSettings()
        hdr.mode = .hdr
        let hdrSnap = try RFB1Snapshot.hdr(hdr)
        let hdrFrame = RFB1ParamEncoder.encodeFullSnapshot(hdrSnap)
        let records = try parseRFB1(hdrFrame)
        XCTAssertFalse(records.contains { $0.tag == 0x0A00 || $0.tag == 0x0A01 })
    }

    func testHDRCameraDevelopmentV4AndRawDetailAtomicPatch() throws {
        let hdr = HDRSettings()
        let cam = HDRCameraDevelopmentSettings()

        let snapV4On = try RFB1Snapshot.hdr(hdr, inputType: "raw", camera: cam, cameraProcessingVersion: 4, cameraRawDetail: true)
        XCTAssertEqual(snapV4On.hdrCamDevProcessingVersion, 4)
        XCTAssertEqual(snapV4On.hdrCamDevRawDetail, 1)
        let fullV4On = try parseRFB1(RFB1ParamEncoder.encodeFullSnapshot(snapV4On))
        let verOn = try XCTUnwrap(fullV4On.first { $0.tag == 0x080E })
        XCTAssertEqual(readU32LE(verOn.payload, 0), 4)
        XCTAssertFalse(fullV4On.contains { $0.tag == 0x080F }, "Default hdrCamDevRawDetail=on is sparse in full snapshot")

        let snapV4Off = try RFB1Snapshot.hdr(hdr, inputType: "raw", camera: cam, cameraProcessingVersion: 4, cameraRawDetail: false)
        XCTAssertEqual(snapV4Off.hdrCamDevProcessingVersion, 4)
        XCTAssertEqual(snapV4Off.hdrCamDevRawDetail, 0)
        let fullV4Off = try parseRFB1(RFB1ParamEncoder.encodeFullSnapshot(snapV4Off))
        let rawDetailOff = try XCTUnwrap(fullV4Off.first { $0.tag == 0x080F })
        XCTAssertEqual(readU32LE(rawDetailOff.payload, 0), 0)

        // Transitioning v4+off -> v3 must atomically send both 0x080E=3 and 0x080F=1 in one patch.
        let snapV3 = try RFB1Snapshot.hdr(hdr, inputType: "raw", camera: cam, cameraProcessingVersion: 3, cameraRawDetail: false)
        XCTAssertEqual(snapV3.hdrCamDevProcessingVersion, 3)
        XCTAssertEqual(snapV3.hdrCamDevRawDetail, 1)
        let patchData = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: snapV4Off, to: snapV3))
        let patchRecords = try parseRFB1(patchData)
        let patchVer = try XCTUnwrap(patchRecords.first { $0.tag == 0x080E })
        let patchDetail = try XCTUnwrap(patchRecords.first { $0.tag == 0x080F })
        XCTAssertEqual(readU32LE(patchVer.payload, 0), 3)
        XCTAssertEqual(readU32LE(patchDetail.payload, 0), 1)
    }

    private func parseRFB1(_ data: Data) throws -> [DecodedTLVRecord] {
        XCTAssertGreaterThanOrEqual(data.count, 16)
        XCTAssertEqual(String(decoding: data.prefix(4), as: UTF8.self), "RFB1")
        let recordCount = Int(readU32LE(data, 8))
        let payloadBytes = Int(readU32LE(data, 12))
        XCTAssertEqual(16 + payloadBytes, data.count)
        var offset = 16
        var out: [DecodedTLVRecord] = []
        for _ in 0..<recordCount {
            let tag = readU16LE(data, offset)
            let valueType = data[offset + 2]
            let flags = data[offset + 3]
            let len = Int(readU32LE(data, offset + 4))
            offset += 8
            let payload = data.subdata(in: offset..<(offset + len))
            offset += len
            out.append(DecodedTLVRecord(tag: tag, valueType: valueType, flags: flags, payload: payload))
        }
        XCTAssertEqual(offset, data.count)
        return out
    }

    private func readU16LE(_ data: Data, _ offset: Int) -> UInt16 {
        UInt16(data[offset]) | (UInt16(data[offset + 1]) << 8)
    }

    private func readU32LE(_ data: Data, _ offset: Int) -> UInt32 {
        UInt32(data[offset])
            | (UInt32(data[offset + 1]) << 8)
            | (UInt32(data[offset + 2]) << 16)
            | (UInt32(data[offset + 3]) << 24)
    }
}
