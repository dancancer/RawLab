import Combine
import CoreGraphics
import Foundation
import Observation
import RawLabKit

/// 「选择物体」工具在 iPhone / iPad 上的状态：状态机、当前拖拽框、模型下载状态与后台续传标记。
@Observable
final class ObjectSelectTool {
    struct Drag: Equatable {
        let start: CGPoint
        var end: CGPoint
        /// 离开过触摸阈值后不再算点。
        var moved = false
    }

    var state = ObjectSelectState()
    var slow = false
    var modelState = AIModelPackageState.unavailable
    /// 计费网络下第一次点击“下载模型”先提示，第二次点击真正开始下载。
    var meteredNetworkPromptPending = false
    var drag: Drag?
    @ObservationIgnored var fingerDown = false
    private var panTipOpen = false

    static let panTipHiddenKey = "masks.selectObject.panTip.hidden"

    @ObservationIgnored var defaults: UserDefaults = .standard
    @ObservationIgnored var downloadRequestedByUser = false
    @ObservationIgnored var meteredDownloadAllowed = false
    @ObservationIgnored var isInBackground = false
    @ObservationIgnored var resumeDownloadOnActive = false
    @ObservationIgnored var isCommittingLayer = false
    @ObservationIgnored var pendingDetailRestoreAfterOpen = false

    @ObservationIgnored var overridePackage: (() -> ObjectMaskModelPackage?)?
    @ObservationIgnored var overrideCore: ((ObjectMaskModelPackage?) -> ObjectMaskCore?)?
    @ObservationIgnored var resolvedPackage = false
    @ObservationIgnored var cachedPackage: ObjectMaskModelPackage?
    @ObservationIgnored var resolvedCore = false
    @ObservationIgnored var cachedCore: ObjectMaskCore?

    @ObservationIgnored var runner: ObjectMaskRunner?
    @ObservationIgnored var slowTimer: DispatchWorkItem?
    @ObservationIgnored var overlayGeometry: GeometrySettings?
    @ObservationIgnored var modelObserver: AnyCancellable?

    var hint: ObjectSelectState.Hint? { state.hint(slow: slow) }

    /// 每次打开工具时显示，本次关闭后不再弹出；不支持或未安装模型时不显示。
    var showsPanTip: Bool {
        panTipOpen && state.isOpen && state.hint(slow: false) != .modelMissing
    }

    func resetPanTip() {
        panTipOpen = !defaults.bool(forKey: Self.panTipHiddenKey)
    }

    func closePanTip(forever: Bool = false) {
        if forever {
            defaults.set(true, forKey: Self.panTipHiddenKey)
        }
        panTipOpen = false
    }

    func resetOverrides(
        package: (() -> ObjectMaskModelPackage?)? = nil,
        core: ((ObjectMaskModelPackage?) -> ObjectMaskCore?)? = nil,
        defaults: UserDefaults = .standard
    ) {
        modelObserver = nil
        runner = nil
        slowTimer?.cancel()
        slowTimer = nil
        slow = false
        self.defaults = defaults
        overridePackage = package
        overrideCore = core
        resolvedPackage = false
        cachedPackage = nil
        resolvedCore = false
        cachedCore = nil
        modelState = .unavailable
        meteredNetworkPromptPending = false
        downloadRequestedByUser = false
        meteredDownloadAllowed = false
        isInBackground = false
        resumeDownloadOnActive = false
        isCommittingLayer = false
        pendingDetailRestoreAfterOpen = false
        panTipOpen = false
        fingerDown = false
        drag = nil
        state = ObjectSelectState()
    }
}

extension EditorCoordinator {
    var objectSelect: ObjectSelectTool { toolState.objectSelect }

    var isObjectSelectSupported: Bool {
        resolveObjectSelectCore() != nil
    }

