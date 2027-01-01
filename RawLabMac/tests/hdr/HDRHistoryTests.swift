import RawLabKit
import AppKit
import ImageIO

@main enum HDRHistoryTests {
    static func check(_ value: @autoclosure () -> Bool,_ message: String) { if !value() { fatalError(message) } }
    static func wait(_ message: String, _ ready: () -> Bool) {
        let deadline=Date().addingTimeInterval(30)
        while !ready() && Date()<deadline { RunLoop.main.run(until:Date().addingTimeInterval(0.01)) }
        check(ready(),message)
    }
    static func main() throws {
        let input=URL(fileURLWithPath:CommandLine.arguments[1])
        let root=FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at:root,withIntermediateDirectories:true)
        defer { try? FileManager.default.removeItem(at:root) }
        let model=EditorModel(lookDirectory:root.appendingPathComponent("looks"),editDirectory:root.appendingPathComponent("edits"),
            batchDirectory:root.appendingPathComponent("batch"))
        for cameraProfile in [false, true] {
            let recovery = root.appendingPathComponent("recovery-\(cameraProfile)")
            let model = EditorModel(lookDirectory: recovery.appendingPathComponent("looks"),
                editDirectory: recovery.appendingPathComponent("edits"), batchDirectory: recovery.appendingPathComponent("batch"))
            let recoveryInput = cameraProfile
                ? URL(fileURLWithPath: ProcessInfo.processInfo.environment["RAWLAB_TEST_CAMERA_RAW"]!) : input
            var missing = Adjustments(); missing.hdr = HDRSettings()
            if cameraProfile {
                missing.hdr?.cameraDevelopmentSettings.cameraProfile = HDRCameraProfile(
                    sha256: String(repeating: "f", count: 64), name: "Missing profile")
            } else {
                missing.hdr?.lookSettings = HDRLookSettings(sha256: String(repeating: "e", count: 64), name: "Missing look", strength: 1)
            }
            _ = try model.requireAdjustmentSession()
            try model.editStore!.save(recoveryInput, state: MacPhotoEditState(settings: missing, filmID: ""))
            model.open(recoveryInput)
            wait("Missing HDR resource blocked opening") { !model.importing && !model.busy }
            check(model.file == recoveryInput && model.result != nil && model.settings.hdr == missing.hdr && !model.canExport,
                  "Missing HDR resource was lost or its fallback could be exported")
            check(model.error != nil && model.canApplyHDRCameraDevelopment, "Missing HDR resource did not leave a recovery path")
            model.settings.hdr?.lookSettings = HDRLookSettings()
            model.settings.hdr?.cameraDevelopmentSettings.cameraProfile = nil
            model.schedule(forceExact: true)
            wait("Cleared HDR resources did not render") { !model.busy && !model.previewOutdated }
            check(model.canExport && model.error == nil, "Clearing missing HDR resources did not restore export")
        }
        model.open(input)
        wait("HDR source did not open") { !model.importing && !model.busy && model.result != nil }
        check(model.settings.isHDREditing && model.sourceIsHDR,"new HDR source default missing")
        check(!model.canAutoAdjust && model.autoAdjustDisabledReason == L10n.text("HDR 模式暂不支持自动调整。"),
              "HDR editing mode must disable auto-adjust with clear reason")
        let expected=try RenderEngine().autoExposure(input,settings:model.settings)
        check(expected < 0,"the bright HDR fixture must produce a non-neutral exposure")
        let sdrExposure=model.settings.exposure
        model.settings.set(.exposure,to:expected)
        wait("HDR exposure edit did not finish") { !model.busy }
        check(model.settings.hdr?.exposure==expected && model.settings.exposure==sdrExposure,"HDR exposure edit changed the wrong rendition")
        check(model.saveEdits(),"first HDR edit did not save")
        let revision=model.editRevision
        model.settings.set(.exposure,to:expected)
        check(model.editRevision==revision,"identical exposure added an edit")
        model.undoAdjustment()
        check(model.settings.isHDREditing && model.settings.hdr?.exposure==0,"undo of the first HDR edit restored SDR defaults")
        model.redoAdjustment()
        check(model.settings.isHDREditing && model.settings.hdr?.exposure==expected,"redo lost HDR exposure edit")
        let restored=EditorModel(lookDirectory:root.appendingPathComponent("looks"),editDirectory:root.appendingPathComponent("edits"),
            batchDirectory:root.appendingPathComponent("batch"))
        restored.open(input)
        wait("saved HDR source did not reopen") { !restored.importing && restored.result != nil }
        check(restored.settings.hdr?.exposure==expected,"reopening lost HDR exposure edit")
        let sdr=root.appendingPathComponent("replaced-source.png")
        let destination=CGImageDestinationCreateWithURL(sdr as CFURL,"public.png" as CFString,1,nil)!
        CGImageDestinationAddImage(destination,model.result!.image,nil)
        check(CGImageDestinationFinalize(destination),"SDR replacement fixture could not be written")
        var invalid=Adjustments(); invalid.hdr=HDRSettings()
        try model.editStore!.save(sdr,state:MacPhotoEditState(settings:invalid,filmID:""))
        model.open(sdr)
        check(model.file==input && model.sourceIsHDR,"an HDR record on a non-HDR file replaced the current canvas before decode failed")
        let next=root.appendingPathComponent("next.jpg")
        try FileManager.default.copyItem(at:input,to:next)
        model.settings.set(.exposure,to:3)
        check(model.saveEdits(),"could not save the exposure before switching photos")
        model.open(next)
        wait("switching photos did not finish") { !model.importing && model.file==next }
        let previous=try model.editStore!.readState(for:input)
        check(previous.state?.settings.hdr?.exposure==3 && model.settings.hdr?.exposure==0,
              "switching photos lost the saved HDR exposure or leaked it to the next photo")
        print("PASS Mac HDR exposure history, undo/redo and reopening preserve the source default mode")

