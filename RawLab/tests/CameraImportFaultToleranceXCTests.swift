import RawLabKit
import XCTest

final class CameraImportFaultToleranceXCTests: XCTestCase {
    @MainActor
    func testP119_IN4_PersistentSkipSetAcrossRestart() async throws {
        try await CameraSkipAndLimitTests.testIN4SkippedFailedItemsPersistAcrossRestart()
    }

    @MainActor
    func testP119_IN5_TypedTransientAndBusyClassification() async throws {
        try await CameraSkipAndLimitTests.testIN5TransientTransferAndBusyErrorsDoNotMarkItemFailed()
    }

    @MainActor
    func testP119_IN6_TetheringPhotoLimitKeepAliveAndRecovery() async throws {
        try await CameraSkipAndLimitTests.testIN6TetheringPhotoLimitExceededKeepsSessionAliveAndRecovers()
    }

    @MainActor
    func testP119_IN4_SkippedAssetsFIFOOverMaximumLimitSurvivesRestart() async throws {
        try await CameraSkipAndLimitTests.testIN4SkippedAssetsFIFOOverMaximumLimitSurvivesRestart()
    }

    @MainActor
    func testP119_IN6_TetheringResumeLimitAndExactBoundary10000To10001AndLanguageSwitch() async throws {
        try await CameraSkipAndLimitTests.testIN6TetheringResumeLimitAndExactBoundary10000To10001AndLanguageSwitch()
    }

    @MainActor
    func testP222_CoalescedBatchManifestWrites() async throws {
        try await CameraSkipAndLimitTests.testP222ManifestWritesCoalescedToOneBatchWrite()
    }

    @MainActor
    func testP222_OrphanRecoveryAndPerPhotoDurability() async throws {
        try await CameraSkipAndLimitTests.testP222OrphanRecoveryAndPerPhotoDurability()
    }

    @MainActor
    func testP222_PerformBatchPersistFailureRollbackAndRecovery() async throws {
        try await CameraSkipAndLimitTests.testP222PerformBatchPersistFailureRollbackAndRecovery()
    }

    @MainActor
    func testP3_508_ThumbnailsDoNotBlockCommandQueueOrHashFullFile() async throws {
        try await CameraSkipAndLimitTests.test508ThumbnailsDoNotBlockCommandQueueOrHashFullFile()
    }

    @MainActor
    func testExistingCameraSkipLimitAndSamplingSuite() async throws {
        UserDefaults.standard.set("zh-Hans", forKey: L10n.preferenceKey)
        defer { UserDefaults.standard.removeObject(forKey: CameraSkipAndLimitTests.fakeCameraPrefsKey) }
        try await CameraSkipAndLimitTests.testI13BadHeaderContinuesAndSkipsWithoutAdvancingCheckpointPastBadItem()
        try await CameraSkipAndLimitTests.testI13PerObjectPTPErrorContinuesWhileConnectionErrorsAbort()
        try await CameraSkipAndLimitTests.testI15PhotoLimitExceededOnMobileAndLegacyKeepsConnectionUsable()
        try await CameraSkipAndLimitTests.testImportIdleHeartbeatKeepsSessionAndSurfacesDrop()
        try await CameraSkipAndLimitTests.testI14ReconnectDefaultCutoffAndOneTapSamplingSkipsFullDownload()
        try await CameraSkipAndLimitTests.testI14SamplingNegativeSafetyMiddleAndTailSingleByteTamperFallsBack()
        try await CameraSkipAndLimitTests.testI14SamplingFallbackWhenMissingChangedAdjustedJPEGOrLegacy()
        try await CameraSkipAndLimitTests.testI14SameSessionRAWToRAWIncrementalBehaviorUnchanged()
    }

    private final class RecordingQRPreviewConnection: QRScannerPreviewConnection {
        var supportedAngles: Set<CGFloat> = [0, 90, 180, 270]
        private var storedAngle: CGFloat = 90
        private(set) var assignedAngles: [CGFloat] = []