    var canSelectObject: Bool {
        localMaskToolActive && !isSelectingSubject && !objectSelect.state.isOpen && isObjectSelectSupported
            && workingSettings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    var canUndoEditorDraft: Bool {
        objectSelect.state.canStepBack || workspaceDraft?.canUndo == true
    }

    func configureObjectSelectForTesting(
        package: (() -> ObjectMaskModelPackage?)? = nil,
        core: ((ObjectMaskModelPackage?) -> ObjectMaskCore?)? = nil,
        defaults: UserDefaults = .standard
    ) {
        objectSelect.resetOverrides(package: package, core: core, defaults: defaults)
    }

    func selectObject() {
        guard canSelectObject else { return }
        exitMaskLayerIsolation(reschedule: true)
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        followObjectMaskModel()
        if case .failed(.expensiveNetworkUnavailable, _, _) = objectSelect.modelState {
            objectSelect.meteredNetworkPromptPending = true
        } else {
            objectSelect.meteredNetworkPromptPending = false
        }
        objectSelect.resetPanTip()
        let photo = objectMaskPhoto
        let hasRoom = workingSettings.localMaskSettings.hasRoomForObjectMask
        changeObjectSelect { $0.open(photo, hasRoom: hasRoom) }
    }

    func finishObjectSelect() {
        changeObjectSelect { $0.finish() }
    }

    /// 「取消」按钮或左滑/返回：正在拖框时先只取消本次拖动；否则取消未完成的下载并收起工具。
    func cancelObjectSelect() {
        guard objectSelect.drag == nil else {
            objectSelect.drag = nil
            return
        }
        objectSelect.meteredNetworkPromptPending = false
        objectSelect.meteredDownloadAllowed = false
        objectSelect.downloadRequestedByUser = false
        objectSelect.resumeDownloadOnActive = false
        if objectSelect.state.isOpen, objectSelect.modelState.isBusy {
            resolveObjectSelectPackage()?.manager.cancelDownload()
        }
        closeObjectSelect()
    }

    /// 切换到其他工具、提交/放弃草稿：未按完成视作取消，已开始的模型下载在后台继续。
    func closeObjectSelect() {
        objectSelect.meteredNetworkPromptPending = false
        guard objectSelect.state.isOpen else { return }
        changeObjectSelect { $0.cancel() }
    }

    func leaveObjectSelect() {
        objectSelect.meteredNetworkPromptPending = false
        changeObjectSelect { $0.leave() }
    }

    func stepBackObjectSelect() {
        changeObjectSelect { $0.stepBack() }
    }

    func downloadObjectSelectModel(isExpensiveNetwork: Bool = false) {
        guard !objectSelect.modelState.isBusy else { return }
        if isExpensiveNetwork && !objectSelect.meteredNetworkPromptPending && !objectSelect.meteredDownloadAllowed {
            objectSelect.meteredNetworkPromptPending = true
            return
        }
        if isExpensiveNetwork || objectSelect.meteredNetworkPromptPending {
            objectSelect.meteredDownloadAllowed = true
        }
        objectSelect.meteredNetworkPromptPending = false
        objectSelect.downloadRequestedByUser = true
        objectSelect.resumeDownloadOnActive = false
        resolveObjectSelectPackage()?.manager.startDownload(
            allowsExpensiveNetworkAccess: objectSelect.meteredDownloadAllowed
        )
    }

    /// 网络不按流量计费时收回计费提问；否则在 Wi-Fi 上点「下载模型」会被记成同意以后用移动数据。
    func objectSelectNetworkIsNotExpensive() {
        guard objectSelect.meteredNetworkPromptPending, !objectSelect.modelState.isBusy else { return }
        objectSelect.meteredNetworkPromptPending = false
        resolveObjectSelectPackage()?.manager.refresh()
    }

    /// 每次照片设置变化后同步检查镜头标记、X3F 模式、HDR 与几何变化（C3）。
    func updateObjectSelectPhoto() {
        guard objectSelect.state.isOpen else { return }
        let current = workingSettings
        guard !current.isHDREditing else {
            leaveObjectSelect()
            return
        }
        let photo = objectMaskPhoto
        changeObjectSelect { $0.photoChanged(photo) }
        if objectSelect.overlayGeometry != current.geometrySettings {
            refreshObjectOverlay()
        }
    }

    /// iOS 后台不允许执行 GPU 推理：进入 `.background` 挂起会话并暂停临时会话下载（保留分片）。
    func suspendObjectSelectForBackground() {
        let tool = objectSelect
        tool.isInBackground = true
        tool.fingerDown = false
        tool.drag = nil
        if tool.modelState.isBusy {
            tool.resumeDownloadOnActive = tool.downloadRequestedByUser
            resolveObjectSelectPackage()?.manager.cancelDownload()
        } else if tool.downloadRequestedByUser && !tool.modelState.isInstalled && !tool.meteredNetworkPromptPending {
            tool.resumeDownloadOnActive = true
        }
        if tool.state.isOpen {
            changeObjectSelect { $0.suspend() }
        } else {
            leaveObjectSelect()
        }
    }

    /// 回到 `.active` 时恢复会话，并在用户未取消的前提下按先前计费授权自动接续未完成的模型下载。
    func resumeObjectSelectFromBackground() {
        let tool = objectSelect
        guard tool.isInBackground else { return }
        tool.isInBackground = false
        if (tool.resumeDownloadOnActive || tool.downloadRequestedByUser),
           !tool.modelState.isInstalled,
           !tool.meteredNetworkPromptPending {
            if !tool.modelState.isBusy {
                tool.resumeDownloadOnActive = false
                resolveObjectSelectPackage()?.manager.startDownload(
                    allowsExpensiveNetworkAccess: tool.meteredDownloadAllowed
                )
            } else {
                tool.resumeDownloadOnActive = true
            }
        }
        changeObjectSelect { $0.resume() }
    }

    /// 内存告警：后台不触发 GPU 推理；前台打开时挂起再恢复并重绘选区（ViewModel 告警回调会清空叠加缓存）；关闭时释放模型会话。
    func handleObjectSelectMemoryWarning() {
        guard !objectSelect.isInBackground else { return }
        guard objectSelect.state.isOpen else {
            leaveObjectSelect()
            return
        }
        changeObjectSelect { $0.suspend() + $0.resume() }
        refreshObjectOverlay()
        DispatchQueue.main.async { [weak self] in
            guard let self, self.objectSelect.state.isOpen else { return }
            self.refreshObjectOverlay()
        }
    }

    func changeObjectSelect(_ change: (inout ObjectSelectState) -> [ObjectSelectState.Effect]) {
        let tool = objectSelect
        let wasOpen = tool.state.isOpen
        let previousSelection = tool.state.selection
        var state = tool.state
        let effects = change(&state)
        let selectionChanged = state.selection != previousSelection
        let openChanged = state.isOpen != wasOpen
        if state != tool.state { tool.state = state }
        if !state.isOpen {
            tool.drag = nil
            tool.fingerDown = false
            if openChanged {
                tool.meteredNetworkPromptPending = false
            }
        }
        if !tool.isCommittingLayer, selectionChanged || openChanged {
            refreshObjectOverlay()
        }
        updateObjectSelectTimer()
        if state.hint(slow: false) == .modelMissing, tool.modelState.isInstalled {
            resolveObjectSelectPackage()?.manager.refresh()
        }
        effects.forEach(performObjectSelectEffect)
        if tool.pendingDetailRestoreAfterOpen, !tool.state.isOpening, !tool.isInBackground {
            tool.pendingDetailRestoreAfterOpen = false
            backend?.restoreObjectMaskDetailIfNeeded()
        }
    }

    private static let emptyObjectPhotoRevision = UUID(uuidString: "00000000-0000-0000-0000-000000000000")!

    var objectMaskPhoto: ObjectMaskPhoto {
        let current = workingSettings
        return ObjectMaskPhoto(
            revision: backend?.sourceRevision ?? Self.emptyObjectPhotoRevision,
            lens: subjectMaskLensMark(of: current),
            x3fMode: current.x3fMode
        )
    }

    func refreshObjectOverlay() {
        let tool = objectSelect
        let current = workingSettings
        tool.overlayGeometry = current.geometrySettings
        guard tool.state.isOpen else {
            if localMasksSelected && maskOverlayVisible && !current.isHDREditing && !current.localMaskSettings.isEmpty {
                backend?.updateObjectSelectOverlay(settings: current, layerID: maskOverlayLayerID, fineEdge: false)
            } else {
                backend?.updateObjectSelectOverlay(settings: nil, layerID: nil, fineEdge: false)
            }
            return
        }
        guard let selection = tool.state.selection else {
            backend?.updateObjectSelectOverlay(settings: nil, layerID: nil, fineEdge: false)
            return
        }
        let layerID = "object-select-preview"
        let component = LocalMaskComponent(
            id: "object-select-comp",
            op: .add,
            enabled: true,
            inverted: false,
            opacity: 100,
            payload: .raster(selection.raster)
        )
        let layer = LocalMaskLayer(
            id: layerID,
            name: "",
            enabled: true,
            inverted: false,
            amount: 100,
            components: [component],
            adjustments: LocalMaskAdjustments()
        )
        var shown = current
        shown.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        backend?.updateObjectSelectOverlay(settings: shown, layerID: layerID, fineEdge: selection.hasFineEdge)
    }

    // MARK: - 内部执行与监听

    private func resolveObjectSelectPackage() -> ObjectMaskModelPackage? {
        let tool = objectSelect
        if !tool.resolvedPackage {
            tool.cachedPackage = tool.overridePackage != nil ? tool.overridePackage?() : backend?.objectMaskPackage
            tool.resolvedPackage = true
        }
        return tool.cachedPackage
    }

    private func resolveObjectSelectCore() -> ObjectMaskCore? {
        let tool = objectSelect
        if !tool.resolvedCore {
            let pkg = resolveObjectSelectPackage()
            tool.cachedCore = tool.overrideCore != nil ? tool.overrideCore?(pkg) : backend?.makeObjectMaskCore(package: pkg)
            tool.resolvedCore = true
        }
        return tool.cachedCore
    }

    private func performObjectSelectEffect(_ effect: ObjectSelectState.Effect) {
        if case .write(let ticket, let selection) = effect {
            writeObject(ticket, selection)
            return
        }
        guard let core = resolveObjectSelectCore() else { return }
        let runner = objectSelect.runner ?? ObjectMaskRunner(core: core) { [weak self] change in
            self?.changeObjectSelect(change)
        }
        objectSelect.runner = runner
        runner.perform(
            effect,
            picture: { [weak self] request, deliver in
                self?.loadObjectPicture(request, deliver)
            },
            free: workingSettings.localMaskSettings.freeRasterBudget
        )
    }

    private func loadObjectPicture(_ request: SubjectMaskRequest, _ deliver: @escaping (Result<CGImage, Error>) -> Void) {
        guard let backend, backend.hasImage else {
            deliver(.failure(ObjectMaskFailure.failed))
            return
        }
        objectSelect.pendingDetailRestoreAfterOpen = true
        backend.loadObjectMaskPicture(settings: workingSettings, request: request, deliver: deliver)
    }

    private func writeObject(_ ticket: ObjectSelectState.Ticket, _ selection: ObjectSelection) {
        guard objectSelect.state.mayWrite(ticket, photo: objectMaskPhoto) else { return }
        guard canWriteDetectedMask else {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
                self?.writeObject(ticket, selection)
            }
            return
        }
        let mark = objectMaskPhoto.lens
        objectSelect.isCommittingLayer = true
        let written = writeDetectedMask(selection.raster, mark: mark, name: L10n.text("物体")) {
            changeObjectSelect { $0.written(ticket) }
        }
        objectSelect.isCommittingLayer = false
        if written {
            refreshObjectOverlay()
        } else {
            changeObjectSelect { $0.notWritten(ticket) }
        }
    }

