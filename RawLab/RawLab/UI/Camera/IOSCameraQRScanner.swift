import AVFoundation
import RawLabKit
import SwiftUI

struct IOSCameraQRScannerSheet: View {
    let onScanned: (CameraWifiQrCredentials) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var authorizationStatus = AVCaptureDevice.authorizationStatus(for: .video)
    @State private var unavailable = false
    @State private var invalidQRHint = false

    var body: some View {
        NavigationStack {
            ZStack {
                Color.black.ignoresSafeArea()
                switch authorizationStatus {
                case .authorized:
                    if unavailable {
                        unavailableView
                    } else {
                        IOSCameraQRScannerView(
                            onScanned: { credentials in
                                dismiss()
                                onScanned(credentials)
                            },
                            onInvalidQR: { invalidQRHint = true },
                            onUnavailable: { unavailable = true }
                        )
                        .ignoresSafeArea()
                        scannerOverlay
                    }
                case .notDetermined:
                    ProgressView()
                        .tint(.white)
                case .denied, .restricted:
                    permissionDeniedView
                @unknown default:
                    unavailableView
                }
            }
            .navigationTitle(L10n.text("扫描相机二维码"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbarBackground(.visible, for: .navigationBar)
            .toolbarColorScheme(.dark, for: .navigationBar)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("取消")) { dismiss() }
                        .accessibilityIdentifier("camera.qr.cancel")
                }
            }
            .task {
                guard authorizationStatus == .notDetermined else { return }
                let granted = await AVCaptureDevice.requestAccess(for: .video)
                authorizationStatus = granted ? .authorized : AVCaptureDevice.authorizationStatus(for: .video)
            }
        }
        .preferredColorScheme(.dark)
        .accessibilityIdentifier("camera.qr.sheet")
    }

    private var scannerOverlay: some View {
        VStack {
            Spacer()
            RoundedRectangle(cornerRadius: 12)
                .strokeBorder(Color.white.opacity(0.85), lineWidth: 2)
                .frame(width: 240, height: 240)
                .allowsHitTesting(false)
            Spacer()
            VStack(spacing: 8) {
                Text(L10n.text("对准相机「智能手机连接」画面中的二维码"))
                    .font(.callout)
                    .foregroundStyle(.white)
                    .multilineTextAlignment(.center)
                if invalidQRHint {
                    Text(L10n.text("未识别到相机 Wi-Fi 二维码，请对准相机屏幕上的二维码。"))
                        .font(.footnote)
                        .foregroundStyle(.orange)
                        .multilineTextAlignment(.center)
                        .accessibilityIdentifier("camera.qr.invalid")
                }
            }
            .padding(.horizontal, 24)
            .padding(.vertical, 16)
            .frame(maxWidth: .infinity)
            .background(Color.black.opacity(0.65))
        }
    }

    private var permissionDeniedView: some View {
        VStack(spacing: 16) {
            Image(systemName: "camera.fill")
                .font(.largeTitle)
                .foregroundStyle(.secondary)
            Text(L10n.text("需要相机权限才能扫描相机二维码，请允许相机权限或在下方手动连接 Wi-Fi。"))
                .font(.callout)
                .multilineTextAlignment(.center)
                .foregroundStyle(.secondary)
            Button(L10n.text("系统权限设置")) {
                if let url = URL(string: UIApplication.openSettingsURLString) {
                    UIApplication.shared.open(url)
                }
            }
            .buttonStyle(.borderedProminent)
            .frame(minHeight: 44)
        }
        .padding(24)
    }

    private var unavailableView: some View {
        VStack(spacing: 16) {
            Image(systemName: "qrcode.viewfinder")
                .font(.largeTitle)
                .foregroundStyle(.secondary)
            Text(L10n.text("无法打开相机扫码，请改用手动连接 Wi-Fi。"))
                .font(.callout)
                .multilineTextAlignment(.center)
                .foregroundStyle(.secondary)
        }
        .padding(24)
    }
}

private struct IOSCameraQRScannerView: UIViewControllerRepresentable {
    let onScanned: (CameraWifiQrCredentials) -> Void
    let onInvalidQR: () -> Void
    let onUnavailable: () -> Void