        var videoRotationAngle: CGFloat {
            get { storedAngle }
            set {
                storedAngle = newValue
                assignedAngles.append(newValue)
            }
        }

        func isVideoRotationAngleSupported(_ angle: CGFloat) -> Bool {
            supportedAngles.contains(angle)
        }
    }

    @MainActor
    func testQRScannerPreviewOrientationMappingAsyncConfigAndRotations() {
        XCTAssertEqual(QRScannerViewController.previewRotationAngle(for: .portrait), 90)
        XCTAssertEqual(QRScannerViewController.previewRotationAngle(for: .portraitUpsideDown), 270)
        XCTAssertEqual(QRScannerViewController.previewRotationAngle(for: .landscapeRight), 0)
        XCTAssertEqual(QRScannerViewController.previewRotationAngle(for: .landscapeLeft), 180)
        XCTAssertNil(QRScannerViewController.previewRotationAngle(for: .unknown))
        XCTAssertNil(QRScannerViewController.previewRotationAngle(for: nil))

        let vc = QRScannerViewController()
        let connection = RecordingQRPreviewConnection()
        var connectionReady = false
        var attached = true
        var orientation: UIInterfaceOrientation? = .landscapeLeft
        var coordinatorAngle: CGFloat? = nil
        var pendingSessionWork: [() -> Void] = []
        var pendingMainWork: [() -> Void] = []
        var running = false
        var events: [String] = []

        vc.windowAttachedProvider = { attached }
        vc.previewConnectionProvider = { connectionReady ? connection : nil }
        vc.interfaceOrientationProvider = { orientation }
        vc.coordinatorPreviewAngleProvider = { coordinatorAngle }
        vc.sessionHooks = QRScannerSessionHooks(
            dispatch: { pendingSessionWork.append($0) },
            dispatchMain: { pendingMainWork.append($0) },
            configure: {
                connectionReady = true
                events.append("configured")
                return true
            },
            isRunning: { running },
            startRunning: {
                running = true
                events.append("started:\(Int(connection.videoRotationAngle))")
            },
            stopRunning: {
                running = false
                events.append("stopped")
            }
        )

        vc.loadViewIfNeeded()
        vc.view.frame = CGRect(x: 0, y: 0, width: 1024, height: 768)
        vc.viewWillAppear(false)
        // Layout before async configure completes: connection is still nil.
        vc.viewDidLayoutSubviews()
        XCTAssertTrue(connection.assignedAngles.isEmpty)

        // Complete async configure on session queue, then main orientation sync, then start.
        while !pendingSessionWork.isEmpty || !pendingMainWork.isEmpty {
            if !pendingSessionWork.isEmpty {
                pendingSessionWork.removeFirst()()
            } else {
                pendingMainWork.removeFirst()()
            }
        }
        XCTAssertEqual(connection.videoRotationAngle, 180)
        XCTAssertEqual(events, ["configured", "started:180"])

        // 180-degree landscape flip without changing bounds size.
        orientation = .landscapeRight
        vc.viewDidLayoutSubviews()
        XCTAssertEqual(connection.videoRotationAngle, 0)

        // iPad upside-down portrait.
        orientation = .portraitUpsideDown
        vc.viewIsAppearing(false)
        XCTAssertEqual(connection.videoRotationAngle, 270)

        // Unknown orientation leaves angle unchanged.
        orientation = .unknown
        vc.updatePreviewOrientation()
        XCTAssertEqual(connection.videoRotationAngle, 270)

        // Detached from window must not apply detached 0-degree angle.
        attached = false
        coordinatorAngle = 0
        vc.updatePreviewOrientation()
        XCTAssertEqual(connection.videoRotationAngle, 270)

        // Attached coordinator angle takes precedence over interface orientation fallback.
        attached = true
        orientation = .portrait
        coordinatorAngle = 0
        vc.updatePreviewOrientation()
        XCTAssertEqual(connection.videoRotationAngle, 0)

        // Unsupported rotation angle is skipped without writing.
        connection.supportedAngles = [0, 90]
        coordinatorAngle = 180
        vc.updatePreviewOrientation()
        XCTAssertEqual(connection.videoRotationAngle, 0)
    }

