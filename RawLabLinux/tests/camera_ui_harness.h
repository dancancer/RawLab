#pragma once

#include "Bridge/Camera/CameraWorkspaceController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/LocalizedText.h"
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

using namespace rawlab;
using namespace std::chrono_literals;

inline const QByteArray kHostKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
inline const QByteArray kOtherKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

// 画一张像照片的图，缩略图、取景和截图都用它。
inline QByteArray scenery(int seed, QSize size) {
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

inline QByteArray raw(char seed, int size) {
    QByteArray bytes(size, seed);
    return bytes.replace(0, 4, QByteArray("II\x2a\x00", 4));
}

inline bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF; });
}

inline void collectTexts(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item->isVisible()) return;
    if (item->property("text").typeId() == QMetaType::QString && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTexts(child, out);
}

// 用真实主窗口走一遍相机工作区：USB 一侧是假相机，Wi-Fi 一侧是本机上说真实协议的假 Sony 相机。
// 设置 RAWLAB_CAMERA_SCREENSHOT_DIR 时顺带保存每个状态的截图。
class CameraUiHarness : public QObject {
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
        wifiTransport_ = nullptr;
        shutterTimeout_ = 75s;
        sony_ = std::make_unique<LoopbackSonyCamera>();
        warnings_.clear();
    }

    void cleanup() {
        engine_.reset();
        cameras_.reset();
        sony_.reset();
        data_.reset();
    }

protected:
    static void locales(std::initializer_list<const char*> names = {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) {
        QTest::addColumn<QString>("locale");
        for (const char* name : names) QTest::newRow(name) << QString::fromLatin1(name);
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

    CameraImportStore::Locations importLocations() const {
        return {data_->filePath(QStringLiteral("Pictures/RawLab Imports")), data_->filePath(QStringLiteral("cameras"))};
    }
    void useLocale(const QString& locale) {
        locale_ = locale.left(2);
        QLocale::setDefault(QLocale(locale));
    }
    void load(bool sonyNeedsLogin = false) {
        QVERIFY(QFile::link(QStringLiteral(RAWLAB_FAKE_SSH), data_->filePath(QStringLiteral("ssh"))));
        configureSsh(kHostKey);
        QFile routes(data_->filePath(QStringLiteral("route")));
        QVERIFY(routes.open(QIODevice::WriteOnly));
        routes.write("Iface\tDestination\tGateway\tFlags\tRefCnt\tUse\tMetric\tMask\tMTU\tWindow\tIRTT\n"
                     "wlan0\t00000000\t017AA8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n");
        routes.close();
        const CameraImportStore::Locations locations = importLocations();
        cameras_ = std::make_unique<CameraWorkspaceController>(locations, [this, sonyNeedsLogin](const CameraImportStore::Locations& active) {
            CameraTetherSession::Timing timing;
            timing.eventPoll = 10ms;
            timing.lastShotGrace = 1500ms;
            timing.shutterTimeout = shutterTimeout_;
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
                std::make_unique<CameraTetherSession>(wifiTransport_ ? wifiTransport_() : std::make_unique<SonyWifiImportTransport>(wifi, access), active, timing), access};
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

    // 保存位置指到一个普通文件里面，写盘一定失败。命令是排队执行的，再走完一次列卡就能确定已经生效。
    void breakImportFolder() {
        QFile blocker(data_->filePath(QStringLiteral("blocker")));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        cameras_->chooseImportFolder(QUrl::fromLocalFile(blocker.fileName() + QStringLiteral("/Imports")));
        QSignalSpy relisted(cameras_->usb()->photos(), &QAbstractItemModel::modelReset);
        cameras_->usb()->refreshPhotos();
        QTRY_COMPARE(relisted.size(), 1);
        QTRY_COMPARE(cameras_->usb()->phase(), QStringLiteral("ready"));
    }
    // 打开工作区并连上假相机。
    void connectUsb() {
        openWorkspace();
        click("cameraConnectButton");
        QTRY_VERIFY(cameras_->usb()->listed());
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
        // 布局在下一帧才更新，位置停住了再点。
        const auto centre = [this, name] {
            const QQuickItem* target = item(name);
            return target == nullptr ? QPoint(-1, -1) : target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
        };
        QPoint at, last;
        do {
            last = centre();
            QTest::qWait(30);
            at = centre();
        } while (at != last);
        QTest::mouseClick(window_, Qt::LeftButton, {}, at);
    }
    QStringList cardTitles() {
        QStringList titles;
        QList<QQuickItem*> texts;
        collectTexts(popup("cameraWorkspace")->property("contentItem").value<QQuickItem*>(), texts);
        for (const QQuickItem* textItem : texts) {
            if (textItem->objectName() == QLatin1String("cameraNoticeTitle")) titles << textItem->property("text").toString();
        }
        return titles;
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
            const QQuickItem* button = textItem;
            while (button != nullptr && !button->inherits("QQuickAbstractButton")) button = button->parentItem();
            QVERIFY2(button == nullptr || !textItem->property("truncated").toBool(), where.constData());
            QVERIFY2(button == nullptr || button->implicitWidth() <= button->width() + 1.0, where.constData());
            const qreal left = textItem->mapToItem(area, QPointF(0, 0)).x();
            QVERIFY2(left >= -1.0 && left + textItem->width() <= area->width() + 1.0, where.constData());
        }
        // 只有图标的按钮也不能被挤出去。
        QList<QQuickItem*> items = area->childItems();
        while (!items.isEmpty()) {
            QQuickItem* const child = items.takeLast();
            if (!child->isVisible()) continue;
            items += child->childItems();
            if (!child->inherits("QQuickAbstractButton")) continue;
            const QRectF bounds = child->mapRectToItem(area, QRectF(0, 0, child->width(), child->height()));
            QVERIFY2(area->boundingRect().adjusted(-1, -1, 1, 1).contains(bounds), (name + QStringLiteral(": ") + child->objectName()).toUtf8().constData());
        }
    }

    void verifyNoWarnings() { QVERIFY2(warnings_.isEmpty(), warnings_.isEmpty() ? "" : qPrintable(warnings_.first().toString())); }

    QString shots_;
    QString locale_;
    QTemporaryDir cache_;
    std::optional<QTemporaryDir> data_;
    std::shared_ptr<FakeCamera> usb_;
    std::function<std::unique_ptr<CameraTransport>()> usbTransport_;
    std::function<std::unique_ptr<CameraTransport>()> wifiTransport_;  // 为空时用真实的 Wi-Fi 实现连 sony_
    std::chrono::milliseconds shutterTimeout_{75000};
    std::unique_ptr<LoopbackSonyCamera> sony_;
    std::unique_ptr<CameraWorkspaceController> cameras_;
    std::optional<QQmlApplicationEngine> engine_;
    QList<QQmlError> warnings_;
    QQuickWindow* window_ = nullptr;
    QObject* layer_ = nullptr;
    DevelopController* controller_ = nullptr;
};
