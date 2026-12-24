#include "camera_ui_harness.h"
#include "interrupted_import.h"

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

// 少见但必须说得清楚的状态：查找和连接途中、各种连不上、读卡和预览失败、窄窗口。
// 每个状态都检查文字已翻译、放得下，需要时保存截图。
class CameraUiStatesTests : public CameraUiHarness {
    Q_OBJECT

    using Code = CameraErrorCode;

    bool start() {
        [this] {
            QFETCH(QString, locale);
            useLocale(locale);
            load();
        }();
        return !QTest::currentTestFailed();
    }
    static void threeLocales() { locales({"zh_CN", "en_US", "de_DE"}); }
    static CameraError claimedBy(const char* program, qint64 pid) {
        CameraError error{Code::DeviceClaimed, {}};
        error.holder = CameraDeviceHolder{CameraDeviceHolder::Kind::OtherProgram, QString::fromLatin1(program), pid};
        return error;
    }
    void expectProblem(const char* state) {
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("idle"));
        check(state);
    }

private slots:
    void findingAndConnecting_data() { threeLocales(); }
    void findingAndConnecting() {
        usb_->holdEnumerate = true;
        if (!start()) return;
        openWorkspace();
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("scanning"));
        check("usb-scanning");
        usb_->set([](FakeCamera& c) {
            c.holdEnumerate = false;
            c.holdOpen = true;
        });
        click("cameraConnectButton");
        QTRY_VERIFY(visible("cameraCancelConnectButton"));
        check("usb-connecting");
        click("cameraCancelConnectButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("idle"));
        usb_->set([](FakeCamera& c) {
            c.holdOpen = false;
            c.openError = {Code::NoPermission, {}};
        });
        click("cameraConnectButton");
        expectProblem("usb-no-permission");
        usb_->set([](FakeCamera& c) { c.openError = claimedBy("darktable", 4242); });
        click("cameraConnectButton");
        QTRY_VERIFY(cardTitles().join(QString()).contains(QStringLiteral("darktable")));
        expectProblem("usb-held-by-program");
        for (const auto& [code, state] : {std::pair(Code::LibraryMissing, "usb-library-missing"), std::pair(Code::UnsupportedBuild, "usb-not-in-build")}) {
            usb_->set([code = code](FakeCamera& c) { c.enumerateError = {code, {}}; });
            const QString before = cameras_->usb()->problem();
            click("cameraFindButton");
            QTRY_VERIFY(cameras_->usb()->problem() != before && !cameras_->usb()->problem().isEmpty());
            QVERIFY(!visible("cameraConnectButton"));  // 上一次找到的相机不再当真
            expectProblem(state);
        }
        // 这个版本再找也没有用，主按钮改为带去 Wi-Fi 页。
        QVERIFY(!visible("cameraFindButton"));
        click("cameraUseWifiButton");
        QTRY_VERIFY(visible("cameraAddressField"));
        QTRY_VERIFY(item("cameraAddressField")->hasActiveFocus());
        verifyNoWarnings();
    }

    void wifiProblems_data() { threeLocales(); }
    void wifiProblems() {
        const auto camera = std::make_shared<FakeCamera>();
        camera->usbPort = QStringLiteral("192.168.122.1");
        camera->openError = {Code::ConnectionLost, QStringLiteral("closed"), {}};
        wifiTransport_ = [camera] { return std::make_unique<FakeCameraTransport>(camera); };
        if (!start()) return;
        openWorkspace();
        click("cameraSourceWifi");
        QTRY_COMPARE(item("cameraAddressField")->property("text").toString(), QStringLiteral("192.168.122.1"));
        click("cameraConnectAddressButton");
        QTRY_VERIFY(!cameras_->wifi()->problem().isEmpty());
        QTRY_COMPARE(cameras_->wifi()->phase(), QStringLiteral("idle"));
        check("wifi-failed");

        camera->set([](FakeCamera& c) { c.openError = {Code::AddressNotAllowed, {}}; });
        item("cameraAddressField")->setProperty("text", QStringLiteral("8.8.8.8"));
        const QString failed = cameras_->wifi()->problem();
        click("cameraConnectAddressButton");
        QTRY_VERIFY(!cameras_->wifi()->problem().isEmpty() && cameras_->wifi()->problem() != failed);
        QTRY_COMPARE(cameras_->wifi()->phase(), QStringLiteral("idle"));
        check("wifi-invalid-address");

        camera->set([](FakeCamera& c) {
            c.openError = {};
            c.holdOpen = true;
        });
        item("cameraAddressField")->setProperty("text", QStringLiteral("192.168.122.1"));
        click("cameraConnectAddressButton");
        QTRY_VERIFY(visible("cameraCancelConnectButton"));
        check("wifi-connecting");
        camera->set([](FakeCamera& c) { c.holdOpen = false; });
        QTRY_VERIFY(cameras_->wifi()->listed());
        camera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(cameras_->wifi()->phase(), QStringLiteral("lost"));
        check("wifi-lost");
        // 只有一个主按钮能重新连上。
        QVERIFY(!visible("cameraReconnectButton"));
        camera->set([](FakeCamera& c) { c.plugged = true; });
        click("cameraConnectAddressButton");
        QTRY_VERIFY(cameras_->wifi()->listed());
        verifyNoWarnings();
    }

    void readingTheCard_data() { threeLocales(); }
    void readingTheCard() {
        usb_->hold = true;
        if (!start()) return;
        openWorkspace();
        click("cameraConnectButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("listing"));
        check("usb-card-reading");
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_VERIFY(cameras_->usb()->listed());
        check("usb-card-empty");
        usb_->set([](FakeCamera& c) { c.listError = {Code::TooManyPhotos, {}}; });
        click("cameraRefreshButton");
        QTRY_VERIFY(!cameras_->usb()->listProblem().isEmpty());
        QVERIFY(!cameras_->usb()->listed());  // 没读成，不能说卡上没有照片
        QCOMPARE(cardTitles(), QStringList());
        check("usb-card-too-many");

        // 一张读不出来，其余照常导入。
        usb_->set([](FakeCamera& c) { c.listError = {}; });
        fillCard(9);
        click("cameraRefreshButton");
        CameraPhotoModel* photos = cameras_->usb()->photos();
        QTRY_COMPARE(photos->count(), 9);
        const QString broken = photos->data(photos->index(1), CameraPhotoModel::NameRole).toString();
        usb_->set([&broken](FakeCamera& c) { c.card.erase(broken); });
        for (int row : {0, 1, 2}) photos->toggle(row);
        click("cameraImportButton");
        QTRY_VERIFY(!cameras_->usb()->result().isEmpty());
        QTRY_VERIFY(!image(photos, 8).isNull());
        QCOMPARE(selectedRows(photos), QList<int>({1}));
        QCOMPARE(cameras_->usb()->notices().constFirst().toMap().value(QStringLiteral("steps")).toStringList(),
                 QStringList{localizedText(QStringLiteral("失败的照片仍保持选中，可以再次导入。"))});
        check("usb-photo-failed");
        // 换到联机页，这句结果就没有意义了。
        click("cameraTetherTab");
        QTRY_VERIFY(cardTitles().isEmpty());
        click("cameraCardTab");

        breakImportFolder();
        photos->clearSelection();
        for (int row : {3, 4, 5}) photos->toggle(row);
        click("cameraImportButton");
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
        check("usb-import-cannot-save");
        verifyNoWarnings();
    }

    void largePreview_data() { threeLocales(); }
    void largePreview() {
        fillCard(6);
        if (!start()) return;
        connectUsb();
        CameraPhotoModel* photos = cameras_->usb()->photos();
        QTRY_VERIFY(!image(photos, 5).isNull());
        usb_->set([](FakeCamera& c) { c.holdPreviews = true; });
        clickRow(2);
        QTest::keyClick(window_, Qt::Key_Return);
        QTRY_VERIFY(visible("cameraPreviewOverlay"));
        check("usb-preview-loading");
        usb_->set([](FakeCamera& c) {
            c.thumbnails.clear();
            c.holdPreviews = false;
        });
        QTRY_VERIFY(visible("cameraPreviewFailed"));
        check("usb-preview-failed");
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!visible("cameraPreviewOverlay"));
        verifyNoWarnings();
    }

    void shooting_data() { threeLocales(); }
    void shooting() {
        shutterTimeout_ = shots_.isEmpty() ? 300ms : 1500ms;
        fillCard(6);
        if (!start()) return;
        connectUsb();
        click("cameraTetherTab");
        check("usb-no-live-view");
        click("cameraShutterButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("capturing"));
        QVERIFY(!item("cameraShutterButton")->isEnabled());
        check("usb-capturing");
        QTRY_VERIFY(!cameras_->usb()->unsavedShots().title.isEmpty());
        check("usb-shutter-timeout");
        click("cameraNoticeDismiss");
        QTRY_VERIFY(cardTitles().isEmpty());

        // 导入途中换到联机页。
        click("cameraCardTab");
        for (int row : {0, 1, 2}) cameras_->usb()->photos()->toggle(row);
        usb_->set([](FakeCamera& c) { c.hold = true; });
        click("cameraImportButton");
        QTRY_VERIFY(cameras_->usb()->importProgress() > 0.05);
        click("cameraTetherTab");
        QVERIFY(item("cameraShutterStatus")->property("text").toString().endsWith(QStringLiteral("/ 3")));
        check("usb-tether-while-importing");
        usb_->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("ready"));

        // 提示里的键名也要翻译。
        QTRY_VERIFY(item("cameraShutterButton")->isEnabled());
        const QQuickItem* shutter = item("cameraShutterButton");
        QTest::mouseMove(window_, shutter->mapToScene(QPointF(shutter->width() / 2, shutter->height() / 2)).toPoint());
        const auto tooltipShown = [this] {
            QList<QQuickItem*> texts;
            collectTexts(window_->contentItem(), texts);
            return std::any_of(texts.begin(), texts.end(), [](const QQuickItem* textItem) {
                return textItem->property("text").toString().endsWith(QStringLiteral("(%1)").arg(localizedText(QStringLiteral("空格键"))));
            });
        };
        QTRY_VERIFY(tooltipShown());
        check("usb-shutter-tooltip");
        verifyNoWarnings();
    }

    void liveViewStops_data() { threeLocales(); }
    void liveViewStops() {
        usb_->previewJpeg = scenery(77, {1024, 680});
        if (!start()) return;
        connectUsb();
        click("cameraTetherTab");
        QTRY_VERIFY(!cameras_->usb()->liveFrame().isNull());
        usb_->set([](FakeCamera& c) { c.previewJpeg = "broken"; });
        QTRY_VERIFY_WITH_TIMEOUT(!cameras_->usb()->liveViewProblem().isEmpty(), 10000);
        check("usb-live-view-stopped");
        // 用户能自己重新打开。
        usb_->set([](FakeCamera& c) { c.previewJpeg = scenery(77, {1024, 680}); });
        click("cameraLiveViewSwitch");
        QTRY_VERIFY(!cameras_->usb()->liveFrame().isNull());
        verifyNoWarnings();
    }

    void recoveredPhotos_data() { threeLocales(); }
    void recoveredPhotos() {
        crashWhileStoring(importLocations(), raw('i', 400000));
        fillCard(6);
        if (!start()) return;
        QTRY_VERIFY(!cameras_->usb()->recovery().isEmpty());
        connectUsb();
        check("usb-recovered-photos");
        verifyNoWarnings();
    }

    // 最小窗口、很长的文件夹和机型名。
    void smallWindow_data() { locales(); }  // 最窄的窗口，六种语言都要放得下
    void smallWindow() {
        usb_->model = QStringLiteral("ILCE-7RM5 with a very long nickname that somebody typed into the camera");
        usb_->previewJpeg = scenery(77, {1024, 680});
        fillCard(24);
        if (!start()) return;
        const QString folder = data_->filePath(QStringLiteral("Pictures/2026/12 December/Client shoot with a really long folder name/Card imports"));
        QVERIFY(QDir().mkpath(folder));
        cameras_->chooseImportFolder(QUrl::fromLocalFile(folder));
        window_->resize(1000, 680);
        QTRY_COMPARE(window_->contentItem()->size(), QSizeF(1000, 680));
        usb_->set([](FakeCamera& c) { c.plugged = false; });
        openWorkspace();
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
        check("small-no-camera");
        click("cameraSourceWifi");
        check("small-wifi-connect");
        click("cameraSourceUsb");
        usb_->set([](FakeCamera& c) { c.plugged = true; });
        click("cameraFindButton");
        QTRY_VERIFY(visible("cameraConnectButton"));
        check("small-found");
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
        for (int row : {0, 1, 2}) cameras_->usb()->photos()->toggle(row);
        QTRY_VERIFY(!image(cameras_->usb()->photos(), 9).isNull());
        check("small-card");
        click("cameraTetherTab");
        QTRY_VERIFY(!cameras_->usb()->liveFrame().isNull());
        check("small-tether");
        click("cameraShutterButton");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("capturing"));
        click("cameraDisconnectButton");
        QTRY_VERIFY(visible("cameraLeavingText"));
        QVERIFY(!item("cameraLeavingText")->property("truncated").toBool());
        // 鼠标还停在已经不可用的按钮上，不能再有悬停的底色。
        QCOMPARE(item("cameraDisconnectButton")->property("background").value<QQuickItem*>()->property("color").value<QColor>(), QColor(QStringLiteral("#212124")));
        check("small-leaving");
        verifyNoWarnings();
    }
};

QTEST_MAIN(CameraUiStatesTests)
#include "camera_ui_states_tests.moc"
