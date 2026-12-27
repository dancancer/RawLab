import Combine
import CoreGraphics
import Foundation
import Observation
import RawLabKit
import RawLabNative

/// 「选择物体」工具在 Mac 上的那一份：状态机、正在拖的框、照片上显示的选区和模型下载。
@Observable
final class ObjectSelectTool {
    /// 画布坐标。
    struct Drag: Equatable {
        let start: CGPoint
        var end: CGPoint
        /// 离开过起点，不再算点。
        var moved = false
    }

    fileprivate(set) var state = ObjectSelectState()
    /// 现在的提示已经识别了一会儿还没有结果。
    fileprivate(set) var slow = false
    /// 选中的区域，和预览图一样大小的画面。
    fileprivate(set) var overlay: CGImage?
    fileprivate(set) var modelState = AIModelPackageState.unavailable
    var drag: Drag?
    private var panTipOpen = false

    @ObservationIgnored fileprivate let findPackage: () -> ObjectMaskModelPackage?
    @ObservationIgnored fileprivate lazy var package = findPackage()
    @ObservationIgnored fileprivate lazy var core: ObjectMaskCore? = makeCore(package)
    @ObservationIgnored private let makeCore: (ObjectMaskModelPackage?) -> ObjectMaskCore?
    @ObservationIgnored private let defaults: UserDefaults
    @ObservationIgnored fileprivate var runner: ObjectMaskRunner?
    @ObservationIgnored fileprivate var slowTimer: DispatchWorkItem?
    @ObservationIgnored fileprivate var overlayRequest = 0
    @ObservationIgnored fileprivate var overlayGeometry: GeometrySettings?
    @ObservationIgnored fileprivate var modelObserver: AnyCancellable?

    /// 测试传入替身。
    init(package: @escaping () -> ObjectMaskModelPackage? = { ObjectMaskModelPackage.shared },
         core: @escaping (ObjectMaskModelPackage?) -> ObjectMaskCore? = { package in
             package.map { package in ObjectMaskSession { try package.directory() } }
         }, defaults: UserDefaults = .standard) {
        self.defaults = defaults
        findPackage = package
        makeCore = core
    }

    /// 第一次问的时候才去查显卡，不拖慢启动。
    var isSupported: Bool { core != nil }
    var hint: ObjectSelectState.Hint? { state.hint(slow: slow) }

    func download() { package?.manager.startDownload() }

    // MARK: 怎样移动照片的提示

    static let panTipHiddenKey = "masks.selectObject.panTip.hidden"
    /// 每次打开工具都有，关掉后这一次不再出现。模型还没装好时工具用不了，先不显示。
    var showsPanTip: Bool { panTipOpen && state.isOpen && state.hint(slow: false) != .modelMissing }

    fileprivate func resetPanTip() { panTipOpen = !defaults.bool(forKey: Self.panTipHiddenKey) }

    func closePanTip(forever: Bool = false) {
        if forever { defaults.set(true, forKey: Self.panTipHiddenKey) }
        panTipOpen = false
    }
}

extension ObjectMaskModelPackage {
    static let shared: ObjectMaskModelPackage? = ObjectMaskSession.catalogKey.map { key in
        let root = AIModelPackageStore.defaultStorageRoot.deletingLastPathComponent().appendingPathComponent("ObjectMask", isDirectory: true)
        let store = AIModelPackageStore(
            storageRoot: root,
            descriptor: AIModelCatalog.bundledDescriptor(platform: key),
            resumePartialDownloads: true
        )
        return ObjectMaskModelPackage(manager: AIModelPackageManager(store: store, isRuntimeSupported: { true }))
    }
}