        let fixture = URL(fileURLWithPath: ProcessInfo.processInfo.environment["RAWLAB_TEST_CAMERA_RAW"]!)
        let camera = root.appendingPathComponent("source.dng"), target = root.appendingPathComponent("target.dng")
        for url in [camera, target] { try FileManager.default.copyItem(at: fixture, to: url) }
        model.open(camera)
        wait("Bayer source did not open") { model.file == camera && model.canExport }
        model.setHDREditing(true)
        wait("Bayer source did not enter HDR") { model.settings.isHDREditing && model.canExport }
        check(model.sourceIsBayerHDR && model.adjustmentTransferFields.contains(.hdrCameraDevelopment), "Bayer source lost its transfer scope")
        var development = HDRCameraDevelopmentSettings(); development.fbddLevel = 2
        model.applyHDRCameraDevelopment(development)
        wait("Bayer source edit did not commit") { model.settings.hdr?.cameraDevelopmentSettings.fbddLevel == 2 && model.canExport }
        let payload = try model.copyAdjustments(scope: .custom([.hdrCameraDevelopment]))

        model.open(target)
        wait("Bayer target did not open") { model.file == target && model.canExport }
        model.setHDREditing(true)
        wait("Bayer target did not enter HDR") { model.settings.isHDREditing && model.canExport }
        let before = try model.editStore!.readState(for: target)
        let mixed = try model.prepareAdjustmentPaste(payload: payload, targets: [target, next])
        check(mixed.targets.count == 2 && mixed.targets[0].error == nil && mixed.targets[1].error != nil,
              "Camera transfer accepted the gain-map target or rejected the Bayer target")
        model.applyAdjustmentPaste(mixed)
        let unchanged = try model.editStore!.readState(for: target)
        check(unchanged == before, "Failed camera transfer wrote the compatible target before review")

        let prepared = try model.prepareAdjustmentPaste(payload: payload, targets: [target])
        model.applyAdjustmentPaste(prepared)
        let saved = try model.editStore!.readState(for: target)
        check(saved.state?.settings.hdr?.cameraDevelopmentSettings.fbddLevel == 2 &&
              saved.state?.settings.hdr?.processingVersion == 1, "Camera paste did not persist the FBDD edit at rendering version 1")
        print("PASS Mac camera HDR clipboard, Bayer native preflight, incompatible target blocking and persisted FBDD")

        let hslInput = root.appendingPathComponent("hsl-target.jpg")
        try FileManager.default.copyItem(at: input, to: hslInput)
        let hslModel = EditorModel(lookDirectory: root.appendingPathComponent("hsl-looks"),
            editDirectory: root.appendingPathComponent("hsl-edits"), batchDirectory: root.appendingPathComponent("hsl-batch"))
        hslModel.open(hslInput)
        wait("HDR target source did not open") { !hslModel.importing && !hslModel.busy && hslModel.result != nil }
        check(hslModel.settings.isHDREditing && hslModel.referenceSource(hslInput).hdrFingerprint != nil,
              "the gain-map fixture has no HDR fingerprint")
        hslModel.schedule(forceExact: true)
        wait("HDR target preview was not accepted") { !hslModel.busy && !hslModel.previewOutdated && hslModel.hslAcceptedRequest != nil }
        hslModel.selectAdjustmentTool(.hsl); hslModel.hslTargetEnabled = true
        hslModel.beginHSLTarget(CGPoint(x: 0.5, y: 0.5))
        check(hslModel.hslTargetNotice != .stale && hslModel.hslTargetInteraction.isWaiting,
              "an accepted gain-map preview was reported as changed before target sampling")
        wait("HDR target sampling did not finish") { !hslModel.hslTargetInteraction.isWaiting }
        check(hslModel.hslTargetNotice != .stale, "HDR target sampling reported a changed preview")
        hslModel.endHSLTarget()
        wait("HDR target edit did not render") { !hslModel.busy && !hslModel.previewOutdated && hslModel.hslAcceptedSettings == hslModel.settings }
        try FileManager.default.setAttributes([.modificationDate: Date().addingTimeInterval(60)], ofItemAtPath: hslInput.path)
        hslModel.beginHSLTarget(CGPoint(x: 0.5, y: 0.5))
        check(hslModel.hslTargetNotice == .stale && !hslModel.hslTargetInteraction.isWaiting,
              "a rewritten gain-map source did not report a changed preview")
        print("PASS Mac HDR gain-map target sampling uses the HDR source identity")
    }
}
