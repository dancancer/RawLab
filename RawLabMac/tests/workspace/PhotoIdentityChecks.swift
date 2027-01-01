import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

// 验证 Mac 端“编辑跟着照片走”：改名、移动、复制、整夹改名、仅改时间、副本独立、重置不复活、立即保存与 CLI 舍入差、并发副本保存隔离。
@MainActor
enum PhotoIdentityChecks {
    static func check(_ condition: Bool, _ message: String) throws {
        guard condition else {
            throw NSError(domain: "PhotoIdentityChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
        }
    }

    static func writeSyntheticPNG(to url: URL, seed: UInt8, width: Int = 32, height: Int = 32) throws {
        var bytes = [UInt8](repeating: 0, count: width * height * 3)
        for y in 0..<height {
            for x in 0..<width {
                let idx = (y * width + x) * 3
                bytes[idx] = UInt8((Int(seed) &* 37 &+ x &* 7 &+ y &* 3) & 0xff)
                bytes[idx + 1] = UInt8((Int(seed) &* 53 &+ x &* 5 &+ y &* 11) & 0xff)
                bytes[idx + 2] = UInt8((Int(seed) &* 71 &+ x &* 13 &+ y &* 17) & 0xff)
            }
        }
        let cg = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: width * 3,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(bytes) as CFData)!,
            decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        guard let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else {
            throw NSError(domain: "PhotoIdentityChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "failed to create PNG destination"])
        }
        CGImageDestinationAddImage(dest, cg, nil)
        try check(CGImageDestinationFinalize(dest), "failed to finalize PNG at \(url.path)")
    }

    static func makeModel(base: URL) -> EditorModel {
        let model = EditorModel(
            lookDirectory: base.appendingPathComponent("Looks", isDirectory: true),
            editDirectory: base.appendingPathComponent("Edits", isDirectory: true),
            batchDirectory: base.appendingPathComponent("Batch", isDirectory: true),
            presetDirectory: base.appendingPathComponent("Presets", isDirectory: true)
        )
        // 测试里由用例自己控制补算，不让默认 5 秒定时器和用例抢句柄。
        model.editStore?.stopPhotoIdentityBackfill()
        return model
    }

    static func runBackfillToCompletion(_ store: MacEditPersistence) throws {
        let done = DispatchSemaphore(value: 0)
        final class ErrBox: @unchecked Sendable {
            let lock = NSLock()
            var failed = false
        }
        let box = ErrBox()
        store.startPhotoIdentityBackfill(
            initialDelay: 0,
            stepInterval: 0,
            maxItemsPerStep: 32,
            onFinished: { err in
                box.lock.withLock { box.failed = err }
                done.signal()
            }
        )
        try check(done.wait(timeout: .now() + 10) == .success, "backfill helper timed out")
        try check(!box.lock.withLock { box.failed }, "backfill helper finished with error")
    }

    static func run(root: URL) throws {
        RawLabNativeBootstrap.registerAll()
        try testRenameMoveCopyFolderRenameAndMtimePreserveEditsAndSnapshots(root: root)
        try testCopiesDivergeIndependentlyAndResetDoesNotResurrect(root: root)
        try testImmediateSaveAfterMoveAndCLIRoundingRecord(root: root)
        try testConcurrentSiblingCopyEditDoesNotBreakUnmodifiedOpenPhotoSave(root: root)
        print("PASS: Mac photo identity core persistence and open/save checks")
    }

    private static func testRenameMoveCopyFolderRenameAndMtimePreserveEditsAndSnapshots(root: URL) throws {
        let base = root.appendingPathComponent("id-moves", isDirectory: true)
        let folderA = base.appendingPathComponent("AlbumA", isDirectory: true)
        let folderB = base.appendingPathComponent("AlbumB", isDirectory: true)
        try FileManager.default.createDirectory(at: folderA, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: folderB, withIntermediateDirectories: true)

        let orig = folderA.appendingPathComponent("shot-01.png")
        try writeSyntheticPNG(to: orig, seed: 11)

        do {
            let editor = makeModel(base: base)
            editor.open(orig)
            editor.settings.exposure = 0.85
            try check(editor.saveEdits(), "initial save should succeed")
            let snap = editor.createEditSnapshot(name: "Warm Daylight")
            try check(snap != nil, "creating named snapshot should succeed")
            // 跑完空闲补算，模拟正常使用后指纹入库再搬家。
            try runBackfillToCompletion(editor.editStore!)
        }

        // 1. 仅改修改时间
        let oldAttrs = try FileManager.default.attributesOfItem(atPath: orig.path)
        let oldMtime = (oldAttrs[.modificationDate] as? Date) ?? Date()
        try FileManager.default.setAttributes([.modificationDate: oldMtime.addingTimeInterval(180)], ofItemAtPath: orig.path)
        do {
            let editor = makeModel(base: base)
            editor.open(orig)
            try check(abs(editor.settings.exposure - 0.85) < 1e-6, "mtime change must preserve edits")
            try check(editor.editSnapshots.contains(where: { $0.name == "Warm Daylight" }), "mtime change must preserve named snapshots")
        }

        // 2. 改名
        let renamed = folderA.appendingPathComponent("shot-01-renamed.png")
        try FileManager.default.moveItem(at: orig, to: renamed)
        do {
            let editor = makeModel(base: base)
            editor.open(renamed)
            try check(abs(editor.settings.exposure - 0.85) < 1e-6, "rename must preserve edits")
            try check(editor.editSnapshots.contains(where: { $0.name == "Warm Daylight" }), "rename must preserve named snapshots")
        }

        // 3. 移动到别的文件夹
        let moved = folderB.appendingPathComponent("shot-01-moved.png")
        try FileManager.default.moveItem(at: renamed, to: moved)
        do {
            let editor = makeModel(base: base)
            editor.open(moved)
            try check(abs(editor.settings.exposure - 0.85) < 1e-6, "move must preserve edits")
            try check(editor.editSnapshots.contains(where: { $0.name == "Warm Daylight" }), "move must preserve named snapshots")
        }

        // 4. 复制副本
        let copied = folderA.appendingPathComponent("shot-01-copy.png")
        try FileManager.default.copyItem(at: moved, to: copied)
        do {
            let editor = makeModel(base: base)
            editor.open(copied)
            try check(abs(editor.settings.exposure - 0.85) < 1e-6, "copy must inherit edits")
            try check(editor.editSnapshots.contains(where: { $0.name == "Warm Daylight" }), "copy must inherit named snapshots")
        }

        // 5. 文件夹整体改名
        let folderRenamed = base.appendingPathComponent("AlbumB-Renamed", isDirectory: true)
        try FileManager.default.moveItem(at: folderB, to: folderRenamed)
        let insideRenamedFolder = folderRenamed.appendingPathComponent("shot-01-moved.png")
        do {
            let editor = makeModel(base: base)
            editor.open(insideRenamedFolder)
            try check(abs(editor.settings.exposure - 0.85) < 1e-6, "folder rename must preserve edits")
            try check(editor.editSnapshots.contains(where: { $0.name == "Warm Daylight" }), "folder rename must preserve named snapshots")
        }
    }

    private static func testCopiesDivergeIndependentlyAndResetDoesNotResurrect(root: URL) throws {
        let base = root.appendingPathComponent("id-copies-reset", isDirectory: true)
        let orig = base.appendingPathComponent("orig.png")
        let copy = base.appendingPathComponent("copy.png")
        try writeSyntheticPNG(to: orig, seed: 22)

        do {
            let editor = makeModel(base: base)
            editor.open(orig)
            editor.settings.exposure = 0.6
            try check(editor.saveEdits(), "orig save should succeed")
            try runBackfillToCompletion(editor.editStore!)
        }

        try FileManager.default.copyItem(at: orig, to: copy)
        do {
            let editor = makeModel(base: base)
            editor.open(copy)
            try check(abs(editor.settings.exposure - 0.6) < 1e-6, "copy should start with orig exposure")
            editor.settings.exposure = 1.4
            try check(editor.saveEdits(), "copy edit save should succeed")

            editor.open(orig)
            try check(abs(editor.settings.exposure - 0.6) < 1e-6, "orig must keep its own exposure after copy changed")
            editor.settings.exposure = -0.5
            try check(editor.saveEdits(), "orig edit save should succeed")
        }

        // 重开确认副本与原片各自独立。
        do {
            let editor = makeModel(base: base)
            editor.open(orig)
            try check(abs(editor.settings.exposure - (-0.5)) < 1e-6, "orig should remain -0.5")
            editor.open(copy)
            try check(abs(editor.settings.exposure - 1.4) < 1e-6, "copy should remain 1.4")

            // 重置 copy，并移动到新路径，确认不会复活旧调整。
            let session = try editor.requireAdjustmentSession()
            _ = try session.resetToUnmodified(copy)
        }

        let movedAfterReset = base.appendingPathComponent("copy-moved-after-reset.png")
        try FileManager.default.moveItem(at: copy, to: movedAfterReset)
        do {
            let editor = makeModel(base: base)
            editor.open(movedAfterReset)
            try check(editor.committedEdit?.state == nil && abs(editor.settings.exposure) < 1e-6,
                      "reset photo moved to a new path must stay unmodified, got exposure=\(editor.settings.exposure)")
        }
    }

    private static func testImmediateSaveAfterMoveAndCLIRoundingRecord(root: URL) throws {
        let base = root.appendingPathComponent("id-immediate-save", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let p1 = base.appendingPathComponent("move-src.png")
        let p2 = base.appendingPathComponent("move-dst.png")
        try writeSyntheticPNG(to: p1, seed: 33)

        do {
            let editor = makeModel(base: base)
            editor.open(p1)
            editor.settings.exposure = 0.5
            try check(editor.saveEdits(), "initial save before move")
            try runBackfillToCompletion(editor.editStore!)
        }
        try FileManager.default.moveItem(at: p1, to: p2)

        // 搬家后打开立刻修改再保存：不能出现过期错误。
        do {
            let editor = makeModel(base: base)
            editor.open(p2)
            try check(abs(editor.settings.exposure - 0.5) < 1e-6, "moved photo should restore 0.5")
            editor.settings.exposure = 1.15
            try check(editor.saveEdits() && editor.saveError == nil,
                      "immediate save after opening moved photo must succeed, saveError=\(editor.saveError ?? "nil")")
            let persisted = try MacEditPersistence(directory: editsDir).readState(for: p2)
            try check(abs((persisted.state?.settings.exposure ?? 0) - 1.15) < 1e-6, "immediate save must persist 1.15")
        }

        // 命令行写过的记录：modified 有约 400ns 舍入差且 fileNumber 为 0。
        let cliPhoto = base.appendingPathComponent("cli-rounding.png")
        try writeSyntheticPNG(to: cliPhoto, seed: 44)
        let actualIdentity = try OriginalFileIdentity(cliPhoto)
        let cliIdentity = OriginalFileIdentity(
            path: actualIdentity.path,
            size: actualIdentity.size,
            modified: Date(timeIntervalSinceReferenceDate: actualIdentity.modified.timeIntervalSinceReferenceDate + 400e-9),
            fileNumber: 0
        )
        let rawStore = try RawLabCoreBackends.editStore!.open(directory: editsDir, isMac: true)!
        var cliAdj = Adjustments(); cliAdj.exposure = 0.7
        let cliState = MacPhotoEditState(settings: cliAdj, filmID: "")
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        let cliIdStr = String(decoding: try encoder.encode(cliIdentity), as: UTF8.self)
        let cliStateStr = String(decoding: try encoder.encode(cliState), as: UTF8.self)
        let cliJSONStr = "{\"identity\":\(cliIdStr),\"state\":\(cliStateStr)}"
        try rawStore.upsertEdit(photoKey: actualIdentity.path, recordJSON: cliJSONStr)

        do {
            let store = try MacEditPersistence(directory: editsDir)
            let readBack = try store.readState(for: cliPhoto)
            try check(abs((readBack.state?.settings.exposure ?? 0) - 0.7) < 1e-6,
                      "CLI record with sub-microsecond rounding diff must be readable")
            var transferred = cliAdj; transferred.exposure = 0.95
            let savedTransferred = try store.saveTransferredState(
                MacPhotoEditState(settings: transferred, filmID: ""),
                expected: readBack
            )
            try check(abs((savedTransferred.state?.settings.exposure ?? 0) - 0.95) < 1e-6,
                      "saveTransferredState on CLI-rounded record must not fail with expired")

            // 重新写回 CLI 舍入记录，验证 EditorModel 打开后直接改一下再保存同样成功。
            try rawStore.upsertEdit(photoKey: actualIdentity.path, recordJSON: cliJSONStr)
            let editor = makeModel(base: base)
            editor.open(cliPhoto)
            try check(abs(editor.settings.exposure - 0.7) < 1e-6, "EditorModel should open CLI-rounded record")
            editor.settings.exposure = 1.35
            try check(editor.saveEdits() && editor.saveError == nil,
                      "EditorModel save after opening CLI-rounded record must succeed, saveError=\(editor.saveError ?? "nil")")
            let finalRead = try MacEditPersistence(directory: editsDir).readState(for: cliPhoto)
            try check(abs((finalRead.state?.settings.exposure ?? 0) - 1.35) < 1e-6, "final CLI-rounded edit must persist 1.35")
        }
    }

    private static func testConcurrentSiblingCopyEditDoesNotBreakUnmodifiedOpenPhotoSave(root: URL) throws {
        let base = root.appendingPathComponent("id-concurrent-sibling", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let photoA = base.appendingPathComponent("photo-a.png")
        let photoB = base.appendingPathComponent("photo-b.png")
        try writeSyntheticPNG(to: photoA, seed: 55)
        try FileManager.default.copyItem(at: photoA, to: photoB)

        // 甲照片打开，尚无调整。
        let editor = makeModel(base: base)
        editor.open(photoA)
        try check(editor.committedEdit?.state == nil, "photoA should initially be unmodified")
        let initialExpectedA = editor.committedEdit!

        // 模拟另一个进程给相同副本乙存了调整并带有指纹。
        do {
            let otherProcStore = try MacEditPersistence(directory: editsDir)
            var bAdj = Adjustments(); bAdj.exposure = 1.75
            try otherProcStore.save(photoB, state: MacPhotoEditState(settings: bAdj, filmID: ""))
            try runBackfillToCompletion(otherProcStore)
        }

        // 先测带 expected 的写入路径（saveTransferredState）：写路径只按位置取，绝不把乙的调整拉过来导致过期。
        do {
            var aFirst = Adjustments(); aFirst.exposure = -0.25
            let saved = try editor.editStore!.saveTransferredState(
                MacPhotoEditState(settings: aFirst, filmID: ""),
                expected: initialExpectedA
            )
            try check(abs((saved.state?.settings.exposure ?? 0) - (-0.25)) < 1e-6,
                      "saveTransferredState on unmodified A must not pull sibling B's edits")
            // 恢复 A 为未编辑以便继续测 EditorModel.saveEdits()
            _ = try editor.editStore!.resetToUnmodified(photoA)
        }

        // 再测 EditorModel 正常改动并保存甲：成功且内容是用户刚改的。
        editor.settings.exposure = -0.45
        try check(editor.saveEdits() && editor.saveError == nil,
                  "saving user edit on open photoA must succeed even after sibling B was edited externally, saveError=\(editor.saveError ?? "nil")")

        let verifyStore = try MacEditPersistence(directory: editsDir)
        let savedA = try verifyStore.readState(for: photoA)
        let savedB = try verifyStore.readState(for: photoB)
        try check(abs((savedA.state?.settings.exposure ?? 0) - (-0.45)) < 1e-6,
                  "photoA must contain user's -0.45 edit, not sibling B's 1.75")
        try check(abs((savedB.state?.settings.exposure ?? 0) - 1.75) < 1e-6,
                  "photoB must retain its own 1.75 edit")
    }
}
