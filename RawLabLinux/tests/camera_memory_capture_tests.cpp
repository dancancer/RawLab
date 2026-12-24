#include "camera_session_rig.h"
#include "interrupted_import.h"

// 只在相机内存里的照片：断开就没了，所以存不下、退出和崩溃时都不能悄悄丢掉。
class CameraMemoryCaptureTests : public QObject {
    Q_OBJECT

private slots:
    void aCaptureThatCannotBeStoredIsHeldUntilThereIsRoom() {
        Rig rig;
        const QString blocked = rig.dir.filePath(QStringLiteral("blocked"));
        QFile file(blocked);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        rig.session->setImportFolder(blocked);
        rig.camera->onShutter = [](FakeCamera& c) { c.addMemoryShot(QStringLiteral("capt0000.arw"), payload('h')); };
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.session->pressShutter();
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        QCOMPARE(rig.session->status().error.code, CameraErrorCode::StorageUnavailable);
        QTRY_COMPARE(rig.shutters, QVector<CameraErrorCode>{CameraErrorCode::CapturePending});

        rig.session->pressShutter();
        QTRY_COMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::CapturePending);
        rig.session->disconnectCamera();
        QTRY_COMPARE(rig.rejected.size(), 2);
        QCOMPARE(rig.rejected[1].code, CameraErrorCode::CapturePending);
        rig.session->retryHeldCapture();
        QTRY_COMPARE(rig.held.size(), 2);
        QVERIFY(rig.failed.isEmpty());
        QCOMPARE(rig.phase(), CameraPhase::HoldingCapture);
        QVERIFY(rig.imported.isEmpty());

