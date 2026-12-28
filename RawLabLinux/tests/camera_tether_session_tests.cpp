#include "camera_session_rig.h"

class CameraTetherSessionTests : public QObject {
    Q_OBJECT

private slots:
    void findsCamerasAndSurvivesAMissingLibrary() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) { c.enumerateError = {CameraErrorCode::LibraryMissing, {}, {}}; });
        rig.session->scanCameras();
        QTRY_COMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.session->status().error.code, CameraErrorCode::LibraryMissing);
        QCOMPARE(rig.phase(), CameraPhase::Idle);

        rig.camera->set([](FakeCamera& c) { c.enumerateError = {}; });
        rig.session->scanCameras();
        QTRY_COMPARE(rig.scans.size(), 1);
        QCOMPARE(rig.scans.first().size(), 1);
        QVERIFY(!rig.session->status().error);
    }

    void aClaimedCameraNamesItsHolderAndCanBeRetried() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) {
            c.openError = {CameraErrorCode::DeviceClaimed, {}, CameraDeviceHolder{CameraDeviceHolder::Kind::Gvfs, QStringLiteral("gvfsd-gphoto2"), 42}};
        });
        rig.session->connectCamera({});
        QTRY_COMPARE(rig.rejected.size(), 1);
        const CameraTetherStatus status = rig.session->status();
        QCOMPARE(status.phase, CameraPhase::Idle);
        QCOMPARE(status.error.code, CameraErrorCode::DeviceClaimed);
        QCOMPARE(status.error.holder->kind, CameraDeviceHolder::Kind::Gvfs);

        rig.camera->set([](FakeCamera& c) { c.openError = {}; });
        rig.connectCamera();
        QCOMPARE(rig.session->status().camera.model, QStringLiteral("ILCE-7M4"));
    }

    void importsFromTheCardAndSkipsWhatItAlreadyHas() {
        Rig rig;
        rig.camera->putOnCard(QStringLiteral("DSC00001.ARW"), payload('a'));
        rig.camera->putOnCard(QStringLiteral("DSC00002.ARW"), payload('b'));
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        QCOMPARE(photos.size(), 2);
        rig.session->importFromCard(photos);
        QTRY_COMPARE(rig.summaries.size(), 1);
        QCOMPARE(rig.summaries[0].imported, 2);
        QVERIFY(!rig.summaries[0].stoppedBy);
        QCOMPARE(readFile(rig.imported[0].path), payload('a'));
        QCOMPARE(readFile(rig.imported[1].path), payload('b'));
        QCOMPARE(rig.camera->get(&FakeCamera::card).size(), 2u);
        QCOMPARE(rig.phase(), CameraPhase::Ready);

        rig.camera->putOnCard(QStringLiteral("DSC00003.ARW"), payload('c'));
        rig.session->importFromCard(rig.listCard());
        QTRY_COMPARE(rig.summaries.size(), 2);
        QCOMPARE(rig.summaries[1].reused, 2);
        QCOMPARE(rig.summaries[1].imported, 1);
        QCOMPARE(rig.camera->get(&FakeCamera::downloads), 3);
        QCOMPARE(rig.files().size(), 3);
    }

    void cancellingAnImportKeepsWhatIsDone() {
        Rig rig;
        for (const char* name : {"A.ARW", "B.ARW", "C.ARW"}) rig.camera->putOnCard(QString::fromLatin1(name), payload(name[0]));
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        rig.camera->set([](FakeCamera& c) { c.hold = true; });
        rig.session->importFromCard(photos);
        QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        QCOMPARE(rig.phase(), CameraPhase::Importing);
        rig.session->cancelCardOperation();
        rig.camera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.summaries.size(), 1);
        QCOMPARE(rig.summaries[0].stoppedBy.code, CameraErrorCode::Cancelled);
        QCOMPARE(rig.summaries[0].imported, 1);
        QCOMPARE(rig.summaries[0].notStarted, 2);
        QCOMPARE(rig.files().size(), 1);
        rig.session->importFromCard(photos);
        QTRY_COMPARE(rig.summaries.size(), 2);
        QCOMPARE(rig.summaries[1].imported, 2);
    }

    void aConnectionThatIsStillOpeningCanBeCancelled() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) { c.holdOpen = true; });
        rig.session->connectCamera({});
        QTRY_VERIFY(rig.camera->get(&FakeCamera::opening));
        QCOMPARE(rig.phase(), CameraPhase::Connecting);
        rig.session->disconnectCamera();
        // 等 connectFinished 信号到达 UI 线程，确保先前的 statusChanged 与 operationFailed 都已送达。
        QTRY_COMPARE(rig.connects, 1);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
        QCOMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::Cancelled);
        QCOMPARE(rig.camera->get(&FakeCamera::opens), 0);
        // 取消只对那一次连接有效。
        rig.camera->set([](FakeCamera& c) { c.holdOpen = false; });
        rig.connectCamera();
    }

    // 驱动的 open 不能中断时，取消之后就算底层返回成功也不能进入 Ready，必须立刻关掉。
    void aCancelledUninterruptibleOpenStillClosesWithoutEnteringReady() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) {
            c.holdOpen = true;
            c.ignoreOpenAbort = true;
        });
        rig.session->connectCamera({});
        QTRY_VERIFY(rig.camera->get(&FakeCamera::opening));
        QCOMPARE(rig.phase(), CameraPhase::Connecting);
        rig.session->disconnectCamera();
        rig.camera->set([](FakeCamera& c) { c.holdOpen = false; });
        QTRY_COMPARE(rig.connects, 1);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
        QVERIFY(!rig.phases.contains(CameraPhase::Ready));
        QCOMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::Cancelled);
        QCOMPARE(rig.camera->get(&FakeCamera::opens), 1);
        QVERIFY(rig.camera->get(&FakeCamera::closes) >= 1);
    }

    // 第二次连接会被拒绝，但不能换走第一次的取消标志，否则再也停不下来。
    void aRepeatedConnectCanStillBeCancelled() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) { c.holdOpen = true; });
        rig.session->connectCamera({{}, QStringLiteral("usb:001,007")});
        rig.session->connectCamera({{}, QStringLiteral("usb:001,007")});
        QTRY_COMPARE(rig.phase(), CameraPhase::Connecting);
        rig.session->disconnectCamera();
        QTRY_COMPARE(rig.connects, 2);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
        QCOMPARE(rig.camera->get(&FakeCamera::opens), 0);
        // 取消过一次之后仍能正常连接，重复的那次每次都有答复。
        rig.camera->set([](FakeCamera& c) { c.holdOpen = false; });
        rig.connectCamera();
        rig.session->connectCamera({{}, QStringLiteral("usb:001,007")});
        QTRY_COMPARE(rig.connects, 4);
        QCOMPARE(rig.phase(), CameraPhase::Ready);
        QCOMPARE(rig.rejected.last().code, CameraErrorCode::WrongState);
    }

    void aCameraThatHangsUpRightAwayCountsAsNotConnected() {
        Rig rig;
        rig.camera->set([](FakeCamera& c) { c.openError = {CameraErrorCode::ConnectionLost, QStringLiteral("closed"), {}}; });
        rig.session->connectCamera({});
        QTRY_COMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::NoCamera);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
    }

    void aCancelledWirelessImportGivesUpTheCurrentPhoto() {
        Rig rig;
        rig.camera->abandonsDownloads = true;
        rig.camera->putOnCard(QStringLiteral("A.ARW"), payload('a'));
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        rig.camera->set([](FakeCamera& c) { c.hold = true; });
        rig.session->importFromCard(photos);
        QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        QTRY_VERIFY(rig.session->status().importBytes > 0);
        QCOMPARE(rig.session->status().importName, QStringLiteral("A.ARW"));
        QCOMPARE(rig.session->status().importSize, quint64(payload('a').size()));
        rig.session->cancelCardOperation();
        QTRY_COMPARE(rig.summaries.size(), 1);
        QCOMPARE(rig.summaries[0].stoppedBy.code, CameraErrorCode::Cancelled);
        QCOMPARE(rig.summaries[0].imported, 0);
        QCOMPARE(rig.summaries[0].notStarted, 1);
        QVERIFY(rig.files().isEmpty());
        QVERIFY(rig.partials().isEmpty());
        QCOMPARE(rig.phase(), CameraPhase::Ready);
        QVERIFY(rig.session->status().importName.isEmpty());
    }

    void aListingMarksWhatWasImportedBefore() {
        Rig rig;
        rig.camera->putOnCard(QStringLiteral("A.ARW"), payload('a'));
        rig.camera->putOnCard(QStringLiteral("B.ARW"), payload('b'));
        rig.connectCamera();
        const QVector<CardPhoto> before = rig.listCard();
        QVERIFY(!before[0].imported && !before[1].imported);
        rig.session->importFromCard({before[0]});
        QTRY_COMPARE(rig.summaries.size(), 1);
        const QVector<CardPhoto> after = rig.listCard();
        QCOMPARE(after[0].name, QStringLiteral("A.ARW"));
        QVERIFY(after[0].imported);
        QVERIFY(!after[1].imported);
        // 用户删掉了原件，就不再算已导入。
        QVERIFY(QFile::remove(rig.imported[0].path));
        QVERIFY(!rig.listCard()[0].imported);
    }

    void thumbnailsFollowWhatIsOnScreenAndYieldToTheUser() {
        Rig rig;
        QImage large(3000, 2000, QImage::Format_RGB32);
        large.fill(Qt::red);
        QByteArray jpegBytes;
        QBuffer buffer(&jpegBytes);
        QVERIFY(large.save(&buffer, "JPEG"));
        for (const char* name : {"A.ARW", "B.ARW", "C.ARW", "D.ARW"}) rig.camera->putOnCard(QString::fromLatin1(name), payload(name[0]));
        rig.camera->thumbnails = {{QStringLiteral("A.ARW"), jpegBytes}, {QStringLiteral("C.ARW"), "not a jpeg"}, {QStringLiteral("D.ARW"), jpegBytes}};
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        QVector<QPair<QString, QSize>> thumbnails, previews;
        connect(rig.session.get(), &CameraTetherSession::thumbnailReady, this, [&](const CardPhoto& photo, const QImage& image) {
            thumbnails.push_back({photo.name, image.size()});
        });
        connect(rig.session.get(), &CameraTetherSession::previewReady, this, [&](const CardPhoto& photo, const QImage& image) {
            previews.push_back({photo.name, image.size()});
        });

        rig.camera->set([](FakeCamera& c) { c.holdPreviews = true; });
        rig.session->setWantedThumbnails({photos[0], photos[1], photos[2]});
        QTRY_COMPARE(rig.camera->get(&FakeCamera::previewed).size(), 1u);
        // 滚动之后不再需要 B 和 C；看大图优先于缩略图。
        rig.session->setWantedThumbnails({photos[3], photos[2]});
        rig.session->requestPreview(photos[0]);
        rig.camera->set([](FakeCamera& c) { c.holdPreviews = false; });
        QTRY_COMPARE(thumbnails.size(), 3);
        const std::vector<std::pair<QString, bool>> order{{photos[0].name, false}, {photos[0].name, true}, {photos[3].name, false}, {photos[2].name, false}};
        QCOMPARE(rig.camera->get(&FakeCamera::previewed), order);
        QCOMPARE(thumbnails[0].second, QSize(320, 213));
        QCOMPARE(previews.size(), 1);
        QCOMPARE(previews[0].second, QSize(1920, 1280));
        // 坏数据和没有缩略图都只是空图，连接不受影响。
        QCOMPARE(thumbnails[2], qMakePair(QStringLiteral("C.ARW"), QSize(0, 0)));
        QCOMPARE(rig.phase(), CameraPhase::Ready);
        QVERIFY(rig.rejected.isEmpty());

        // 正在等相机给缩略图时断开，不能等到它回答。
        rig.camera->set([](FakeCamera& c) { c.holdPreviews = true; });
        rig.session->setWantedThumbnails({photos[0], photos[1]});
        QTRY_COMPARE(rig.camera->get(&FakeCamera::previewed).size(), 5u);
        rig.session->disconnectCamera();
        QTRY_VERIFY(!rig.phases.isEmpty() && rig.phases.last() == CameraPhase::Idle);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
        QCOMPARE(thumbnails.size(), 3);
    }

    void remoteShutterSavesThePhoto_data() {
        QTest::addColumn<bool>("toCard");
        QTest::newRow("memory card") << true;
        QTest::newRow("camera memory") << false;
    }
    void remoteShutterSavesThePhoto() {
        QFETCH(bool, toCard);
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = 5s;
        Rig rig(timing);
        rig.connectCamera(toCard ? CaptureTarget::MemoryCard : CaptureTarget::CameraMemory);
        QVERIFY(rig.camera->get(&FakeCamera::target) == (toCard ? CaptureTarget::MemoryCard : CaptureTarget::CameraMemory));
        rig.session->pressShutter();
        // 先等 UI 线程真正收到 Capturing 状态，再送出照片，避免高负载下状态瞬切导致漏收。
        QTRY_VERIFY(rig.phases.contains(CameraPhase::Capturing));
        QTRY_COMPARE(rig.camera->get(&FakeCamera::shutters), 1);
        if (toCard) rig.camera->shootToCard(QStringLiteral("DSC00009.ARW"), payload('s'));
        else rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('s'));
        QTRY_COMPARE(rig.shutters.size(), 1);
        QCOMPARE(rig.shutters[0], CameraErrorCode::None);
        QTRY_COMPARE(rig.imported.size(), 1);
        QCOMPARE(readFile(rig.imported[0].path), payload('s'));
        QCOMPARE(rig.imported[0].fromCameraMemory, !toCard);
        QCOMPARE(rig.phase(), CameraPhase::Ready);
    }

    void bodyShutterPhotosArriveByThemselves() {
        Rig rig;
        rig.connectCamera();
        rig.camera->shootToCard(QStringLiteral("DSC00010.ARW"), payload('x'));
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('y'));
        rig.camera->shootToMemory(QStringLiteral("capt0001.jpg"), payload('z'));
        QTRY_COMPARE(rig.imported.size(), 3);
        QCOMPARE(readFile(rig.imported[0].path), payload('x'));
        QCOMPARE(readFile(rig.imported[1].path), payload('y'));
        QCOMPARE(readFile(rig.imported[2].path), payload('z'));
        QVERIFY(rig.shutters.isEmpty());
    }

    void restartedNumberingAndRepeatedContentAreBothSafe() {
        Rig rig;
        for (const char seed : {'a', 'b', 'a'}) {
            rig.connectCamera(CaptureTarget::CameraMemory);
            const qsizetype before = rig.imported.size();
            rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload(seed));
            QTRY_COMPARE(rig.imported.size(), before + 1);
            rig.session->disconnectCamera();
            QTRY_COMPARE(rig.phase(), CameraPhase::Idle);
        }
        QCOMPARE(readFile(rig.imported[0].path), payload('a'));
        QCOMPARE(readFile(rig.imported[1].path), payload('b'));
        QVERIFY(rig.imported[2].reused);
        QCOMPARE(rig.imported[2].path, rig.imported[0].path);
        QCOMPARE(rig.files().size(), 2);
    }

    void photosTakenDuringACardImportAreNotMissed() {
        Rig rig;
        for (const char* name : {"A.ARW", "B.ARW"}) rig.camera->putOnCard(QString::fromLatin1(name), payload(name[0]));
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        rig.camera->set([](FakeCamera& c) { c.hold = true; });
        rig.session->importFromCard(photos);
        QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('m'));
        rig.camera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.summaries.size(), 1);
        QCOMPARE(rig.summaries[0].imported, 2);
        QCOMPARE(rig.imported.size(), 3);
        QCOMPARE(rig.files().size(), 3);
    }

    void aShutterThatProducesNothingTimesOut() {
        Rig rig;
        rig.connectCamera();
        rig.session->pressShutter();
        QTRY_COMPARE(rig.shutters.size(), 1);
        QCOMPARE(rig.shutters[0], CameraErrorCode::ShutterTimeout);
        QCOMPARE(rig.phase(), CameraPhase::Ready);
        // 迟到的照片仍然入库。
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('l'));
        QTRY_COMPARE(rig.imported.size(), 1);
    }

    // 有些相机要等曝光结束才从快门命令返回，限时要从那之后算起。
    void aShutterCommandThatBlocksDoesNotEatIntoTheTimeout() {
        Rig rig;
        rig.camera->shutterBlocks = 400ms;
        rig.camera->onShutter = [](FakeCamera& c) {
            c.addLater(100ms, [](FakeCamera& later) { later.addCardShot(QStringLiteral("DSC00001.ARW"), payload('b')); });
        };
        rig.connectCamera();
        rig.session->pressShutter();
        QTRY_COMPARE(rig.shutters.size(), 1);
        QCOMPARE(rig.shutters[0], CameraErrorCode::None);
        QTRY_COMPARE(rig.imported.size(), 1);
    }

    void aShotInFlightIsSavedBeforeLeaving_data() {
        QTest::addColumn<bool>("quit");
        QTest::addColumn<bool>("toCard");
        QTest::newRow("disconnect, camera memory") << false << false;
        QTest::newRow("disconnect, memory card") << false << true;
        QTest::newRow("quit, camera memory") << true << false;
        QTest::newRow("quit, memory card") << true << true;
    }
    void aShotInFlightIsSavedBeforeLeaving() {
        QFETCH(bool, quit);
        QFETCH(bool, toCard);
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = timing.lastShotGrace = 5s;
        timing.partnerWait = 500ms;
        Rig rig(timing);
        rig.camera->onShutter = [toCard](FakeCamera& c) {
            const auto add = [toCard](const char* name, char seed) {
                return [toCard, name, seed](FakeCamera& later) {
                    if (toCard) later.addCardShot(QString::fromLatin1(name), payload(seed));
                    else later.addMemoryShot(QString::fromLatin1(name), payload(seed));
                };
            };
            c.addLater(200ms, add("capt0000.arw", 'r'));
            c.addLater(350ms, add("capt0001.jpg", 'j'));
        };
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.session->pressShutter();
        QTRY_COMPARE(rig.phase(), CameraPhase::Capturing);
        if (quit) rig.session->shutdown();
        else rig.session->disconnectCamera();
        QTRY_COMPARE(rig.phase(), quit ? CameraPhase::Closed : CameraPhase::Idle);
        QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::None});
        QTRY_COMPARE(rig.imported.size(), 2);
        QCOMPARE(readFile(rig.imported[0].path), payload('r'));
        QCOMPARE(readFile(rig.imported[1].path), payload('j'));
    }

    void leavingBetweenTheRawAndItsJpegSavesBoth() {
        CameraTetherSession::Timing timing = quick();
        timing.partnerWait = 1s;
        Rig rig(timing);
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.camera->set([](FakeCamera& c) {
            c.addMemoryShot(QStringLiteral("capt0000.arw"), payload('r'));
            c.addLater(300ms, [](FakeCamera& later) { later.addMemoryShot(QStringLiteral("capt0001.jpg"), payload('j')); });
        });
        QTRY_COMPARE(rig.imported.size(), 1);
        rig.session->disconnectCamera();
        QTRY_COMPARE(rig.phase(), CameraPhase::Idle);
        QTRY_COMPARE(rig.imported.size(), 2);
    }

    void aShotThatNeverArrivesIsReportedWhenLeaving() {
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = 60s;
        Rig rig(timing);
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.session->pressShutter();
        QTRY_COMPARE(rig.phase(), CameraPhase::Capturing);
        rig.session->disconnectCamera();
        QTRY_COMPARE_WITH_TIMEOUT(rig.phase(), CameraPhase::Idle, 2000);
        QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::ShotMayBeLost});
    }

    // 相机一直连拍时每张都会推迟“收齐了”的判断，总时间仍然有上限。
    void leavingACameraThatKeepsShootingStillEnds_data() {
        QTest::addColumn<bool>("toCard");
        QTest::newRow("to memory") << false;
        QTest::newRow("to card") << true;
    }
    void leavingACameraThatKeepsShootingStillEnds() {
        QFETCH(bool, toCard);
        CameraTetherSession::Timing timing = quick();
        timing.lastShotGrace = 300ms;
        timing.partnerWait = 100ms;
        Rig rig(timing);
        rig.connectCamera(toCard ? CaptureTarget::MemoryCard : CaptureTarget::CameraMemory);
        const auto shooting = std::make_shared<std::atomic<bool>>(true);
        const auto next = std::make_shared<std::function<void(FakeCamera&)>>();
        *next = [toCard, shooting, next = std::weak_ptr(next), count = std::make_shared<int>(0)](FakeCamera& c) {
            if (!*shooting) return;
            const QString name = QStringLiteral("capt%1.arw").arg((*count)++, 4, 10, QLatin1Char('0'));
            if (toCard) c.addCardShot(name, payload('s'));
            else c.addMemoryShot(name, payload('s'));
            c.addLater(20ms, [next](FakeCamera& later) { if (const auto shoot = next.lock()) (*shoot)(later); });
        };
        rig.camera->set([next](FakeCamera& c) { c.addLater(0ms, [next](FakeCamera& later) { (*next)(later); }); });
        QTRY_VERIFY(!rig.imported.isEmpty());

        rig.session->disconnectCamera();
        const bool left = QTest::qWaitFor([&] { return !rig.phases.isEmpty() && rig.phases.last() == CameraPhase::Idle; }, 3000);
        *shooting = false;
        QVERIFY(left);
        QCOMPARE(rig.phase(), CameraPhase::Idle);
        QVERIFY(rig.imported.size() > 1);
        // 存到卡里的断开后还在卡上，只有相机内存里的才需要提醒。
        QCOMPARE(rig.shutters, toCard ? QVector<CameraErrorCode>{} : QVector<CameraErrorCode>{CameraErrorCode::ShotMayBeLost});
    }

    void leavingADeadCameraDoesNotWaitForTheShot() {
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = timing.lastShotGrace = 60s;
        Rig rig(timing);
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.session->pressShutter();
        QTRY_COMPARE(rig.phase(), CameraPhase::Capturing);
        rig.session->shutdown();
        QTest::qWait(100);
        QCOMPARE(rig.phase(), CameraPhase::Capturing);
        rig.camera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE_WITH_TIMEOUT(rig.phase(), CameraPhase::Closed, 2000);
        QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::ConnectionLost});
    }

    void aShutterPressStuckBehindSlowWorkDoesNotFireLater() {
        CameraTetherSession::Timing timing = quick();
        timing.staleShutter = 50ms;
        Rig rig(timing);
        rig.connectCamera();
        rig.camera->set([](FakeCamera& c) { c.hold = true; });
        rig.session->listCard();
        rig.session->pressShutter();
        QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        QTest::qWait(100);
        rig.camera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::CameraBusy);
        QCOMPARE(rig.camera->get(&FakeCamera::shutters), 0);
    }

    void unpluggingDuringADownloadEndsInLostAndCanBeResumed() {
        Rig rig;
        for (const char* name : {"A.ARW", "B.ARW", "C.ARW"}) rig.camera->putOnCard(QString::fromLatin1(name), payload(name[0]));
        rig.connectCamera();
        const QVector<CardPhoto> photos = rig.listCard();
        rig.camera->set([](FakeCamera& c) { c.unplugAfterBytes = 1000; });
        rig.session->importFromCard(photos);
        QTRY_COMPARE(rig.phase(), CameraPhase::Lost);
        QTRY_COMPARE(rig.summaries.size(), 1);
        QCOMPARE(rig.summaries[0].stoppedBy.code, CameraErrorCode::ConnectionLost);
        QCOMPARE(rig.summaries[0].notStarted, 2);
        QCOMPARE(rig.failed, QVector<CameraErrorCode>{CameraErrorCode::ConnectionLost});
        QCOMPARE(rig.session->status().error.code, CameraErrorCode::ConnectionLost);
        QVERIFY(rig.files().isEmpty());
        QVERIFY(rig.partials().isEmpty());

        rig.camera->set([](FakeCamera& c) { c.unplugAfterBytes = -1; c.plugged = true; });
        rig.connectCamera();
        rig.session->importFromCard(photos);
        QTRY_COMPARE(rig.summaries.size(), 2);
        QCOMPARE(rig.summaries[1].imported, 3);
    }

    void unpluggingInAnyStateEndsInLost_data() {
        QTest::addColumn<int>("phase");
        QTest::newRow("ready") << int(CameraPhase::Ready);
        QTest::newRow("listing") << int(CameraPhase::Listing);
        QTest::newRow("capturing") << int(CameraPhase::Capturing);
    }
    void unpluggingInAnyStateEndsInLost() {
        QFETCH(int, phase);
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = 10s;
        Rig rig(timing);
        rig.camera->previewJpeg = jpeg();
        rig.connectCamera();
        rig.session->setLiveView(true);
        if (phase == int(CameraPhase::Listing)) {
            rig.camera->set([](FakeCamera& c) { c.hold = true; });
            rig.session->listCard();
        } else if (phase == int(CameraPhase::Capturing)) {
            rig.session->pressShutter();
        }
        QTRY_COMPARE(int(rig.phase()), phase);
        rig.camera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(rig.phase(), CameraPhase::Lost);
        QVERIFY(!rig.session->status().liveView);
        if (phase == int(CameraPhase::Capturing)) {
            QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::ConnectionLost});
        }
        rig.session->pressShutter();
        QTRY_VERIFY(!rig.rejected.isEmpty() && rig.rejected.last().code == CameraErrorCode::WrongState);
    }

    void liveViewIsBoundedAndKeepsOnlyTheLatestFrame() {
        Rig rig;
        rig.camera->previewJpeg = jpeg();
        rig.connectCamera();
        rig.session->setLiveView(true);
        QTRY_VERIFY(rig.camera->get(&FakeCamera::previewFrames) > 0);

        const int before = rig.camera->get(&FakeCamera::previewFrames);
        QElapsedTimer clock;
        clock.start();
        QTest::qWait(1500);
        const int frames = rig.camera->get(&FakeCamera::previewFrames) - before;
        const double seconds = clock.elapsed() / 1000.0;
        qInfo("%d frames in %.2f s", frames, seconds);
        QVERIFY(frames <= seconds * 10 + 1);
        QVERIFY(frames >= 5);

        // 界面一直没取帧：只提醒过一次，信箱里是最新的一帧。
        QCOMPARE(rig.frameSignals, 1);
        const std::optional<CameraLiveViewFrame> latest = rig.session->takeLiveViewFrame();
        QVERIFY(latest);
        QVERIFY(latest->sequence >= quint64(before + frames - 1));
        QCOMPARE(latest->image.size(), QSize(64, 48));
        QTRY_COMPARE(rig.frameSignals, 2);
        QVERIFY(rig.session->takeLiveViewFrame()->sequence > latest->sequence);

        rig.session->setLiveView(false);
        QTRY_VERIFY(!rig.session->status().liveView);
        QCOMPARE(rig.camera->get(&FakeCamera::previewStops), 1);
        const int stopped = rig.camera->get(&FakeCamera::previewFrames);
        QTest::qWait(250);
        QCOMPARE(rig.camera->get(&FakeCamera::previewFrames), stopped);
        QVERIFY(!rig.session->takeLiveViewFrame());
    }

    void liveViewThatKeepsFailingIsTurnedOff() {
        Rig rig;
        rig.camera->previewJpeg = jpeg();
        rig.connectCamera();
        rig.camera->set([](FakeCamera& c) { c.previewJpeg = "not a jpeg"; });
        rig.session->setLiveView(true);
        QTRY_COMPARE_WITH_TIMEOUT(rig.liveViewStops, QVector<CameraErrorCode>{CameraErrorCode::CameraFault}, 10s);
        QVERIFY(!rig.session->status().liveView);
        QCOMPARE(rig.phase(), CameraPhase::Ready);
        QVERIFY(rig.rejected.isEmpty());
    }

    // “按时”：等在途照片时最多用完 lastShotGrace，其余状态立即退出。
    void shutsDownPromptlyFromAnyState_data() {
        QTest::addColumn<int>("phase");
        QTest::newRow("idle") << int(CameraPhase::Idle);
        QTest::newRow("ready") << int(CameraPhase::Ready);
        QTest::newRow("listing") << int(CameraPhase::Listing);
        QTest::newRow("importing") << int(CameraPhase::Importing);
        QTest::newRow("capturing") << int(CameraPhase::Capturing);
        QTest::newRow("lost") << int(CameraPhase::Lost);
    }
    void shutsDownPromptlyFromAnyState() {
        QFETCH(int, phase);
        CameraTetherSession::Timing timing = quick();
        timing.shutterTimeout = 60s;
        Rig rig(timing);
        rig.camera->previewJpeg = jpeg();
        rig.camera->putOnCard(QStringLiteral("A.ARW"), payload('a'));
        if (phase != int(CameraPhase::Idle)) {
            rig.connectCamera();
            const QVector<CardPhoto> photos = rig.listCard();
            rig.session->setLiveView(true);
            rig.camera->set([](FakeCamera& c) { c.hold = true; });
            if (phase == int(CameraPhase::Listing)) rig.session->listCard();
            if (phase == int(CameraPhase::Importing)) rig.session->importFromCard(photos);
            if (phase == int(CameraPhase::Capturing)) rig.session->pressShutter();
            if (phase == int(CameraPhase::Lost)) rig.camera->set([](FakeCamera& c) { c.plugged = false; });
        }
        QTRY_COMPARE(int(rig.phase()), phase);
        QElapsedTimer clock;
        clock.start();
        rig.session->shutdown();
        QTRY_COMPARE(rig.phase(), CameraPhase::Closed);
        rig.session.reset();
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
        if (phase == int(CameraPhase::Capturing)) {
            QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::ShotMayBeLost});
        }
        QVERIFY(rig.camera->get(&FakeCamera::destroyed));
        QVERIFY(rig.partials().isEmpty());
        // 所有相机调用都在同一个线程上，且不是界面线程。
        QVERIFY(rig.camera->get(&FakeCamera::oneThread));
        QVERIFY(rig.camera->get(&FakeCamera::thread) != std::this_thread::get_id());
    }
};

QTEST_GUILESS_MAIN(CameraTetherSessionTests)
#include "camera_tether_session_tests.moc"
