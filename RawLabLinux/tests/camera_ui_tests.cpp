#include "Bridge/Camera/CameraWorkspaceController.h"
#include "Bridge/DevelopController.h"
#include "Tether/GphotoUsbTransport.h"
#include "Tether/Sony/SonyAccessStore.h"
#include "Tether/Sony/SonyWifiImportTransport.h"
#include "fake_camera_transport.h"
#include "loopback_sony_camera.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <memory>
#include <optional>

Q_IMPORT_QML_PLUGIN(RawLabLinuxPlugin)

using namespace rawlab;
using namespace std::chrono_literals;

namespace {

const QByteArray kHostKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
const QByteArray kOtherKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

// 画一张像照片的图，缩略图、取景和截图都用它。
QByteArray scenery(int seed, QSize size) {
    QRandomGenerator random(static_cast<quint32>(seed));
    QImage image(size, QImage::Format_RGB32);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const int hue = 190 + random.bounded(50);
    QLinearGradient sky(0, 0, 0, size.height());
    sky.setColorAt(0, QColor::fromHsv(hue, 150, 190));
    sky.setColorAt(0.65, QColor::fromHsv((hue + 190) % 360, 70, 240));
    painter.fillRect(image.rect(), sky);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 246, 214));
    painter.drawEllipse(QPointF(size.width() * random.bounded(0.8) + size.width() * 0.1, size.height() * 0.35), size.height() * 0.07, size.height() * 0.07);
    for (int layer = 0; layer < 4; ++layer) {
        QPainterPath hills(QPointF(0, size.height()));
        const double base = size.height() * (0.5 + layer * 0.12), swing = size.height() * 0.09;
        const double phase = random.bounded(6.28), pace = 1.5 + random.bounded(2.0);
        for (int x = 0; x <= size.width(); x += 4) hills.lineTo(x, base + swing * std::sin(phase + pace * 6.28 * x / size.width()) * 0.6);
        hills.lineTo(size.width(), size.height());
        painter.setBrush(QColor::fromHsv(140 + random.bounded(40), 90 + layer * 25, 130 - layer * 28));
        painter.drawPath(hills);
    }
    painter.end();
    QByteArray bytes;
    QBuffer buffer(&bytes);
    image.save(&buffer, "JPEG", 88);
    return bytes;
}

QByteArray raw(char seed, int size) {
    QByteArray bytes(size, seed);
    return bytes.replace(0, 4, QByteArray("II\x2a\x00", 4));
}

bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF; });
}

void collectTexts(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTexts(child, out);
}

}  // namespace

// 用真实主窗口走一遍相机工作区：USB 一侧是假相机，Wi-Fi 一侧是本机上说真实协议的假 Sony 相机。
// 设置 RAWLAB_CAMERA_SCREENSHOT_DIR 时顺带保存每个状态的截图。
class CameraUiTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle(QStringLiteral("Basic"));
        shots_ = qEnvironmentVariable("RAWLAB_CAMERA_SCREENSHOT_DIR");
        // 每个用例都换主目录，用户装的中文字体要另外指过去，否则量到的是缺字方块的宽度。
        const QString fonts = qEnvironmentVariable("XDG_DATA_HOME", QDir::home().filePath(QStringLiteral(".local/share"))) + QStringLiteral("/fonts");
        qputenv("XDG_CACHE_HOME", cache_.filePath(QStringLiteral("cache")).toUtf8());
        qputenv("XDG_DATA_HOME", cache_.path().toUtf8());
        if (QFile::exists(fonts)) QVERIFY(QFile::link(fonts, cache_.filePath(QStringLiteral("fonts"))));
    }

    void init() {
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
        locale_ = QStringLiteral("zh");
        data_.emplace();
        qputenv("RAWLAB_DATA_DIR", data_->filePath(QStringLiteral("rawlab")).toUtf8());
        qputenv("HOME", data_->path().toUtf8());
        usb_ = std::make_shared<FakeCamera>();
        usbTransport_ = [this] { return std::make_unique<FakeCameraTransport>(usb_); };
        sony_ = std::make_unique<LoopbackSonyCamera>();
        warnings_.clear();
    }

    void cleanup() {
        engine_.reset();
        cameras_.reset();
        sony_.reset();
        data_.reset();
    }

    void usbStates_data() { locales(); }
    void usbStates() {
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
        QTRY_VERIFY(!cameras_->usb()->notice().isEmpty());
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
        QFile blocker(data_->filePath(QStringLiteral("blocker")));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        cameras_->chooseImportFolder(QUrl::fromLocalFile(blocker.fileName() + QStringLiteral("/Imports")));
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
        QVERIFY(!item("cameraDisconnectButton")->isEnabled());
        QVERIFY(!item("cameraShutterButton")->isEnabled());
        check("usb-waiting-for-last-photo");
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("idle"));
        QTRY_VERIFY(!cameras_->usb()->problem().isEmpty());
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
        QLocale::setDefault(QLocale(QLocale::English));
        locale_ = QStringLiteral("en");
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
        QTRY_COMPARE(cameras_->usb()->notice(), QStringLiteral("Saved 3 photos"));
        click("cameraNoticeDismiss");
        QVERIFY(cameras_->usb()->notice().isEmpty());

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
        QTRY_COMPARE(cameras_->usb()->notice(), QStringLiteral("已保存 2 张"));
        QCOMPARE(photos->newCount(), 0);
        check("virtual-camera-card");

        click("cameraTetherTab");
        click("cameraShutterButton");
        QTRY_VERIFY(!cameras_->usb()->latestShot().isEmpty());
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("ready"));
        check("virtual-camera-tether");
        QFile saved(cameras_->usb()->latestShot());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), jpeg);
        verifyNoWarnings();
    }