        // 相机此时已经拔掉也不影响：照片在 RAM 里。
        rig.camera->set([](FakeCamera& c) { c.plugged = false; });
        rig.session->setImportFolder(rig.root);
        rig.session->retryHeldCapture();
        QTRY_COMPARE(rig.imported.size(), 1);
        QCOMPARE(readFile(rig.imported[0].path), payload('h'));
        QTRY_COMPARE(rig.phase(), CameraPhase::Lost);
    }

    void quittingWhileHoldingACaptureTriesOnceMore() {
        Rig rig;
        rig.blockStorage();
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('q'));
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        // 同一次快门的 JPEG 还在相机里排队。
        rig.camera->shootToMemory(QStringLiteral("capt0001.jpg"), payload('p'));
        rig.unblockStorage();
        rig.session.reset();
        QCOMPARE(rig.files().size(), 2);
    }

    // 退出时存不下：等用户决定，处理完才结束。同一次快门的 JPEG 也不能落下。
    void shuttingDownWaitsForADecisionAboutAHeldCapture_data() {
        QTest::addColumn<bool>("heldBefore");
        QTest::addColumn<bool>("discard");
        for (const bool before : {false, true}) {
            for (const bool discard : {false, true}) {
                QTest::addRow("%s, %s", before ? "held before" : "held on the way out", discard ? "discard" : "retry") << before << discard;
            }
        }
    }
    void shuttingDownWaitsForADecisionAboutAHeldCapture() {
        QFETCH(bool, heldBefore);
        QFETCH(bool, discard);
        Rig rig;
        rig.blockStorage();
        rig.connectCamera(CaptureTarget::CameraMemory);
        const auto shoot = [](FakeCamera& c) {
            c.addMemoryShot(QStringLiteral("capt0000.arw"), payload('q'));
            c.addMemoryShot(QStringLiteral("capt0001.jpg"), payload('p'));
        };
        if (heldBefore) {
            rig.camera->set(shoot);
            QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        } else {
            rig.camera->set([&shoot](FakeCamera& c) {
                c.hold = true;
                shoot(c);
            });
            QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        }
        rig.session->listCard();  // 退出前排着的命令不能打乱等待
        rig.session->shutdown();
        rig.camera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        QTest::qWait(150);
        QCOMPARE(rig.phase(), CameraPhase::HoldingCapture);

        rig.session->retryHeldCapture();
        QTest::qWait(50);
        QCOMPARE(rig.phase(), CameraPhase::HoldingCapture);
        rig.unblockStorage();
        if (discard) rig.session->discardHeldCapture();
        else rig.session->retryHeldCapture();
        QTRY_COMPARE(rig.phase(), CameraPhase::Closed);
        QTRY_COMPARE(rig.imported.size(), discard ? 1 : 2);
        QCOMPARE(readFile(rig.imported.last().path), payload('p'));
        QVERIFY(rig.failed.isEmpty());
    }

    void destroyingTheSessionDoesNotWaitForADecision() {
        Rig rig;
        rig.blockStorage();
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('q'));
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        rig.session->shutdown();
        QTest::qWait(50);
        QCOMPARE(rig.phase(), CameraPhase::HoldingCapture);
        QElapsedTimer clock;
        clock.start();
        rig.session.reset();
        QVERIFY2(clock.elapsed() < 1000, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(rig.camera->get(&FakeCamera::destroyed));
    }

    // 断开被拒绝后连接还要继续用，不能一直带着“已取消”的标志。
    void thumbnailsStillArriveAfterADisconnectThatHadToWait() {
        Rig rig;
        rig.camera->putOnCard(QStringLiteral("A.ARW"), payload('a'));
        rig.camera->thumbnails[QStringLiteral("A.ARW")] = jpeg();
        rig.blockStorage();
        rig.connectCamera(CaptureTarget::CameraMemory);
        const QVector<CardPhoto> photos = rig.listCard();
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('q'));
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        rig.session->disconnectCamera();
        QTRY_COMPARE(rig.rejected.size(), 1);
        rig.session->discardHeldCapture();
        QTRY_COMPARE(rig.phase(), CameraPhase::Ready);
        QSignalSpy thumbnails(rig.session.get(), &CameraTetherSession::thumbnailReady);
        rig.session->setWantedThumbnails(photos);
        QTRY_COMPARE(thumbnails.size(), 1);
    }

    void anInterruptedCaptureIsRecoveredOnTheNextStart() {
        Rig rig;
        const QByteArray bytes = payload('i');
        crashWhileStoring({rig.root, rig.metadata}, bytes);
        rig.session->recoverInterruptedImports();
        QTRY_COMPARE(rig.recoveries.size(), 1);
        QCOMPARE(rig.recoveries[0].recovered.size(), 1);
        QCOMPARE(readFile(rig.recoveries[0].recovered[0].path), bytes);
        rig.connectCamera();
        QCOMPARE(rig.recoveries.size(), 1);
    }

    void aFailedRecoveryIsTriedAgainOnTheNextConnection() {
        Rig rig;
        const QByteArray bytes = payload('i');
        crashWhileStoring({rig.root, rig.metadata}, bytes);
        const QString away = rig.dir.filePath(QStringLiteral("away"));
        QVERIFY(QDir().rename(rig.metadata, away));
        QFile blocker(rig.metadata);
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        rig.connectCamera();
        QTRY_COMPARE(rig.rejected.size(), 1);
        QCOMPARE(rig.rejected[0].code, CameraErrorCode::StorageUnavailable);
        QVERIFY(rig.recoveries.isEmpty());

        QVERIFY(blocker.remove());
        QVERIFY(QDir().rename(away, rig.metadata));
        rig.session->disconnectCamera();
        QTRY_COMPARE(rig.phase(), CameraPhase::Idle);
        rig.connectCamera();
        QTRY_COMPARE(rig.recoveries.size(), 1);
        QCOMPARE(readFile(rig.recoveries[0].recovered[0].path), bytes);
    }

    void aHeldCaptureCanBeDiscarded() {
        Rig rig;
        rig.blockStorage();
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), payload('q'));
        QTRY_COMPARE(rig.phase(), CameraPhase::HoldingCapture);
        rig.session->discardHeldCapture();
        QTRY_COMPARE(rig.phase(), CameraPhase::Ready);
        rig.unblockStorage();
        rig.camera->shootToMemory(QStringLiteral("capt0001.arw"), payload('r'));
        QTRY_COMPARE(rig.imported.size(), 1);
        QCOMPARE(readFile(rig.imported[0].path), payload('r'));
    }

    void sonyHeifCapturesGetAnOpenableName() {
        Rig rig;
        rig.connectCamera(CaptureTarget::CameraMemory);
        QByteArray heif = payload('e');
        heif.replace(4, 8, "ftypheix");
        rig.camera->shootToMemory(QStringLiteral("capt0000.arw"), heif);
        QTRY_COMPARE(rig.imported.size(), 1);
        QVERIFY(rig.imported[0].path.endsWith(QStringLiteral("capt0000.hif")));
        QCOMPARE(readFile(rig.imported[0].path), heif);
    }

    void shuttingDownStillSavesPhotosLeftInCameraMemory() {
        Rig rig;
        rig.connectCamera(CaptureTarget::CameraMemory);
        rig.camera->set([](FakeCamera& c) {
            c.hold = true;
            c.addMemoryShot(QStringLiteral("capt0000.arw"), payload('r'));
            c.addMemoryShot(QStringLiteral("capt0001.jpg"), payload('j'));
        });
        QTRY_VERIFY(rig.camera->get(&FakeCamera::halfway));
        rig.session->shutdown();
        QTest::qWait(50);
        rig.camera->set([](FakeCamera& c) { c.hold = false; });
        rig.session.reset();
        QCOMPARE(rig.files().size(), 2);
    }
};

QTEST_GUILESS_MAIN(CameraMemoryCaptureTests)
#include "camera_memory_capture_tests.moc"
