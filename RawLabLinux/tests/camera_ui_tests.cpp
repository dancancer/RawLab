#include "camera_ui_harness.h"

#include "Bridge/AiDenoise/AiDenoiseController.h"
#include "Bridge/LocalTools/LocalToolsController.h"
#include "ai_test_support.h"

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

class CameraUiTests : public CameraUiHarness {
    Q_OBJECT

    using AiPhase = AiDenoiseController::Phase;
    std::shared_ptr<ai_test::FakeAiCore> aiCore_;
    ai_test::HeldPrepare aiWork_;
    std::unique_ptr<ai_test::LoopbackServer> modelServer_;

    AiDenoiseController& ai() { return *controller_->ai(); }
    void useAi(const ai_test::ModelPackage& package, const QString& url) {
        aiCore_ = std::make_shared<ai_test::FakeAiCore>();
        aiWork_.install(*aiCore_);
        AiDenoiseServices services;
        services.core = aiCore_;
        services.descriptor = package.descriptor(url);
        services.download.allowLoopbackHttp = true;
        services.debounceMs = 20;
        ai().setServices(services);
        ai().activate();
    }
    // 当前照片的 AI 降噪停在处理中，直到 aiWork_.proceed 放行。
    void startAiPrepare() {
        const ai_test::ModelPackage package;
        QVERIFY(ai_test::installPackage(package, controller_->dataDir() + QStringLiteral("/AI/DualDn/") + ai_test::sha256(package.member("manifest.json"))));
        useAi(package, QStringLiteral("https://example.invalid/test-models.tar.gz"));
        QTRY_VERIFY(ai().canStart());
        ai().setEnabled(true);
        QTRY_COMPARE(ai().phase(), AiPhase::Preparing);
    }
    // 模型下载停在三分之一处。
    void startAiDownload() {
        const ai_test::ModelPackage package;
        modelServer_ = std::make_unique<ai_test::LoopbackServer>(
            ai_test::LoopbackServer::Response{200, package.archive, {}, true, package.archive.size() / 3});
        useAi(package, modelServer_->url());
        QTRY_COMPARE(ai().phase(), AiPhase::NoModel);
        ai().downloadModel();
        QTRY_VERIFY(ai().phase() == AiPhase::Downloading && ai().progress() > 0.0);
    }
    void openFirstPhoto(const QString& path) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(fixture()) > 0);
        file.close();
        controller_->openFile(path);
        QTRY_VERIFY(controller_->settledEpoch() > 0 && !controller_->busy());
    }