extension EditorModel {
    var canSelectObject: Bool {
        canAddDetectedMask && !isSelectingSubject && !objectSelect.state.isOpen && objectSelect.isSupported
            && settings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    func selectObject() {
        guard canSelectObject, ParameterValueField.commitPendingInputs() else { return }
        endMaskBrushStroke()
        deactivateOtherCanvasProbes(keeping: .object)
        followObjectMaskModel()
        objectSelect.resetPanTip()
        let photo = objectMaskPhoto, hasRoom = settings.localMaskSettings.hasRoomForObjectMask
        changeObjectSelect { $0.open(photo, hasRoom: hasRoom) }
    }

    func finishObjectSelect() {
        guard ParameterValueField.commitPendingInputs() else { return }
        changeObjectSelect { $0.finish() }
    }

    /// 「取消」按钮和 Esc。正拖着框时先只取消这次拖动。
    func cancelObjectSelect() {
        guard objectSelect.drag == nil else { return objectSelect.drag = nil }
        if objectSelect.state.isOpen, objectSelect.modelState.isBusy { objectSelect.package?.manager.cancelDownload() }
        closeObjectSelect()
    }

    /// 换到别的图层、画布工具：没按完成就等于取消，正在下载的模型接着下载。
    func closeObjectSelect() {
        guard objectSelect.state.isOpen else { return }
        changeObjectSelect { $0.cancel() }
    }

    func leaveObjectSelect() {
        changeObjectSelect { $0.leave() }
    }

    /// 撤销先退回工具里的步骤，没有步骤时才撤销照片的调整。
    var canUndoStep: Bool { objectSelect.state.canStepBack || canUndoAdjustment }

    func undoStep() {
        if objectSelect.state.canStepBack {
            changeObjectSelect { $0.stepBack() }
        } else {
            undoAdjustment()
        }
    }

    /// 每次照片的设置变化后调用，拖动滑块时也会，要快。
    func updateObjectSelectPhoto() {
        guard objectSelect.state.isOpen else { return }
        guard !settings.isHDREditing else { return leaveObjectSelect() }
        let photo = objectMaskPhoto
        changeObjectSelect { $0.photoChanged(photo) }
        if objectSelect.overlayGeometry != settings.geometrySettings { refreshObjectOverlay() }
    }

    func releaseObjectSelectMemory() {
        guard objectSelect.state.isOpen else { return leaveObjectSelect() }
        changeObjectSelect { $0.suspend() + $0.resume() }
    }

    func changeObjectSelect(_ change: (inout ObjectSelectState) -> [ObjectSelectState.Effect]) {
        let tool = objectSelect
        var state = tool.state
        let effects = change(&state)
        let selectionChanged = state.selection != tool.state.selection
        if state != tool.state { tool.state = state }
        if !state.isOpen { tool.drag = nil }
        if selectionChanged { refreshObjectOverlay() }
        updateObjectSelectTimer()
        // 装好的文件可能在应用外面被删掉了。
        if state.hint(slow: false) == .modelMissing, tool.modelState.isInstalled { tool.package?.manager.refresh() }
        effects.forEach(perform)
    }

    // MARK: 照状态机说的做

    private var objectMaskPhoto: ObjectMaskPhoto {
        ObjectMaskPhoto(revision: sourceRevision, lens: lensMark(of: settings), x3fMode: settings.x3fMode)
    }

    private func perform(_ effect: ObjectSelectState.Effect) {
        if case .write(let ticket, let selection) = effect { return writeObject(ticket, selection) }
        guard let core = objectSelect.core else { return }
        let runner = objectSelect.runner ?? ObjectMaskRunner(core: core) { [weak self] change in self?.changeObjectSelect(change) }
        objectSelect.runner = runner
        runner.perform(effect, picture: objectPicture, free: settings.localMaskSettings.freeRasterBudget)
    }

    private func objectPicture(_ request: SubjectMaskRequest, _ deliver: @escaping (Result<CGImage, Error>) -> Void) {
        guard let file else { return deliver(.failure(ObjectMaskFailure.failed)) }
        let snapshot = settings
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            deliver(Result {
                guard let self, !request.isCancelled else { throw ObjectMaskFailure.cancelled }
                return try self.ensureEngine().maskSpaceImage(file, settings: snapshot, edge: ObjectMaskSession.imageLongEdge,
                                                              shouldCancel: { request.isCancelled })
            })
        }
    }

    private func writeObject(_ ticket: ObjectSelectState.Ticket, _ selection: ObjectSelection) {
        guard objectSelect.state.mayWrite(ticket, photo: objectMaskPhoto) else { return }
        guard canWriteDetectedMask else {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in self?.writeObject(ticket, selection) }
            return
        }
        let written = writeDetectedMask(selection.raster, name: L10n.text("物体"))
        changeObjectSelect { written ? $0.written(ticket) : $0.notWritten(ticket) }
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
        guard tool.modelObserver == nil, let manager = tool.package?.manager else { return }
        tool.modelState = manager.state
        tool.modelObserver = manager.$state.dropFirst().sink { [weak self] state in
            guard let self else { return }
            let wasInstalled = self.objectSelect.modelState.isInstalled
            self.objectSelect.modelState = state
            guard wasInstalled != state.isInstalled else { return }
            if state.isInstalled {
                // 这时管理器自己的状态还没有换成新的。
                DispatchQueue.main.async { [weak self] in
                    self?.changeObjectSelect { $0.modelInstalled() }
                }
            } else if case .failed(.memberVerificationFailed, _, _) = state {
                // 装好后权重损坏：由本次 open 的 .modelMissing 留在面板里提示重新下载，不关掉工具。
                return
            } else {
                DispatchQueue.main.async { [weak self] in
                    guard let self, self.objectSelect.state.hint(slow: false) != .modelMissing else { return }
                    self.changeObjectSelect { $0.leave() }
                }
            }
        }
    }

    /// 只画选中的物体，不管「蒙版叠加」开没开，也不受别的图层影响。
    private func refreshObjectOverlay() {
        let tool = objectSelect
        tool.overlayRequest += 1
        tool.overlayGeometry = settings.geometrySettings
        guard let selection = tool.state.selection, let file else { return tool.overlay = nil }
        let request = tool.overlayRequest
        let component = LocalMaskComponent(id: Self.makeLocalID(), op: .add, enabled: true, inverted: false, opacity: 100,
                                           payload: .raster(selection.raster))
        let layer = LocalMaskLayer(id: Self.makeLocalID(), name: "", enabled: true, inverted: false, amount: 100,
                                   components: [component], adjustments: LocalMaskAdjustments())
        var shown = settings
        shown.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        let lut = maskOverlayLUT, edge = min(renderPreviewLongEdge, selection.hasFineEdge ? 2048 : 960)
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            let image = try? self.ensureEngine().renderMaskOverlay(file, settings: shown, lut: lut, edge: edge, layerIndex: 0,
                                                                   layerID: layer.id, opacity: 0.55, interactive: true)
            DispatchQueue.main.async {
                if tool.overlayRequest == request { tool.overlay = image }
            }
        }
    }
}