    func makeUIViewController(context: Context) -> QRScannerViewController {
        let controller = QRScannerViewController()
        controller.onScanned = onScanned
        controller.onInvalidQR = onInvalidQR
        controller.onUnavailable = onUnavailable
        return controller
    }

    func updateUIViewController(_ uiViewController: QRScannerViewController, context: Context) {
        uiViewController.onScanned = onScanned
        uiViewController.onInvalidQR = onInvalidQR
        uiViewController.onUnavailable = onUnavailable
    }

    static func dismantleUIViewController(_ uiViewController: QRScannerViewController, coordinator: ()) {
        uiViewController.stopSession()
    }
}

protocol QRScannerPreviewConnection: AnyObject {
    func isVideoRotationAngleSupported(_ angle: CGFloat) -> Bool
    var videoRotationAngle: CGFloat { get set }
}

extension AVCaptureConnection: QRScannerPreviewConnection {}

struct QRScannerSessionHooks {
    var dispatch: (@escaping () -> Void) -> Void
    var dispatchMain: (@escaping () -> Void) -> Void
    var configure: () -> Bool
    var isRunning: () -> Bool
    var startRunning: () -> Void
    var stopRunning: () -> Void
}

final class QRScannerViewController: UIViewController, AVCaptureMetadataOutputObjectsDelegate {
    var onScanned: ((CameraWifiQrCredentials) -> Void)?
    var onInvalidQR: (() -> Void)?
    var onUnavailable: (() -> Void)?

    var sessionHooks: QRScannerSessionHooks?
    var previewConnectionProvider: (() -> (any QRScannerPreviewConnection)?)?
    var interfaceOrientationProvider: (() -> UIInterfaceOrientation?)?
    var windowAttachedProvider: (() -> Bool)?
    var coordinatorPreviewAngleProvider: (() -> CGFloat?)?

    private let session = AVCaptureSession()
    private let sessionQueue = DispatchQueue(label: "rawlab.camera.qr-scanner")
    private var captureDevice: AVCaptureDevice?
    private var previewLayer: AVCaptureVideoPreviewLayer?
    private var rotationCoordinator: AVCaptureDevice.RotationCoordinator?
    private var previewRotationObservation: NSKeyValueObservation?
    private var configured = false
    private var sessionDesiredRunning = false
    private var sessionConfigurationFailed = false
    private var configurationFailed = false
    private var acceptingMetadata = false
    private var delivered = false
    private var lastInvalidAt = Date.distantPast