private slots:
    void usbStates_data() { locales(); }
    void usbStates() {
        QFETCH(QString, locale);
        useLocale(locale);
        load();
        if (QTest::currentTestFailed()) return;
        usb_->set([](FakeCamera& c) { c.plugged = false; });
        check("welcome", "");
        click("welcomeCameraButton");
        QTRY_VERIFY(popupOpen("cameraWorkspace"));
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
        check("usb-no-camera");

        usb_->set([](FakeCamera& c) {
            c.plugged = true;
            c.openError = {rawlab::CameraErrorCode::DeviceClaimed, {}};
            c.openError.holder = CameraDeviceHolder{CameraDeviceHolder::Kind::Gvfs, QStringLiteral("gvfsd-gphoto2"), 2817};
        });
        click("cameraFindButton");
        QTRY_VERIFY(visible("cameraConnectButton"));
        check("usb-found");
        click("cameraConnectButton");
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
        check("usb-device-claimed");

        usb_->set([](FakeCamera& c) {
            c.openError = {};
            c.previewJpeg = scenery(77, {1024, 680});
        });
        fillCard(24);
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        CameraPhotoModel* photos = cameras_->usb()->photos();
        for (int row : {1, 2}) photos->toggle(row);
        click("cameraImportButton");
        QTRY_VERIFY(!cameras_->usb()->result().isEmpty());
        for (int row : {0, 3, 4, 5, 9}) photos->toggle(row);
        QTRY_VERIFY(!image(photos, 15).isNull());
        check("usb-card-selection");

        usb_->set([](FakeCamera& c) { c.hold = true; });
        click("cameraImportButton");
        QTRY_VERIFY(cameras_->usb()->importProgress() > 0.05);
        check("usb-importing");
        QVERIFY(!item("cameraChooseFolderButton")->isEnabled());
        click("cameraStopImportButton");
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("ready"));

        click("cameraTetherTab");
        QTRY_VERIFY(!cameras_->usb()->liveFrame().isNull());
        check("usb-live-view-before-first-shot");
        // 用能真正显影的 DNG，右侧缩略图和“打开编辑”走的都是真实路径。
        usb_->set([](FakeCamera& c) {
            c.onShutter = [bytes = fixture()](FakeCamera& f) { f.addMemoryShot(QStringLiteral("DSC01234.DNG"), bytes); };
        });
        click("cameraShutterButton");
        QTRY_VERIFY(!cameras_->usb()->latestShot().isEmpty());
        QTRY_VERIFY(visible("cameraLatestShotName"));
        QTest::qWait(shots_.isEmpty() ? 50 : 2500);
        check("usb-live-view");

        // 保存位置坏了：照片留在内存里等用户处理。
        const QUrl good = QUrl::fromLocalFile(cameras_->importFolder());
        breakImportFolder();
        click("cameraShutterButton");
        QTRY_VERIFY(popupOpen("cameraHeldPhotoDialog"));
        check("usb-holding-capture", "cameraHeldPhotoDialog");
        QTest::keyClick(window_, Qt::Key_Escape);
        QVERIFY(popupOpen("cameraHeldPhotoDialog"));
        click("cameraHeldDiscard");
        check("usb-holding-discard", "cameraHeldPhotoDialog");
        click("cameraHeldKeep");
        cameras_->chooseImportFolder(good);
        click("cameraHeldRetry");
        QTRY_VERIFY(!popupOpen("cameraHeldPhotoDialog"));

        usb_->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("lost"));
        check("usb-lost");
        verifyNoWarnings();
    }

    // 按过快门、照片没来就断开或退出：先看得见在等，等不到再说清楚。
    void leavingStates_data() { locales(); }
    void leavingStates() {
        QFETCH(QString, locale);
        useLocale(locale);
        load();
        if (QTest::currentTestFailed()) return;
        usb_->set([](FakeCamera& c) { c.previewJpeg = scenery(77, {1024, 680}); });
        openWorkspace();
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        click("cameraTetherTab");
        click("cameraShutterButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("capturing"));
        click("cameraDisconnectButton");
        QTRY_VERIFY(visible("cameraLeavingText"));
        QVERIFY(item("cameraLeavingText")->property("text").toString() == localizedText(QStringLiteral("正在保存最后一张照片…")));
        QVERIFY(!item("cameraDisconnectButton")->isEnabled());
        QVERIFY(!item("cameraShutterButton")->isEnabled());
        // 窗口够宽时，会让位的几段文字都要完整。
        for (const char* name : {"cameraImportFolderText", "cameraNameText", "cameraLeavingText"}) QVERIFY2(!item(name)->property("truncated").toBool(), name);
        check("usb-waiting-for-last-photo");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("idle"));
        QTRY_VERIFY(!cameras_->usb()->unsavedShots().title.isEmpty());
        check("usb-shot-may-be-lost");

        click("cameraConnectButton");
        click("cameraShutterButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("capturing"));
        QSignalSpy ready(cameras_.get(), &CameraWorkspaceController::quitReady);
        QVERIFY(!window_->close());
        QTRY_VERIFY(popupOpen("cameraQuitPopup"));
        check("quit-waiting", "cameraQuitPopup");
        QTRY_VERIFY(visible("cameraQuitConfirm"));
        check("quit-photo-lost", "cameraQuitPopup");
        QCOMPARE(ready.size(), 0);
        click("cameraQuitConfirm");
        QCOMPARE(ready.size(), 1);
        verifyNoWarnings();
    }

    void wifiStates_data() { locales(); }
    void wifiStates() {
        QFETCH(QString, locale);
        useLocale(locale);
        sony_->set([](LoopbackSonyCamera& c) {
            for (int i = 0; i < 30; ++i) {
                const bool isRaw = i % 3 != 0;
                const QByteArray picture = scenery(i, {480, 320});
                c.photos.push_back({quint32(100 + i), 1, "DSC0" + QByteArray::number(2000 + i) + (isRaw ? ".ARW" : ".JPG"),
                                    isRaw ? raw(char(i), 300000) : picture, 1766300000000ULL + quint64(i) * 47000, picture});
            }
        });
        load(true);
        if (QTest::currentTestFailed()) return;
        openWorkspace();
        click("cameraSourceWifi");
        QTRY_VERIFY(visible("cameraAddressField"));
        item("cameraAddressField")->setProperty("text", QStringLiteral("127.0.0.1"));
        QTRY_COMPARE(cameras_->wifi()->cameras().size(), 1);
        check("wifi-connect");

        click("cameraConnectAddressButton");
        QTRY_VERIFY_WITH_TIMEOUT(popupOpen("cameraAccessDialog"), 10000);
        QCOMPARE(item("cameraAccessFingerprint")->property("text").toString(), QStringLiteral("SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU"));
        check("wifi-fingerprint", "cameraAccessDialog");
        // 没有勾选“指纹一致”之前不能提交。
        type("cameraAccessUser", "sony");
        type("cameraAccessPassword", "wrong");
        QVERIFY(!item("cameraAccessSubmit")->isEnabled());
        QTest::keyClick(window_, Qt::Key_Return);
        QVERIFY(popupOpen("cameraAccessDialog"));
        click("cameraAccessConfirm");
        QVERIFY(item("cameraAccessSubmit")->isEnabled());
        check("wifi-fingerprint-filled", "cameraAccessDialog");
        click("cameraAccessSubmit");
        QTRY_VERIFY_WITH_TIMEOUT(visible("cameraAccessRejected"), 10000);
        QCOMPARE(item("cameraAccessUser")->property("text").toString(), QStringLiteral("sony"));
        QVERIFY(item("cameraAccessPassword")->property("text").toString().isEmpty());
        check("wifi-login-rejected", "cameraAccessDialog");
        click("cameraAccessConfirm");
        type("cameraAccessPassword", "secret");
        click("cameraAccessSubmit");
        QTRY_VERIFY_WITH_TIMEOUT(cameras_->wifi()->listed(), 10000);
        QVERIFY(!popupOpen("cameraAccessDialog"));

        CameraPhotoModel* photos = cameras_->wifi()->photos();
        QCOMPARE(photos->count(), 30);
        QTRY_VERIFY(!image(photos, 17).isNull());
        for (int row : {0, 1, 4}) photos->toggle(row);
        QVERIFY(!visible("cameraTetherTab"));
        check("wifi-photo-grid");
        verifyNoWarnings();

        // 换了密钥的相机要重新核对。
        click("cameraDisconnectButton");
        QTRY_COMPARE(cameras_->wifi()->phase(), QStringLiteral("idle"));
        configureSsh(kOtherKey);
        click("cameraConnectAddressButton");
        QTRY_VERIFY_WITH_TIMEOUT(popupOpen("cameraAccessDialog"), 10000);
        QVERIFY(cameras_->wifi()->accessPrompt().value(QStringLiteral("changed")).toBool());
        check("wifi-key-changed", "cameraAccessDialog");
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!popupOpen("cameraAccessDialog"));
        QVERIFY(cameras_->wifi()->accessPrompt().isEmpty());
        QVERIFY(popupOpen("cameraWorkspace"));
    }

    void keyboardAndMouseSelectImportAndPreview() {
        useLocale(QStringLiteral("en_US"));
        load();
        if (QTest::currentTestFailed()) return;
        fillCard(12);
        QTest::keyClick(window_, Qt::Key_I, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(popupOpen("cameraWorkspace"));
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        CameraPhotoModel* photos = cameras_->usb()->photos();
        QTRY_VERIFY(item("cameraPhotoGridView")->hasActiveFocus());

        QTest::keyClick(window_, Qt::Key_Space);
        QTest::keyClick(window_, Qt::Key_Right);
        QTest::keyClick(window_, Qt::Key_Right);
        QTest::keyClick(window_, Qt::Key_Space);
        QCOMPARE(selectedRows(photos), QList<int>({0, 2}));
        clickRow(5);
        QCOMPARE(selectedRows(photos), QList<int>({5}));
        clickRow(7, Qt::ControlModifier);
        clickRow(9, Qt::ShiftModifier);
        QCOMPARE(selectedRows(photos), QList<int>({7, 8, 9}));

        QTest::keyClick(window_, Qt::Key_Return);
        QTRY_VERIFY(visible("cameraPreviewOverlay"));
        QCOMPARE(cameras_->usb()->previewName(), photos->data(photos->index(9), CameraPhotoModel::NameRole).toString());
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!visible("cameraPreviewOverlay"));
        QVERIFY(popupOpen("cameraWorkspace"));

        click("cameraImportButton");
        QTRY_COMPARE(photos->newCount(), 9);
        QVERIFY(selectedRows(photos).isEmpty());
        QTRY_COMPARE(cameras_->usb()->result(), QStringLiteral("Saved 3 photos"));
        click("cameraNoticeDismiss");
        QTRY_VERIFY(cardTitles().isEmpty());

        // 关闭工作区不影响相机，重新打开还在原处。
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!popupOpen("cameraWorkspace"));
        QVERIFY(cameras_->usb()->connected());
        QTest::keyClick(window_, Qt::Key_I, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(popupOpen("cameraWorkspace"));
        QCOMPARE(photos->count(), 12);
        verifyNoWarnings();
    }

    // 相机给的文字不可信，里面的标签不能被当成富文本去加载图片。
    void namesFromTheCameraAreShownAsPlainText() {
        const QString name = QStringLiteral("<img src='file:///x.png'>.ARW");
        usb_->putOnCard(name, raw('a', 5000));
        load();
        if (QTest::currentTestFailed()) return;
        openWorkspace();
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        clickRow(0);
        QTest::keyClick(window_, Qt::Key_Return);
        QTRY_VERIFY(visible("cameraPreviewOverlay"));
        QList<QQuickItem*> texts;
        collectTexts(popup("cameraWorkspace")->property("contentItem").value<QQuickItem*>(), texts);
        int shown = 0;
        for (const QQuickItem* textItem : texts) {
            if (textItem->property("text").toString() != name) continue;
            ++shown;
            QCOMPARE(textItem->property("textFormat").toInt(), int(Qt::PlainText));
        }
        QCOMPARE(shown, 2);
        verifyNoWarnings();
    }

    void aShotOpensInTheEditor() {
        load();
        if (QTest::currentTestFailed()) return;
        usb_->set([](FakeCamera& c) {
            c.previewJpeg = scenery(3, {640, 424});
            c.onShutter = [bytes = fixture()](FakeCamera& f) { f.addMemoryShot(QStringLiteral("capt0000.dng"), bytes); };
        });
        auto* menuItem = window_->findChild<QObject*>(QStringLiteral("importFromCameraMenuItem"));
        QVERIFY(menuItem);
        QVERIFY(QMetaObject::invokeMethod(menuItem, "triggered"));
        QTRY_VERIFY(popupOpen("cameraWorkspace"));
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        QVERIFY(!cameras_->usb()->liveView());
        click("cameraTetherTab");
        QTRY_VERIFY(cameras_->usb()->liveView());
        QTRY_VERIFY(item("cameraShutterButton")->hasActiveFocus());
        QTest::keyClick(window_, Qt::Key_Space);
        QTRY_VERIFY(visible("cameraOpenLatestButton"));
        const QString first = cameras_->usb()->latestShot();
        QVERIFY(controller_->currentPath() != first);
        // 拍完一张键盘焦点还在快门上，可以接着按空格。
        QTRY_VERIFY(item("cameraShutterButton")->isEnabled() && item("cameraShutterButton")->hasActiveFocus());
        click("cameraOpenLatestButton");
        QTRY_VERIFY(!popupOpen("cameraWorkspace"));
        QCOMPARE(controller_->currentPath(), first);
        QCOMPARE(window_->property("workspaceMode").toString(), QStringLiteral("editing"));
        // 工作区关着的时候不占用相机的取景。
        QTRY_VERIFY(!cameras_->usb()->liveView());

        // 打开“拍摄后自动打开编辑”后，机身快门拍的也直接出现在编辑界面。
        cameras_->setFollowShots(true);
        usb_->shootToMemory(QStringLiteral("capt0001.dng"), fixture() + "x");
        QTRY_VERIFY(cameras_->usb()->latestShot() != first);
        QTRY_COMPARE(controller_->currentPath(), cameras_->usb()->latestShot());
        verifyNoWarnings();
    }

    // 取景会占用相机。看不见的时候，不管是换到 Wi-Fi 还是关掉工作区，都要停下来。
    void liveViewStopsWhenItIsOutOfSight() {
        usb_->set([](FakeCamera& c) { c.previewJpeg = scenery(3, {640, 424}); });
        load();
        if (QTest::currentTestFailed()) return;
        connectUsb();
        click("cameraTetherTab");
        QTRY_VERIFY(cameras_->usb()->liveView());
        click("cameraSourceWifi");
        QTRY_VERIFY(!cameras_->usb()->liveView());
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!popupOpen("cameraWorkspace"));
        openWorkspace();
        click("cameraSourceUsb");
        QTRY_VERIFY(cameras_->usb()->liveView());
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!cameras_->usb()->liveView());
        verifyNoWarnings();
    }

    // “拍摄后自动打开编辑”不能在用户做到一半时把照片换掉，否则导出、裁切会落到新照片上。
    void aNewShotWaitsUntilTheEditorIsFree_data() {
        QTest::addColumn<QString>("busy");
        for (const char* busy : {"exportDialog", "batchExportDialog", "copyPasteScopeDialog", "presetSaveDialog", "shortcutsDialog",
                                 "aiModelDialog", "crop", "masks", "heal", "drag", "menu", "ai"}) QTest::newRow(busy) << QString::fromLatin1(busy);
    }
    void aNewShotWaitsUntilTheEditorIsFree() {
        QFETCH(QString, busy);
        load();
        if (QTest::currentTestFailed()) return;
        const QString first = data_->filePath(QStringLiteral("first.dng"));
        openFirstPhoto(first);
        if (QTest::currentTestFailed()) return;
        cameras_->usb()->findCameras();
        QTRY_COMPARE(cameras_->usb()->cameras().size(), 1);
        cameras_->usb()->connectToCamera(0);
        QTRY_VERIFY(cameras_->usb()->listed());
        cameras_->setFollowShots(true);

        const QPoint canvas(700, 400);
        QObject* menu = nullptr;
        if (busy == QLatin1String("crop")) {
            controller_->setCropToolActive(true);
            QTRY_VERIFY(controller_->cropToolActive());
        } else if (busy == QLatin1String("masks") || busy == QLatin1String("heal")) {
            const int tool = busy == QLatin1String("masks") ? LocalToolsController::ToolLocalMasks : LocalToolsController::ToolSpotHeal;
            controller_->localTools()->setActiveTool(tool);
            QCOMPARE(controller_->localTools()->activeTool(), tool);
        } else if (busy == QLatin1String("drag")) {
            QTest::mousePress(window_, Qt::LeftButton, {}, canvas);
        } else if (busy == QLatin1String("ai")) {
            startAiPrepare();
            if (QTest::currentTestFailed()) return;
        } else {
            menu = busy == QLatin1String("menu") ? window_->findChild<QObject*>(QStringLiteral("importFromCameraMenuItem"))->property("menu").value<QObject*>()
                                                 : window_->property(busy.toLatin1().constData()).value<QObject*>();
            QVERIFY(menu);
            QVERIFY(QMetaObject::invokeMethod(menu, "open"));
            QTRY_VERIFY(menu->property("opened").toBool());
        }
        usb_->shootToMemory(QStringLiteral("capt0001.dng"), fixture() + "1");
        usb_->shootToMemory(QStringLiteral("capt0002.dng"), fixture() + "2");
        QTRY_VERIFY(cameras_->usb()->latestShot().contains(QStringLiteral("capt0002")));
        QTest::qWait(80);
        QCOMPARE(controller_->currentPath(), first);

        if (busy == QLatin1String("crop")) controller_->setCropToolActive(false);
        else if (busy == QLatin1String("masks") || busy == QLatin1String("heal")) controller_->localTools()->deactivateTools();
        else if (busy == QLatin1String("drag")) QTest::mouseRelease(window_, Qt::LeftButton, {}, canvas);
        else if (busy == QLatin1String("ai")) aiWork_.proceed.release();
        else QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QTRY_COMPARE(controller_->currentPath(), cameras_->usb()->latestShot());
        verifyNoWarnings();
    }

    void aWaitingShotGivesWayToThePhotoTheUserChose() {
        load();
        if (QTest::currentTestFailed()) return;
        const QString first = data_->filePath(QStringLiteral("first.dng")), second = data_->filePath(QStringLiteral("second.dng"));
        for (const QString& path : {first, second}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(fixture()) > 0);
        }
        controller_->openFile(first);
        QTRY_VERIFY(controller_->hasPhoto());
        cameras_->usb()->findCameras();
        QTRY_COMPARE(cameras_->usb()->cameras().size(), 1);
        cameras_->usb()->connectToCamera(0);
        QTRY_VERIFY(cameras_->usb()->listed());
        cameras_->setFollowShots(true);
        controller_->setCropToolActive(true);
        QTRY_VERIFY(controller_->cropToolActive());
        usb_->shootToMemory(QStringLiteral("capt0001.dng"), fixture() + "1");
        QTRY_VERIFY(!cameras_->usb()->latestShot().isEmpty());
        controller_->openFile(second);  // 换照片会退出裁切
        QTRY_VERIFY(!controller_->cropToolActive());
        QTest::qWait(80);
        QCOMPARE(controller_->currentPath(), second);
    }

    void aPhotoThatCannotBeStoredCanStillBeDecidedWhileQuitting() {
        load();
        if (QTest::currentTestFailed()) return;
        cameras_->usb()->findCameras();
        QTRY_COMPARE(cameras_->usb()->cameras().size(), 1);
        cameras_->usb()->connectToCamera(0);
        QTRY_VERIFY(cameras_->usb()->listed());
        breakImportFolder();
        usb_->set([](FakeCamera& c) { c.hold = true; });
        usb_->shootToMemory(QStringLiteral("capt0000.arw"), raw('q', 50000));
        QTRY_VERIFY(usb_->get(&FakeCamera::halfway));
        QSignalSpy ready(cameras_.get(), &CameraWorkspaceController::quitReady);
        QVERIFY(!window_->close());
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_VERIFY(popupOpen("cameraHeldPhotoDialog"));
        QVERIFY(!popupOpen("cameraQuitPopup"));
        check("quit-holding-capture", "cameraHeldPhotoDialog");
        QCOMPARE(ready.size(), 0);
        click("cameraHeldDiscard");
        click("cameraHeldDiscardConfirm");
        QTRY_COMPARE(ready.size(), 1);
        verifyNoWarnings();
    }

    // 一次丢了上百张，退出按钮也要够得着；文件名来自相机，不能当富文本。
    void manyUnsavedShotsKeepTheQuitButtonInReach_data() { locales({"zh_CN", "de_DE"}); }
    void manyUnsavedShotsKeepTheQuitButtonInReach() {
        QFETCH(QString, locale);
        useLocale(locale);
        load();
        if (QTest::currentTestFailed()) return;
        connectUsb();
        usb_->set([](FakeCamera& c) {
            for (int i = 0; i < 150; ++i) {
                const QString name = QStringLiteral("<h1>DSC%1.ARW").arg(i, 5, 10, QLatin1Char('0'));
                c.addCardShot(name, raw('q', 5000));
                c.card.erase(name);
            }
        });
        const auto lost = [this] { return cameras_->usb()->unsavedShots().steps.join(QLatin1Char(' ')); };
        QTRY_VERIFY_WITH_TIMEOUT(lost().contains(localizedCount(QStringLiteral("另有 {0} 张"), 145)), 30000);
        QVERIFY(lost().contains(QStringLiteral("DSC00004")) && !lost().contains(QStringLiteral("DSC00005")));
        check("usb-many-photos-lost");
        QSignalSpy ready(cameras_.get(), &CameraWorkspaceController::quitReady);
        QVERIFY(!window_->close());
        QTRY_VERIFY(visible("cameraQuitConfirm"));
        check("quit-many-photos-lost", "cameraQuitPopup");
        QCOMPARE(item("cameraQuitText")->property("textFormat").toInt(), int(Qt::PlainText));
        const QQuickItem* button = item("cameraQuitConfirm");
        QVERIFY(window_->contentItem()->boundingRect().contains(button->mapRectToScene(button->boundingRect())));
        click("cameraQuitConfirm");
        QTRY_COMPARE(ready.size(), 1);
        verifyNoWarnings();
    }

    void closingTheWindowWaitsForTheLastPhoto() {
        load();
        if (QTest::currentTestFailed()) return;
        cameras_->usb()->findCameras();
        QTRY_COMPARE(cameras_->usb()->cameras().size(), 1);
        cameras_->usb()->connectToCamera(0);
        QTRY_VERIFY(cameras_->usb()->listed());
        usb_->set([](FakeCamera& c) { c.hold = true; });
        usb_->shootToMemory(QStringLiteral("capt0000.arw"), raw('q', 50000));
        QTRY_VERIFY(usb_->get(&FakeCamera::halfway));

        QSignalSpy ready(cameras_.get(), &CameraWorkspaceController::quitReady);
        QSignalSpy quit(&*engine_, &QQmlEngine::quit);
        QVERIFY(!window_->close());
        QVERIFY(window_->isVisible());
        QTRY_VERIFY(popupOpen("cameraQuitPopup"));
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(quit.size(), 1);
        QVERIFY(window_->close());
        verifyNoWarnings();
    }

    // 相机要等最后一张照片，同时 AI 还在下载模型或处理照片：照片照常存下来，AI 不能拖住退出。
    void quittingSavesThePhotoAndStopsAiWork_data() {
        QTest::addColumn<QString>("work");
        QTest::newRow("downloading the model") << QStringLiteral("download");
        QTest::newRow("preparing the photo") << QStringLiteral("prepare");
    }
    void quittingSavesThePhotoAndStopsAiWork() {
        QFETCH(QString, work);
        const bool preparing = work == QLatin1String("prepare");
        load();
        if (QTest::currentTestFailed()) return;
        openFirstPhoto(data_->filePath(QStringLiteral("first.dng")));
        if (QTest::currentTestFailed()) return;
        if (preparing) startAiPrepare(); else startAiDownload();
        if (QTest::currentTestFailed()) return;
        const int cancelledBefore = aiWork_.cancelled;
        cameras_->usb()->findCameras();
        QTRY_COMPARE(cameras_->usb()->cameras().size(), 1);
        cameras_->usb()->connectToCamera(0);
        QTRY_VERIFY(cameras_->usb()->listed());
        QVERIFY(QMetaObject::invokeMethod(window_->property("aiModelDialog").value<QObject*>(), "open"));
        usb_->set([](FakeCamera& c) { c.hold = true; });
        usb_->shootToMemory(QStringLiteral("capt0000.arw"), raw('q', 50000));
        QTRY_VERIFY(usb_->get(&FakeCamera::halfway));

        QSignalSpy quit(&*engine_, &QQmlEngine::quit);
        QVERIFY(!window_->close());
        QTRY_VERIFY(popupOpen("cameraQuitPopup"));
        QVERIFY(ai().working());  // 等照片的时候 AI 不受影响
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(quit.size(), 1);
        QVERIFY(window_->close());
        QCOMPARE(QFile(cameras_->usb()->latestShot()).size(), raw('q', 50000).size());
        verifyNoWarnings();

        QElapsedTimer teardown;
        teardown.start();
        engine_.reset();  // main() 退出事件循环之后做的事
        QVERIFY2(teardown.elapsed() < 3000, qPrintable(QString::number(teardown.elapsed())));
        QCOMPARE(aiWork_.cancelled - cancelledBefore, preparing ? 1 : 0);
        modelServer_.reset();
    }

