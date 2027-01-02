import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UIKit

/// 选择背景、复制并反转、只看这一层的真机/模拟器原生渲染、缓存防污染、100% 清晰图块与逐字节导出验证。
@MainActor
func runIOSMaskLayerRenderChecks(directory out: URL) throws {
    func check(_ condition: Bool, _ message: String, line: Int = #line) throws {
        guard condition else {
            throw NSError(domain: "IOSMaskLayerRenderChecks:\(line)", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: message])
        }
    }
    func wait(_ message: String, _ condition: () -> Bool) throws {
        let deadline = Date().addingTimeInterval(25)
        while !condition(), Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(condition(), "timeout: \(message)")
    }
    func gray(_ image: UIImage) -> [UInt8] {
        let cg = image.cgImage!
        var pixels = [UInt8](repeating: 0, count: cg.width * cg.height)
        pixels.withUnsafeMutableBytes { buf in
            let ctx = CGContext(data: buf.baseAddress, width: cg.width, height: cg.height, bitsPerComponent: 8,
                                bytesPerRow: cg.width, space: CGColorSpaceCreateDeviceGray(),
                                bitmapInfo: CGImageAlphaInfo.none.rawValue)!
            ctx.draw(cg, in: CGRect(x: 0, y: 0, width: cg.width, height: cg.height))
        }
        return pixels
    }
    func meanGray(_ cg: CGImage) -> Double {
        var pixels = [UInt8](repeating: 0, count: cg.width * cg.height)
        pixels.withUnsafeMutableBytes { buf in
            let ctx = CGContext(data: buf.baseAddress, width: cg.width, height: cg.height, bitsPerComponent: 8,
                                bytesPerRow: cg.width, space: CGColorSpaceCreateDeviceGray(),
                                bitmapInfo: CGImageAlphaInfo.none.rawValue)!
            ctx.draw(cg, in: CGRect(x: 0, y: 0, width: cg.width, height: cg.height))
        }
        return Double(pixels.reduce(0) { $0 + Int($1) }) / Double(max(1, pixels.count))
    }

    func writeRGBPhoto(to url: URL, width: Int, height: Int, subject: CGRect, bg: UInt8 = 40, fg: UInt8 = 200) throws {
        var pixels = [UInt8](repeating: bg, count: width * height * 3)
        for y in Int(subject.minY)..<Int(subject.maxY) {
            for x in Int(subject.minX)..<Int(subject.maxX) {
                let off = (y * width + x) * 3
                pixels[off] = fg; pixels[off + 1] = fg; pixels[off + 2] = fg
            }
        }
        let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24,
                            bytesPerRow: width * 3, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                            provider: CGDataProvider(data: Data(pixels) as CFData)!, decode: nil,
                            shouldInterpolate: false, intent: .defaultIntent)!
        let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, image, nil)
        try check(CGImageDestinationFinalize(dest), "writeRGBPhoto finalized \(url.lastPathComponent)")
    }

    let photo = out.appendingPathComponent("mask-ops-source.png")
    let subjectRect = CGRect(x: 30, y: 20, width: 60, height: 40)
    try writeRGBPhoto(to: photo, width: 240, height: 160, subject: subjectRect)

    func makeVM(_ name: String, url: URL = photo) throws -> RawEditorViewModel {
        let vm = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("mask-ops-\(name)-\(UUID().uuidString)")))
        vm.hasImage = true
        vm.sourceKind = .raster
        vm.sourceFile = .externallyManaged(url)
        return vm
    }
    func renderPreview(_ vm: RawEditorViewModel, settings: RawSettings, isolatedID: String? = nil, label: String) throws -> UIImage {
        vm.updatePreview(settings: settings, includeHistogram: false, quality: .final, isolatedMaskLayerID: isolatedID)
        try wait("render preview (\(label))") { !vm.previewRendering }
        try check(!vm.previewFailed && vm.previewImage != nil,
                  "preview (\(label)) failed=\(vm.previewFailed) hasImg=\(vm.previewImage != nil) status=\(String(describing: vm.statusMessage))")
        return vm.previewImage!
    }

    // 构造一个覆盖主体的栅格蒙版（主体 255，背景 0）。
    var rawMask = [UInt8](repeating: 0, count: 240 * 160)
    for y in 20..<60 { for x in 30..<90 { rawMask[y * 240 + x] = 255 } }
    let encoded = try SubjectMaskDetector.encode(rawMask, width: 240, height: 160)!
    let subjectRaster = LocalMaskRaster(width: 240, height: 160, data: encoded, source: "test/1")!

    var subjectLayer = LocalMaskLayer(id: "subj", name: "主体", enabled: true, inverted: false, amount: 100,
                                      components: [.init(id: "c-subj", payload: .raster(subjectRaster))],
                                      adjustments: LocalMaskAdjustments())
    subjectLayer.adjustments.exposureEv = -3.0

    var bgLayer = LocalMaskLayer(id: "bg", name: "背景", enabled: true, inverted: true, amount: 100,
                                 components: [.init(id: "c-bg", payload: .raster(subjectRaster))],
                                 adjustments: LocalMaskAdjustments())
    bgLayer.adjustments.exposureEv = 2.0

    let vm = try makeVM("main")
    let baseGray = gray(try renderPreview(vm, settings: .default, label: "base"))

    // 1. 选择背景的互补区域、洋红叠加与羽化。
    var bgOnlySettings = RawSettings.default
    bgOnlySettings.localMaskSettings = .init(layers: [bgLayer])
    let bgOnlyGray = gray(try renderPreview(vm, settings: bgOnlySettings, label: "bgOnly"))
    var subjDiff = 0, bgDiff = 0
    for y in 0..<160 {
        for x in 0..<240 {
            let idx = y * 240 + x
            let pt = CGPoint(x: Double(x) + 0.5, y: Double(y) + 0.5)
            let changed = abs(Int(bgOnlyGray[idx]) - Int(baseGray[idx])) > 8
            if subjectRect.contains(pt) { if changed { subjDiff += 1 } }
            else if !subjectRect.insetBy(dx: -2, dy: -2).contains(pt) { if changed { bgDiff += 1 } }
        }
    }
    try check(subjDiff == 0 && bgDiff > 20000,
              "inverted background layer changes background only (\(subjDiff) in subject, \(bgDiff) in bg)")

    vm.updateLocalMaskOverlay(visible: true, settings: bgOnlySettings, layerID: "bg")
    try wait("inverted background magenta overlay") { vm.localMaskOverlayImage != nil }
    var featheredBg = bgOnlySettings
    featheredBg.localMaskSettings.layers[0].components[0].payload = .raster(subjectRaster.feathered(60))
    let featheredGray = gray(try renderPreview(vm, settings: featheredBg, label: "featheredBg"))
    try check(abs(Int(featheredGray[40 * 240 + 31]) - Int(baseGray[40 * 240 + 31])) > 3,
              "feather softens inverted background boundary")

    // 2. 复制并反转后画面逐像素不变。
    var oneLayer = RawSettings.default
    oneLayer.exposure = 0.25
    oneLayer.localMaskSettings = .init(layers: [subjectLayer])
    let beforeDupInv = gray(try renderPreview(vm, settings: oneLayer, label: "beforeDupInv"))
    let dupRes = try oneLayer.localMaskSettings.duplicatingLayer(id: "subj", invert: true, copySuffix: "副本").get()
    var afterDupSettings = oneLayer
    afterDupSettings.localMaskSettings = dupRes.stack
    let afterDupInv = gray(try renderPreview(vm, settings: afterDupSettings, label: "afterDupInv"))
    try check(afterDupInv == beforeDupInv,
              "duplicate and invert leaves rendered photo pixel-for-pixel identical")

    // 3. 只看这一层：画布等于仅含该层的编辑；退出后等于原多图层画面；不污染完成帧缓存；停用图层改滑块画面必变。
    var twoLayer = RawSettings.default
    twoLayer.contrast = 1.15
    var disabledSubj = subjectLayer
    disabledSubj.enabled = false
    twoLayer.localMaskSettings = .init(layers: [disabledSubj, bgLayer])
    let fullNormalGray = gray(try renderPreview(vm, settings: twoLayer, label: "fullNormal"))
    try check(!vm.completedPreviewCache.isEmpty, "normal render populates completedPreviewCache")

    // 单独渲染“只有启用后的 subj 层”的基准画面。
    var expectedSubjOnly = twoLayer
    expectedSubjOnly.localMaskSettings = .init(layers: [subjectLayer])
    let expectedSubjOnlyGray = gray(try renderPreview(try makeVM("ref-subj"), settings: expectedSubjOnly, label: "refSubj"))

    vm.clearMaskIsolationPreviewCaches()
    try check(vm.completedPreviewCache.isEmpty, "entering isolation clears completedPreviewCache")
    let isolatedSettings = twoLayer.isolatingMaskLayer(id: "subj")
    let isolatedGray = gray(try renderPreview(vm, settings: isolatedSettings, isolatedID: "subj", label: "isolated"))
    try check(isolatedGray == expectedSubjOnlyGray && isolatedGray != fullNormalGray,
              "isolated preview matches single-layer edit even when that layer is disabled")
    try check(vm.completedPreviewCache.isEmpty && vm.acceptedPreviewRequest?.isolatedMaskLayerID == "subj",
              "isolated preview frame is never stored in completedPreviewCache")

    // 只看一个停用的图层时，改它的滑块画面必须变（PreviewRequest.covers 不能误判为无需重渲）。
    var twoLayerModified = twoLayer
    twoLayerModified.localMaskSettings.layers[0].adjustments.exposureEv = 2.0
    let isolatedModifiedSettings = twoLayerModified.isolatingMaskLayer(id: "subj")
    let reqBefore = RawEditorViewModel.PreviewRequest(settings: isolatedSettings, quality: .final, includeHistogram: false, longEdge: 1280, isolatedMaskLayerID: "subj")
    let reqAfter = RawEditorViewModel.PreviewRequest(settings: isolatedModifiedSettings, quality: .final, includeHistogram: false, longEdge: 1280, isolatedMaskLayerID: "subj")
    try check(!reqBefore.covers(reqAfter), "changing slider on isolated disabled layer is not skipped by PreviewRequest.covers")
    let isolatedModifiedGray = gray(try renderPreview(vm, settings: isolatedModifiedSettings, isolatedID: "subj", label: "isolatedModified"))
    try check(isolatedModifiedGray != isolatedGray,
              "changing exposure on an isolated disabled layer visibly updates canvas pixels")

    // 4. 导出逐字节相同：正在只看一层时导出，与正常状态下导出，逐字节一致！
    func exportPNG(_ model: RawEditorViewModel, settings: RawSettings) throws -> Data {
        var outData: Data?
        var outErr: Error?
        model.exportPhoto(settings: settings, longEdge: nil, format: .png) { res in
            switch res {
            case .success(let data): outData = data
            case .failure(let err): outErr = err
            }
        }
        try wait("export png") { outData != nil || outErr != nil }
        if let outErr { throw outErr }
        return outData!
    }
    let pngWhileIsolated = try exportPNG(vm, settings: twoLayer)
    vm.clearMaskIsolationPreviewCaches()
    let restoredFullGray = gray(try renderPreview(vm, settings: twoLayer, isolatedID: nil, label: "restoredFull"))
    try check(restoredFullGray == fullNormalGray, "exiting isolation restores original multi-layer preview pixel-for-pixel")
    let pngWithoutIsolation = try exportPNG(vm, settings: twoLayer)
    try check(pngWhileIsolated == pngWithoutIsolation,
              "export while isolating a layer is byte-for-byte identical to normal export")

    // 5. 100% 放大清晰小块：隔离时图块反映隔离层，退出后图块重新渲染为全部图层。
    let largePhoto = out.appendingPathComponent("mask-ops-large.png")
    try writeRGBPhoto(to: largePhoto, width: 2400, height: 1600, subject: CGRect(x: 300, y: 200, width: 600, height: 400))
    let tileVM = try makeVM("tiles", url: largePhoto)
    let tileRequest = PhotoDetailRequest(
        visibleRect: CGRect(x: 0.1, y: 0.1, width: 0.3, height: 0.3),
        overscanRect: CGRect(x: 0.05, y: 0.05, width: 0.4, height: 0.4),
        zoomScale: 2.0, baseScale: 0.5, maxOutputLongEdge: 1024
    )
    _ = try renderPreview(tileVM, settings: twoLayer, isolatedID: nil, label: "tilesNormal")
    tileVM.updateDetailRequest(tileRequest)
    try wait("normal detail tiles") { !tileVM.detailTiles.isEmpty }
    let normalTileMean = meanGray(tileVM.detailTiles[0].cgImage!)

    tileVM.clearMaskIsolationPreviewCaches()
    try check(tileVM.detailTiles.isEmpty && tileVM.detailTileCache.isEmpty,
              "entering isolation evicts detail tile cache")
    _ = try renderPreview(tileVM, settings: isolatedSettings, isolatedID: "subj", label: "tilesIsolated")
    tileVM.updateDetailRequest(tileRequest)
    try wait("isolated detail tiles") { !tileVM.detailTiles.isEmpty }
    let isolatedTileMean = meanGray(tileVM.detailTiles[0].cgImage!)
    try check(abs(isolatedTileMean - normalTileMean) > 5.0,
              "detail tiles reflect isolated layer (\(isolatedTileMean) vs normal \(normalTileMean))")

    tileVM.clearMaskIsolationPreviewCaches()
    _ = try renderPreview(tileVM, settings: twoLayer, isolatedID: nil, label: "tilesRestored")
    tileVM.updateDetailRequest(tileRequest)
    try wait("restored detail tiles") { !tileVM.detailTiles.isEmpty }
    let restoredTileMean = meanGray(tileVM.detailTiles[0].cgImage!)
    try check(abs(restoredTileMean - normalTileMean) < 0.5,
              "exiting isolation restores detail tiles to normal multi-layer pixels (\(restoredTileMean) vs \(normalTileMean))")

    print("PASS: iOS mask layer operations (Select Background, Duplicate/Invert, Show Only This Layer, caches, 100% detail tiles & byte-identical export)")
}