    @MainActor
    func testQRScannerResumesAfterCancelledDismissalAndHonorsTerminalGuards() {
        let vc = QRScannerViewController()
        var configureCount = 0
        var startCount = 0
        var stopCount = 0
        var running = false
        var scanned: [CameraWifiQrCredentials] = []
        var unavailableCount = 0

        vc.sessionHooks = QRScannerSessionHooks(
            dispatch: { $0() },
            dispatchMain: { $0() },
            configure: {
                configureCount += 1
                return true
            },
            isRunning: { running },
            startRunning: {
                running = true
                startCount += 1
            },
            stopRunning: {
                running = false
                stopCount += 1
            }
        )
        vc.onScanned = { scanned.append($0) }
        vc.onUnavailable = { unavailableCount += 1 }

        vc.loadViewIfNeeded()
        vc.viewWillAppear(false)
        vc.viewDidAppear(false)
        XCTAssertTrue(running)
        XCTAssertEqual(configureCount, 1)
        XCTAssertEqual(startCount, 1)

        // Interactive pull-down dismissal started and cancelled (viewDidDisappear never fires).
        vc.viewWillDisappear(true)
        XCTAssertFalse(vc.handleScannedPayload("WIFI:T:WPA;S:DIRECT-ab12:ILCE-7CM2;P:pass1234;;"),
                       "Mid-dismiss drag must ignore stray QR payloads")
        XCTAssertTrue(scanned.isEmpty)
        vc.viewWillAppear(true)
        vc.viewDidAppear(true)
        XCTAssertTrue(running, "Preview session must remain/resume running after cancelled pull-down dismissal")
        XCTAssertEqual(stopCount, 0)

        // Completed dismissal stops session; subsequent reopen restarts without reconfiguring.
        vc.viewWillDisappear(true)
        vc.viewDidDisappear(true)
        XCTAssertFalse(running)
        XCTAssertEqual(stopCount, 1)
        vc.viewWillAppear(true)
        XCTAssertTrue(running)
        XCTAssertEqual(configureCount, 1)
        XCTAssertEqual(startCount, 2)

        // Delivered QR stops session and prevents viewWillAppear from restarting it.
        XCTAssertTrue(vc.handleScannedPayload("WIFI:T:WPA;S:DIRECT-ab12:ILCE-7CM2;P:pass1234;;"))
        XCTAssertEqual(scanned.count, 1)
        XCTAssertFalse(running)
        vc.viewWillAppear(true)
        XCTAssertFalse(running, "Delivered QR scanner must not restart on reappear")
        XCTAssertEqual(unavailableCount, 0)

        // Failed configuration reports unavailable once and does not retry on reappear.
        let unavailableVC = QRScannerViewController()
        var failedConfigures = 0
        var failedCallbacks = 0
        unavailableVC.sessionHooks = QRScannerSessionHooks(
            dispatch: { $0() },
            dispatchMain: { $0() },
            configure: {
                failedConfigures += 1
                return false
            },
            isRunning: { false },
            startRunning: { XCTFail("startRunning must not be called when configure fails") },
            stopRunning: {}
        )
        unavailableVC.onUnavailable = { failedCallbacks += 1 }
        unavailableVC.loadViewIfNeeded()
        unavailableVC.viewWillAppear(false)
        unavailableVC.viewWillDisappear(true)
        unavailableVC.viewWillAppear(true)
        XCTAssertEqual(failedConfigures, 1)
        XCTAssertEqual(failedCallbacks, 1)
    }
}