#ifdef RAWLAB_VIRTUAL_GPHOTO2
    // 真实的 libgphoto2 和 ptp2 驱动，另一端是 vusb 模拟的 Nikon D750。
    void theRealDriverWorksFromTheScreen() {
        const QDir card(data_->filePath(QStringLiteral("card/DCIM/100NIKON")));
        QVERIFY(card.mkpath(QStringLiteral(".")));
        const QByteArray raw = fixture(), jpeg = scenery(5, {640, 424});
        for (const auto& [name, bytes] : {std::pair{"DSC_0001.DNG", raw}, {"DSC_0002.JPG", jpeg}}) {
            QFile file(card.filePath(QString::fromLatin1(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
        }
        qputenv("VCAMERADIR", data_->filePath(QStringLiteral("card")).toUtf8());
        usbTransport_ = [] { return std::make_unique<GphotoUsbTransport>(QByteArrayLiteral(RAWLAB_VIRTUAL_GPHOTO2)); };
        load();
        if (QTest::currentTestFailed()) return;
        openWorkspace();
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        QVERIFY(cameras_->usb()->cameras().first().toMap().value(QStringLiteral("name")).toString().contains(QStringLiteral("D750")));
        CameraPhotoModel* photos = cameras_->usb()->photos();
        QCOMPARE(photos->count(), 2);
        clickRow(0);
        clickRow(1, Qt::ShiftModifier);
        click("cameraImportButton");
        QTRY_COMPARE(cameras_->usb()->result(), QStringLiteral("已保存 2 张"));
        QCOMPARE(photos->newCount(), 0);
        check("virtual-camera-card");

        click("cameraTetherTab");
        // 虚拟相机没有实现取景。原因要一直看得见，后面拍成功了也不能只剩“取景已暂停”。
        QTRY_VERIFY_WITH_TIMEOUT(!cameras_->usb()->liveViewProblem().isEmpty(), 15000);
        click("cameraShutterButton");
        QTRY_VERIFY(!cameras_->usb()->latestShot().isEmpty());
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("ready"));
        QCOMPARE(item("cameraLiveViewText")->property("text").toString(), cameras_->usb()->liveViewProblem());
        check("virtual-camera-tether");
        QFile saved(cameras_->usb()->latestShot());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), jpeg);
        verifyNoWarnings();
    }
#endif
};

QTEST_MAIN(CameraUiTests)
#include "camera_ui_tests.moc"