    static func previewRotationAngle(for interfaceOrientation: UIInterfaceOrientation?) -> CGFloat? {
        switch interfaceOrientation {
        case .portrait:
            return 90
        case .portraitUpsideDown:
            return 270
        case .landscapeRight:
            return 0
        case .landscapeLeft:
            return 180
        case .unknown, .none:
            return nil
        @unknown default:
            return nil
        }
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        let layer = AVCaptureVideoPreviewLayer(session: session)
        layer.videoGravity = .resizeAspectFill
        layer.frame = view.bounds
        view.layer.addSublayer(layer)
        previewLayer = layer
        let tap = UITapGestureRecognizer(target: self, action: #selector(handleTap(_:)))
        view.addGestureRecognizer(tap)
    }

    override func viewWillAppear(_ animated: Bool) {
        super.viewWillAppear(animated)
        acceptingMetadata = true
        guard !delivered, !configurationFailed else { return }
        configureAndStart()
    }

    override func viewIsAppearing(_ animated: Bool) {
        super.viewIsAppearing(animated)
        previewLayer?.frame = view.bounds
        updatePreviewOrientation()
    }

    @objc private func handleTap(_ recognizer: UITapGestureRecognizer) {
        guard let layer = previewLayer else { return }
        let devicePoint = layer.captureDevicePointConverted(fromLayerPoint: recognizer.location(in: view))
        sessionQueue.async { [weak self] in
            self?.focusAndExpose(at: devicePoint)
        }
    }

    private func focusAndExpose(at point: CGPoint) {
        guard let device = captureDevice else { return }
        do {
            try device.lockForConfiguration()
            defer { device.unlockForConfiguration() }
            if device.isFocusPointOfInterestSupported {
                device.focusPointOfInterest = point
            }
            if device.isFocusModeSupported(.continuousAutoFocus) {
                device.focusMode = .continuousAutoFocus
            }
            if device.isExposurePointOfInterestSupported {
                device.exposurePointOfInterest = point
            }
            if device.isExposureModeSupported(.continuousAutoExposure) {
                device.exposureMode = .continuousAutoExposure
            }
        } catch {
            // Keep default capture configuration when locking fails.
        }
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        previewLayer?.frame = view.bounds
        updatePreviewOrientation()
    }

    override func viewWillTransition(to size: CGSize, with coordinator: UIViewControllerTransitionCoordinator) {
        super.viewWillTransition(to: size, with: coordinator)
        coordinator.animate(alongsideTransition: { [weak self] _ in
            guard let self else { return }
            self.previewLayer?.frame = self.view.bounds
            self.updatePreviewOrientation()
        }, completion: { [weak self] _ in
            guard let self else { return }
            self.previewLayer?.frame = self.view.bounds
            self.updatePreviewOrientation()
        })
    }

    override func viewWillDisappear(_ animated: Bool) {
        super.viewWillDisappear(animated)
        acceptingMetadata = false
        transitionCoordinator?.notifyWhenInteractionChanges { [weak self] context in
            guard let self, context.isCancelled else { return }
            self.acceptingMetadata = true
            guard !self.delivered, !self.configurationFailed else { return }
            self.configureAndStart()
        }
    }

    override func viewDidDisappear(_ animated: Bool) {
        super.viewDidDisappear(animated)
        acceptingMetadata = false
        stopSession()
    }

    deinit {
        previewRotationObservation?.invalidate()
        if let hooks = sessionHooks {
            hooks.dispatch {
                if hooks.isRunning() {
                    hooks.stopRunning()
                }
            }
        } else {
            sessionQueue.async { [session] in
                if session.isRunning {
                    session.stopRunning()
                }
            }
        }
    }

    func updatePreviewOrientation() {
        let attached = windowAttachedProvider?() ?? (viewIfLoaded?.window != nil)
        guard attached,
              let connection = previewConnectionProvider?() ?? previewLayer?.connection else { return }
        let orientation = interfaceOrientationProvider?()
            ?? viewIfLoaded?.window?.windowScene?.effectiveGeometry.interfaceOrientation
        let angle = coordinatorPreviewAngleProvider?()
            ?? rotationCoordinator?.videoRotationAngleForHorizonLevelPreview
            ?? Self.previewRotationAngle(for: orientation)
        guard let angle,
              connection.isVideoRotationAngleSupported(angle),
              connection.videoRotationAngle != angle else { return }
        connection.videoRotationAngle = angle
    }

    private func installRotationCoordinator(for device: AVCaptureDevice) {
        guard let layer = previewLayer else { return }
        previewRotationObservation?.invalidate()
        let coordinator = AVCaptureDevice.RotationCoordinator(device: device, previewLayer: layer)
        rotationCoordinator = coordinator
        previewRotationObservation = coordinator.observe(
            \.videoRotationAngleForHorizonLevelPreview,
            options: [.initial, .new]
        ) { [weak self] _, _ in
            if Thread.isMainThread {
                self?.updatePreviewOrientation()
            } else {
                DispatchQueue.main.async {
                    self?.updatePreviewOrientation()
                }
            }
        }
        updatePreviewOrientation()
    }

    private func enqueueOnSessionQueue(_ work: @escaping () -> Void) {
        if let hooks = sessionHooks {
            hooks.dispatch(work)
        } else {
            sessionQueue.async(execute: work)
        }
    }

    private func enqueueOnMainQueue(_ work: @escaping () -> Void) {
        if let hooks = sessionHooks {
            hooks.dispatchMain(work)
        } else {
            DispatchQueue.main.async(execute: work)
        }
    }

    private func configureCaptureSession() -> AVCaptureDevice? {
        guard let device = AVCaptureDevice.default(for: .video),
              let input = try? AVCaptureDeviceInput(device: device),
              session.canAddInput(input) else {
            return nil
        }
        let output = AVCaptureMetadataOutput()
        guard session.canAddOutput(output) else {
            return nil
        }
        session.beginConfiguration()
        if session.canSetSessionPreset(.hd1920x1080) {
            session.sessionPreset = .hd1920x1080
        }
        session.addInput(input)
        session.addOutput(output)
        guard output.availableMetadataObjectTypes.contains(.qr) else {
            session.removeInput(input)
            session.removeOutput(output)
            session.commitConfiguration()
            return nil
        }
        output.setMetadataObjectsDelegate(self, queue: DispatchQueue.main)
        output.metadataObjectTypes = [.qr]
        session.commitConfiguration()
        captureDevice = device
        focusAndExpose(at: CGPoint(x: 0.5, y: 0.5))
        if device.activeFormat.videoMaxZoomFactor >= 2.0 {
            do {
                try device.lockForConfiguration()
                device.videoZoomFactor = min(1.5, device.activeFormat.videoMaxZoomFactor)
                device.unlockForConfiguration()
            } catch {
                // Ignore zoom errors on constrained devices.
            }
        }
        return device
    }

    private func configureAndStart() {
        enqueueOnSessionQueue { [weak self] in
            guard let self else { return }
            self.sessionDesiredRunning = true
            guard !self.sessionConfigurationFailed else { return }
            if !self.configured {
                if let hooks = self.sessionHooks {
                    guard hooks.configure() else {
                        self.sessionConfigurationFailed = true
                        self.enqueueOnMainQueue { [weak self] in
                            guard let self, !self.configurationFailed else { return }
                            self.configurationFailed = true
                            self.onUnavailable?()
                        }
                        return
                    }
                    self.configured = true
                    self.enqueueOnMainQueue { [weak self] in
                        guard let self else { return }
                        self.updatePreviewOrientation()
                        self.startIfDesired()
                    }
                    return
                }
                guard let device = self.configureCaptureSession() else {
                    self.sessionConfigurationFailed = true
                    self.enqueueOnMainQueue { [weak self] in
                        guard let self, !self.configurationFailed else { return }
                        self.configurationFailed = true
                        self.onUnavailable?()
                    }
                    return
                }
                self.configured = true
                self.enqueueOnMainQueue { [weak self] in
                    guard let self else { return }
                    self.installRotationCoordinator(for: device)
                    self.startIfDesired()
                }
                return
            }
            self.startSessionLocked()
        }
    }

    private func startIfDesired() {
        guard !delivered, !configurationFailed else { return }
        enqueueOnSessionQueue { [weak self] in
            self?.startSessionLocked()
        }
    }

    private func startSessionLocked() {
        guard sessionDesiredRunning, configured, !sessionConfigurationFailed else { return }
        if let hooks = sessionHooks {
            if !hooks.isRunning() {
                hooks.startRunning()
            }
        } else if !session.isRunning {
            session.startRunning()
        }
    }

    func stopSession() {
        if let hooks = sessionHooks {
            hooks.dispatch { [weak self] in
                self?.sessionDesiredRunning = false
                if hooks.isRunning() {
                    hooks.stopRunning()
                }
            }
        } else {
            sessionQueue.async { [weak self, session] in
                self?.sessionDesiredRunning = false
                if session.isRunning {
                    session.stopRunning()
                }
            }
        }
    }

    func handleScannedPayload(_ payload: String) -> Bool {
        guard !delivered, acceptingMetadata else { return false }
        if let parsed = CameraWifiQrCode.parse(payload) {
            delivered = true
            acceptingMetadata = false
            stopSession()
            onScanned?(parsed)
            return true
        }
        let now = Date()
        if now.timeIntervalSince(lastInvalidAt) >= 1.5 {
            lastInvalidAt = now
            onInvalidQR?()
        }
        return false
    }

    func metadataOutput(_ output: AVCaptureMetadataOutput,
                        didOutput metadataObjects: [AVMetadataObject],
                        from connection: AVCaptureConnection) {
        guard !delivered, acceptingMetadata else { return }
        for object in metadataObjects {
            guard let readable = object as? AVMetadataMachineReadableCodeObject,
                  readable.type == .qr,
                  let payload = readable.stringValue else { continue }
            if handleScannedPayload(payload) {
                return
            }
        }
    }
}