#endif

private:
    static void locales() {
        QTest::addColumn<QString>("locale");
        for (const char* name : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) QTest::newRow(name) << QString::fromLatin1(name);
    }

    static QByteArray fixture() {
        QFile file(QStringLiteral(RAWLAB_SOURCE_ROOT "/lutools/tests/fixtures/bayer-demosaic.dng"));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    void configureSsh(const QByteArray& key) {
        QFile config(data_->filePath(QStringLiteral("ssh.conf")));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("key=" + key + "\nuser=sony\npassword=secret\ncameraPort=" + QByteArray::number(sony_->port()) + "\n");
    }

    void fillCard(int count) {
        usb_->set([count](FakeCamera& c) {
            for (int i = 0; i < count; ++i) {
                const QString name = QStringLiteral("DSC0%1.%2").arg(1000 + i).arg(i % 4 == 3 ? QStringLiteral("JPG") : QStringLiteral("ARW"));
                c.card[name] = {QByteArray(400000 + i * 1000, char('a' + i)), 1766300000 + i * 61};
                c.thumbnails[name] = scenery(i, {320, 213});
            }
        });
    }

    void load(bool sonyNeedsLogin = false) {
        if (QTest::currentDataTag() != nullptr) {
            QFETCH(QString, locale);
            locale_ = locale.left(2);
            QLocale::setDefault(QLocale(locale));
        }
        QVERIFY(QFile::link(QStringLiteral(RAWLAB_FAKE_SSH), data_->filePath(QStringLiteral("ssh"))));
        configureSsh(kHostKey);
        QFile routes(data_->filePath(QStringLiteral("route")));
        QVERIFY(routes.open(QIODevice::WriteOnly));
        routes.write("Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n"
                     "wlan0\t00000000\t017AA8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n");
        routes.close();
        const CameraImportStore::Locations locations{data_->filePath(QStringLiteral("Pictures/RawLab Imports")), data_->filePath(QStringLiteral("cameras"))};
        cameras_ = std::make_unique<CameraWorkspaceController>(locations, [this, sonyNeedsLogin](const CameraImportStore::Locations& active) {
            CameraTetherSession::Timing timing;
            timing.eventPoll = 10ms;
            timing.lastShotGrace = 1500ms;
            timing.partnerWait = 100ms;
            auto access = std::make_shared<SonyAccessStore>(data_->filePath(QStringLiteral("sony-access.json")));
            SonyWifiImportTransport::Options wifi;
            wifi.clientIdFile = data_->filePath(QStringLiteral("client-id"));
            wifi.port = sonyNeedsLogin ? 1 : sony_->port();
            wifi.allowLoopback = true;
            wifi.routeTable = data_->filePath(QStringLiteral("route"));
            wifi.ssh.program = data_->filePath(QStringLiteral("ssh"));
            return CameraWorkspaceController::Sessions{
                std::make_unique<CameraTetherSession>(usbTransport_(), active, timing),
                std::make_unique<CameraTetherSession>(std::make_unique<SonyWifiImportTransport>(wifi, access), active, timing), access};
        });
        engine_.emplace();
        connect(&*engine_, &QQmlApplicationEngine::warnings, this, [this](const QList<QQmlError>& list) { warnings_ += list; });
        engine_->loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine_->rootObjects().isEmpty());
        window_ = qobject_cast<QQuickWindow*>(engine_->rootObjects().constFirst());
        QVERIFY(window_);
        controller_ = window_->property("controller").value<DevelopController*>();
        controller_->setGpuMode(SONY2FUJI_GPU_OFF);
        controller_->setPreviewLongEdge(256);
        QVERIFY(QTest::qWaitForWindowExposed(window_));
        window_->requestActivate();
        layer_ = window_->findChild<QObject*>(QStringLiteral("cameraLayer"));
        QVERIFY(layer_);
        layer_->setProperty("controller", QVariant::fromValue(cameras_.get()));
        cameras_->start();
        QTRY_VERIFY(cameras_->ready());
    }

    void openWorkspace() {
        QVERIFY(QMetaObject::invokeMethod(layer_, "open"));
        QTRY_VERIFY(popupOpen("cameraWorkspace"));
    }

    static QImage image(CameraPhotoModel* photos, int row) { return photos->data(photos->index(row), CameraPhotoModel::ImageRole).value<QImage>(); }
    static QList<int> selectedRows(CameraPhotoModel* photos) {
        QList<int> rows;
        for (int i = 0; i < photos->count(); ++i) if (photos->data(photos->index(i), CameraPhotoModel::SelectedRole).toBool()) rows << i;
        return rows;
    }

    // 弹窗内容和列表里的行不在主窗口的 QObject 树上，要沿画面树找。
    static QQuickItem* findVisual(QQuickItem* root, const QString& name) {
        if (root->objectName() == name && root->isVisible()) return root;
        for (QQuickItem* child : root->childItems()) {
            if (QQuickItem* found = findVisual(child, name)) return found;
        }
        return nullptr;
    }
    QQuickItem* item(const char* name) { return findVisual(window_->contentItem(), QString::fromLatin1(name)); }
    bool visible(const char* name) { return item(name) != nullptr; }
    QObject* popup(const char* name) { return layer_->findChild<QObject*>(QString::fromLatin1(name)); }
    bool popupOpen(const char* name) {
        const QObject* found = popup(name);
        return found != nullptr && found->property("opened").toBool();
    }

    void click(const char* name) {
        QTRY_VERIFY2(visible(name) && item(name)->isEnabled(), name);
        QTest::qWait(10);
        QQuickItem* target = item(name);
        QTest::mouseClick(window_, Qt::LeftButton, {}, target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint());
    }
    void clickRow(int row, Qt::KeyboardModifiers modifiers = {}) {
        QQuickItem* cell = nullptr;
        QVERIFY(QMetaObject::invokeMethod(item("cameraPhotoGridView"), "itemAtIndex", Q_RETURN_ARG(QQuickItem*, cell), Q_ARG(int, row)));
        QVERIFY(cell);
        QTest::mouseClick(window_, Qt::LeftButton, modifiers, cell->mapToScene(QPointF(cell->width() / 2, cell->height() / 2)).toPoint());
    }
    void type(const char* name, const char* text) {
        click(name);
        QTRY_VERIFY(item(name)->hasActiveFocus());
        for (const char* c = text; *c != '\0'; ++c) QTest::keyClick(window_, *c);
        QCOMPARE(item(name)->property("text").toString(), QString::fromLatin1(text));
    }

    // popupName 为空时检查主窗口。画面上的文字都要翻译过、没有残留的占位符，不超出自己和所在区域的宽度；按钮上的字必须完整。
    void check(const char* state, const char* popupName = "cameraWorkspace") {
        QTest::qWait(shots_.isEmpty() ? 40 : 350);
        const QString name = QString::fromLatin1(state);
        if (!shots_.isEmpty()) QVERIFY(window_->grabWindow().save(QStringLiteral("%1/%2-%3.png").arg(shots_, name, locale_)));
        QQuickItem* area = window_->contentItem();
        if (*popupName != '\0') {
            QObject* owner = popup(popupName);
            QVERIFY2(owner, state);
            area = owner->property("contentItem").value<QQuickItem*>();
        }
        QVERIFY2(area, state);
        QList<QQuickItem*> texts;
        collectTexts(area, texts);
        QVERIFY2(!texts.isEmpty(), state);
        for (QQuickItem* textItem : texts) {
            const QString text = textItem->property("text").toString();
            const QByteArray where = (name + QStringLiteral(": ") + text).toUtf8();
            QVERIFY2(locale_ == QLatin1String("zh") || locale_ == QLatin1String("ja") || !containsHan(text), where.constData());
            QVERIFY2(!text.contains(QStringLiteral("{0}")) && !text.contains(QStringLiteral("{1}")), where.constData());
            const QVariant contentWidth = textItem->property("contentWidth");
            if (contentWidth.isValid()) QVERIFY2(contentWidth.toReal() <= textItem->width() + 1.0, where.constData());
            const bool onButton = textItem->parentItem() && textItem->parentItem()->parentItem() &&
                textItem->parentItem()->parentItem()->inherits("QQuickAbstractButton");
            QVERIFY2(!onButton || !textItem->property("truncated").toBool(), where.constData());
            const qreal left = textItem->mapToItem(area, QPointF(0, 0)).x();
            QVERIFY2(left >= -1.0 && left + textItem->width() <= area->width() + 1.0, where.constData());
        }
    }

    void verifyNoWarnings() { QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString())); }

    QString shots_;
    QString locale_;
    QTemporaryDir cache_;
    std::optional<QTemporaryDir> data_;
    std::shared_ptr<FakeCamera> usb_;
    std::function<std::unique_ptr<CameraTransport>()> usbTransport_;
    std::unique_ptr<LoopbackSonyCamera> sony_;
    std::unique_ptr<CameraWorkspaceController> cameras_;
    std::optional<QQmlApplicationEngine> engine_;
    QList<QQmlError> warnings_;
    QQuickWindow* window_ = nullptr;
    QObject* layer_ = nullptr;
    DevelopController* controller_ = nullptr;
};

QTEST_MAIN(CameraUiTests)
#include "camera_ui_tests.moc"