    private func updateObjectSelectTimer() {
        let tool = objectSelect
        guard tool.state.isFinding else {
            tool.slowTimer?.cancel()
            tool.slowTimer = nil
            if tool.slow { tool.slow = false }
            return
        }
        guard tool.slowTimer == nil else { return }
        let timer = DispatchWorkItem { [weak tool] in tool?.slow = true }
        tool.slowTimer = timer
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2, execute: timer)
    }

    private func followObjectMaskModel() {
        let tool = objectSelect
        guard let manager = resolveObjectSelectPackage()?.manager else { return }
        tool.modelState = manager.state
        guard tool.modelObserver == nil else { return }
        tool.modelObserver = manager.$state.dropFirst().sink { [weak self] state in
            guard let self else { return }
            let wasInstalled = self.objectSelect.modelState.isInstalled
            self.objectSelect.modelState = state
            if state.isInstalled {
                self.objectSelect.downloadRequestedByUser = false
                self.objectSelect.resumeDownloadOnActive = false
                self.objectSelect.meteredDownloadAllowed = false
                self.objectSelect.meteredNetworkPromptPending = false
            } else if case .failed(.expensiveNetworkUnavailable, _, _) = state {
                self.objectSelect.meteredNetworkPromptPending = true
                self.objectSelect.resumeDownloadOnActive = false
            } else if case .failed(let err, _, _) = state, !self.objectSelect.isInBackground {
                if !AIModelPackageStore.canResume(error: err) {
                    self.objectSelect.downloadRequestedByUser = false
                    self.objectSelect.resumeDownloadOnActive = false
                }
            }
            if !state.isBusy, !state.isInstalled,
               self.objectSelect.resumeDownloadOnActive,
               !self.objectSelect.isInBackground,
               !self.objectSelect.meteredNetworkPromptPending {
                DispatchQueue.main.async { [weak self] in
                    guard let self,
                          self.objectSelect.resumeDownloadOnActive,
                          !self.objectSelect.isInBackground,
                          !self.objectSelect.meteredNetworkPromptPending,
                          !self.objectSelect.modelState.isBusy,
                          !self.objectSelect.modelState.isInstalled else { return }
                    self.objectSelect.resumeDownloadOnActive = false
                    self.resolveObjectSelectPackage()?.manager.startDownload(
                        allowsExpensiveNetworkAccess: self.objectSelect.meteredDownloadAllowed
                    )
                }
            }
            guard wasInstalled != state.isInstalled else { return }
            if state.isInstalled {
                DispatchQueue.main.async { [weak self] in
                    self?.changeObjectSelect { $0.modelInstalled() }
                }
            } else if case .failed(.memberVerificationFailed, _, _) = state {
                return
            } else {
                DispatchQueue.main.async { [weak self] in
                    guard let self, self.objectSelect.state.hint(slow: false) != .modelMissing else { return }
                    self.changeObjectSelect { $0.leave() }
                }
            }
        }
    }
}

private extension AIModelPackageStore {
    static func canResume(error: AIModelPackageError) -> Bool {
        switch error {
        case .cancelled, .networkUnavailable, .expensiveNetworkUnavailable, .networkTimeout, .httpStatus, .networkError:
            return true
        default:
            return false
        }
    }
}
