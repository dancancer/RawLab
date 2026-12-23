#include <QtTest/QtTest>

#include "Bridge/Camera/CameraWorkspaceController.h"
#include "Bridge/LocalizedText.h"
#include "Tether/Sony/SonyAccessStore.h"
#include "fake_camera_transport.h"

#include <QBuffer>
#include <QFile>
#include <QImage>
#include <QLocale>
#include <QTemporaryDir>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

using namespace rawlab;
using namespace std::chrono_literals;

namespace {

QByteArray bytesOf(char seed, int size = 60000) { return QByteArray(size, seed); }

QByteArray jpeg(int width = 160, int height = 120) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    image.save(&buffer, "JPEG");
    return bytes;
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool containsHan(const QString& text) {
    return std::any_of(text.begin(), text.end(), [](QChar ch) { return ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF; });
}

// 两台假相机（USB 和 Wi-Fi 各一台）和一个真实的控制器。
struct Rig {
    Rig() { create(); }

    void create() {
        controller.reset();
        controller = std::make_unique<CameraWorkspaceController>(
            CameraImportStore::Locations{dir.filePath(QStringLiteral("Imports")), dir.filePath(QStringLiteral("data"))},
            [this](const CameraImportStore::Locations& locations) {
                ++sessions;
                CameraTetherSession::Timing timing;
                timing.eventPoll = 10ms;
                timing.shutterTimeout = shutterTimeout;
                timing.lastShotGrace = 1000ms;  // 写盘偶尔会卡几百毫秒，太短就等不到同一次快门的结果
                timing.partnerWait = 40ms;
                return CameraWorkspaceController::Sessions{
                    std::make_unique<CameraTetherSession>(std::make_unique<FakeCameraTransport>(usbCamera), locations, timing),
                    std::make_unique<CameraTetherSession>(std::make_unique<FakeCameraTransport>(wifiCamera), locations, timing), access};
            });
    }
    void start() {
        controller->start();
        QTRY_VERIFY(controller->ready());
    }
    CameraLink* usb() { return controller->usb(); }
    CameraLink* wifi() { return controller->wifi(); }

    void connectUsb() {
        usb()->findCameras();
        QTRY_COMPARE(usb()->cameras().size(), 1);
        usb()->connectToCamera(0);
        QTRY_VERIFY(usb()->listed());
        QTRY_COMPARE(usb()->phase(), QStringLiteral("ready"));
    }
    QStringList cards() {
        QStringList titles;
        for (const QVariant& card : usb()->notices()) titles << card.toMap().value(QStringLiteral("title")).toString();
        return titles;
    }
    QString toneOf(const char* kind) {
        for (const QVariant& card : usb()->notices()) {
            if (card.toMap().value(QStringLiteral("kind")) == QLatin1String(kind)) return card.toMap().value(QStringLiteral("tone")).toString();
        }
        return {};
    }
    // 保存位置指到一个普通文件里面，写盘一定失败。
    QUrl unusableFolder() {
        const QString blocker = dir.filePath(QStringLiteral("blocker"));
        QFile file(blocker);
        [&] { QVERIFY(file.open(QIODevice::WriteOnly)); }();
        return QUrl::fromLocalFile(blocker + QStringLiteral("/Imports"));
    }
    // 命令是排队执行的，再走完一次列卡就能确定新位置已经生效。
    void breakImportFolder() {
        controller->chooseImportFolder(unusableFolder());
        QSignalSpy relisted(usb()->photos(), &QAbstractItemModel::modelReset);
        usb()->refreshPhotos();
        QTRY_COMPARE(relisted.size(), 1);
        QTRY_COMPARE(usb()->phase(), QStringLiteral("ready"));
    }

    QTemporaryDir dir;
    std::shared_ptr<FakeCamera> usbCamera = std::make_shared<FakeCamera>();
    std::shared_ptr<FakeCamera> wifiCamera = std::make_shared<FakeCamera>();
    std::shared_ptr<SonyAccessStore> access = std::make_shared<SonyAccessStore>(dir.filePath(QStringLiteral("access.json")));
    std::chrono::milliseconds shutterTimeout = 200ms;
    int sessions = 0;
    std::unique_ptr<CameraWorkspaceController> controller;
};

const char* const kLocales[] = {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"};

}  // namespace

class CameraWorkspaceTests : public QObject {
    Q_OBJECT

private slots:
    void init() { QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China)); }

    void nothingRunsBeforeStart() {
        Rig rig;
        QTest::qWait(50);
        QCOMPARE(rig.sessions, 0);
        QVERIFY(!rig.controller->ready() && rig.controller->usb() == nullptr);
        QVERIFY(rig.controller->requestQuit());
        QVERIFY(QDir(rig.dir.path()).isEmpty());
        rig.start();
        rig.controller->start();
        QTest::qWait(50);
        QCOMPARE(rig.sessions, 1);
    }

    void interruptedImportsAreFinishedAfterStart() {
        Rig rig;
        rig.usbCamera->set([](FakeCamera& c) { c.addMemoryShot(QStringLiteral("capt0000.arw"), bytesOf('m')); });
        rig.start();
        // 留下一条“已收全、还没登记完”的记录：先正常保存，再从清单里去掉最后的“完成”。
        rig.connectUsb();
        QTRY_VERIFY(!rig.usb()->latestShot().isEmpty());
        const QString saved = rig.usb()->latestShot();
        rig.controller.reset();
        QString manifest;
        QDirIterator it(rig.dir.filePath(QStringLiteral("data")), {QStringLiteral("*.jsonl")}, QDir::Files);
        while (it.hasNext()) manifest = it.next();
        QVERIFY(!manifest.isEmpty());
        QList<QByteArray> lines = readFile(manifest).split('\n');
        lines.removeAll({});
        QVERIFY(lines.size() == 3 && lines.takeLast().contains("committed"));
        QFile file(manifest);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(lines.join('\n') + '\n');
        file.close();
        QVERIFY(QFile::exists(saved));

        rig.create();
        rig.start();
        QTRY_VERIFY2(!rig.usb()->recovery().isEmpty(), lines.join('\n').constData());
        QCOMPARE(rig.usb()->recovery(), QStringLiteral("已补存上次中断的 1 张照片。"));
        // 之后的失败和操作都不会把这句话冲掉，直到用户自己关掉。
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        rig.usb()->findCameras();
        QTRY_VERIFY(!rig.usb()->problem().isEmpty());
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = true; });
        rig.connectUsb();
        QVERIFY(rig.usb()->recovery().contains(QStringLiteral("已补存")));
        rig.usb()->dismissNotice(QStringLiteral("problem"));
        QVERIFY(!rig.usb()->recovery().isEmpty());
        rig.usb()->dismissNotice(QStringLiteral("recovery"));
        QCOMPARE(rig.cards(), QStringList());
    }

    void findingAndConnectingListsTheCard() {
        Rig rig;
        rig.start();
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        rig.usb()->findCameras();
        QTRY_COMPARE(rig.usb()->problem(), QStringLiteral("没有找到 USB 相机。"));
        QCOMPARE(rig.usb()->problemSteps().size(), 3);

        rig.usbCamera->set([](FakeCamera& c) { c.plugged = true; });
        rig.usbCamera->putOnCard(QStringLiteral("DSC00001.ARW"), bytesOf('a'), 1700000001);
        rig.usbCamera->putOnCard(QStringLiteral("DSC00002.JPG"), bytesOf('b'), 1700000002);
        rig.connectUsb();
        QVERIFY(rig.usb()->problem().isEmpty());
        QCOMPARE(rig.usb()->cameraName(), QStringLiteral("Sony ILCE-7M4"));
        CameraPhotoModel* photos = rig.usb()->photos();
        QCOMPARE(photos->count(), 2);
        // 刚拍的在前。
        QCOMPARE(photos->data(photos->index(0), CameraPhotoModel::NameRole).toString(), QStringLiteral("DSC00002.JPG"));
        QCOMPARE(photos->data(photos->index(0), CameraPhotoModel::KindRole).toString(), QStringLiteral("JPEG"));
        QCOMPARE(photos->data(photos->index(1), CameraPhotoModel::KindRole).toString(), QStringLiteral("RAW"));

        rig.usb()->disconnectCamera();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        QCOMPARE(photos->count(), 0);
    }

    void selectionFollowsTheUsualRules() {
        Rig rig;
        rig.start();
        for (int i = 0; i < 6; ++i) rig.usbCamera->putOnCard(QStringLiteral("DSC0000%1.ARW").arg(i), bytesOf(char('a' + i), 1000), 1700000000 - i);
        rig.connectUsb();
        CameraPhotoModel* photos = rig.usb()->photos();
        const auto selected = [photos] {
            QList<int> rows;
            for (int i = 0; i < photos->count(); ++i) if (photos->data(photos->index(i), CameraPhotoModel::SelectedRole).toBool()) rows << i;
            return rows;
        };
        photos->select(1);
        QCOMPARE(selected(), QList<int>({1}));
        photos->selectRange(3);
        QCOMPARE(selected(), QList<int>({1, 2, 3}));
        photos->toggle(2);
        photos->toggle(5);
        QCOMPARE(selected(), QList<int>({1, 3, 5}));
        photos->selectRange(4);
        QCOMPARE(selected(), QList<int>({4, 5}));
        photos->select(0);
        rig.usb()->importSelected();
        QTRY_COMPARE(rig.usb()->result(), QStringLiteral("已保存 1 张"));
        photos->selectAllNew();
        QCOMPARE(selected(), QList<int>({1, 2, 3, 4, 5}));
        // 刷新列表不丢掉选择。
        photos->clearSelection();
        photos->toggle(3);
        rig.usb()->refreshPhotos();
        QSignalSpy reset(photos, &QAbstractItemModel::modelReset);
        QTRY_COMPARE(reset.size(), 1);
        QCOMPARE(selected(), QList<int>({3}));
    }

    void importingReportsProgressAndMarksEachPhoto() {
        Rig rig;
        rig.start();
        for (const char* name : {"A.ARW", "B.ARW", "C.ARW"}) rig.usbCamera->putOnCard(QString::fromLatin1(name), bytesOf(name[0]));
        rig.connectUsb();
        CameraPhotoModel* photos = rig.usb()->photos();
        photos->selectAllNew();
        QCOMPARE(photos->selectedCount(), 3);
        rig.usbCamera->set([](FakeCamera& c) { c.hold = true; });
        rig.usb()->importSelected();
        QTRY_VERIFY(rig.usbCamera->get(&FakeCamera::halfway));
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("importing"));
        QCOMPARE(rig.usb()->importTotal(), 3);
        QTRY_VERIFY(rig.usb()->importProgress() > 0.1);
        QVERIFY(!rig.usb()->importName().isEmpty());

        rig.usb()->stopImport();
        rig.usbCamera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        QTRY_COMPARE(rig.usb()->result(), QStringLiteral("已保存 1 张 · 2 张未导入"));
        // 没导完不能打勾。
        QCOMPARE(rig.toneOf("result"), QStringLiteral("neutral"));
        QCOMPARE(photos->newCount(), 2);
        QCOMPARE(photos->selectedCount(), 2);

        rig.usb()->importSelected();
        QTRY_COMPARE(rig.usb()->result(), QStringLiteral("已保存 2 张"));
        QCOMPARE(rig.toneOf("result"), QStringLiteral("done"));
        rig.usb()->clearResult();
        QCOMPARE(rig.cards(), QStringList());
        QCOMPARE(photos->newCount(), 0);
        QVERIFY(rig.usb()->latestShot().isEmpty());

        // 磁盘写不进去：说明原因，选择保留着等用户重试。
        rig.usbCamera->putOnCard(QStringLiteral("D.ARW"), bytesOf('D'));
        rig.controller->chooseImportFolder(rig.unusableFolder());
        rig.usb()->refreshPhotos();
        QTRY_COMPARE(photos->count(), 4);
        photos->selectAllNew();
        const int selectedBefore = photos->selectedCount();
        QVERIFY(selectedBefore > 0);
        rig.usb()->importSelected();
        QTRY_VERIFY(rig.usb()->problem().contains(QStringLiteral("可用空间")));
        QCOMPARE(photos->selectedCount(), selectedBefore);
        QVERIFY(photos->data(photos->index(0), CameraPhotoModel::FailedRole).toBool() ||
                photos->data(photos->index(3), CameraPhotoModel::FailedRole).toBool());
    }

    void everyFailureSaysWhatToDo_data() {
        QTest::addColumn<CameraError>("error");
        QTest::addColumn<QString>("mentions");
        using Code = CameraErrorCode;
        const auto claimed = [](CameraDeviceHolder::Kind kind, const char* process, qint64 pid) {
            CameraError error{Code::DeviceClaimed, {}};
            error.holder = CameraDeviceHolder{kind, QString::fromLatin1(process), pid};
            return error;
        };
        QTest::newRow("gvfs") << claimed(CameraDeviceHolder::Kind::Gvfs, "gvfsd-gphoto2", 5) << QStringLiteral("gio mount -s gphoto2");
        QTest::newRow("kde") << claimed(CameraDeviceHolder::Kind::KioKamera, "kioworker", 5) << QStringLiteral("Dolphin");
        QTest::newRow("other program") << claimed(CameraDeviceHolder::Kind::OtherProgram, "darktable", 4242) << QStringLiteral("4242");
        QTest::newRow("unknown holder") << CameraError{Code::DeviceClaimed, {}} << QStringLiteral("digiKam");
        QTest::newRow("no permission") << CameraError{Code::NoPermission, {}} << QStringLiteral("libgphoto2");
        QTest::newRow("library missing") << CameraError{Code::LibraryMissing, {}} << QStringLiteral("apt install libgphoto2-6");
        QTest::newRow("library too old") << CameraError{Code::LibraryIncompatible, {}} << QStringLiteral("libgphoto2");
        QTest::newRow("built without usb") << CameraError{Code::UnsupportedBuild, {}} << QStringLiteral("Wi-Fi");
        QTest::newRow("camera fault") << CameraError{Code::CameraFault, {}} << QString();
    }
    void everyFailureSaysWhatToDo() {
        QFETCH(CameraError, error);
        QFETCH(QString, mentions);
        Rig rig;
        rig.start();
        rig.usb()->findCameras();
        QTRY_COMPARE(rig.usb()->cameras().size(), 1);
        rig.usbCamera->set([&error](FakeCamera& c) { c.openError = error; });
        rig.usb()->connectToCamera(0);
        QTRY_VERIFY(!rig.usb()->problem().isEmpty());
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        QVERIFY2(rig.usb()->problemSteps().join('\n').contains(mentions), qPrintable(rig.usb()->problemSteps().join('\n')));
        rig.usbCamera->set([](FakeCamera& c) { c.openError = {}; });
        rig.usb()->reconnect();
        QTRY_VERIFY(rig.usb()->connected());
        QVERIFY(rig.usb()->problem().isEmpty());
    }

    void everyProblemIsTranslated() {
        for (const char* locale : kLocales) {
            QLocale::setDefault(QLocale(QString::fromLatin1(locale)));
            const bool han = QString::fromLatin1(locale).startsWith(QStringLiteral("zh")) || QString::fromLatin1(locale).startsWith(QStringLiteral("ja"));
            for (int code = 1; code <= static_cast<int>(CameraErrorCode::CameraFault); ++code) {
                for (const bool wifi : {false, true}) {
                    CameraError error{static_cast<CameraErrorCode>(code), {}};
                    const bool silent = error.code == CameraErrorCode::Cancelled || error.code == CameraErrorCode::AccessAuthRequired;
                    for (const auto kind : {CameraDeviceHolder::Kind::Gvfs, CameraDeviceHolder::Kind::KioKamera, CameraDeviceHolder::Kind::OtherProgram}) {
                        error.holder = CameraDeviceHolder{kind, QStringLiteral("program"), 7};
                        const CameraProblem problem = describeCameraProblem(error, wifi);
                        QCOMPARE(problem.title.isEmpty(), silent);
                        const QString all = problem.title + problem.steps.join(QLatin1Char('\n'));
                        QVERIFY2(han || !containsHan(all), qPrintable(QStringLiteral("%1 %2: %3").arg(QString::fromLatin1(locale)).arg(code).arg(all)));
                        QVERIFY2(!all.contains(QLatin1Char('{')), qPrintable(all));
                    }
                }
            }
        }
    }

    void shotsAppearAndTheRawStaysInFront() {
        Rig rig;
        rig.start();
        rig.usbCamera->previewJpeg = jpeg(640, 480);
        rig.usbCamera->onShutter = [](FakeCamera& c) {
            c.addCardShot(QStringLiteral("DSC00009.ARW"), bytesOf('r'));
            c.addCardShot(QStringLiteral("DSC00009.JPG"), bytesOf('j'));
        };
        rig.connectUsb();
        QVERIFY(rig.usb()->canPressShutter() && rig.usb()->canPreview());
        rig.usb()->setLiveView(true);
        QTRY_COMPARE(rig.usb()->liveFrame().size(), QSize(640, 480));

        QStringList saved;
        connect(rig.usb(), &CameraLink::shotSaved, this, [&saved](const QString& path) { saved << path; });
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        QTRY_VERIFY(!rig.usb()->latestShot().isEmpty());
        QTest::qWait(80);
        QVERIFY(rig.usb()->latestShot().endsWith(QStringLiteral("DSC00009.ARW")));
        QCOMPARE(saved.size(), 1);
        QCOMPARE(readFile(rig.usb()->latestShot()), bytesOf('r'));

        rig.usb()->setLiveView(false);
        QTRY_VERIFY(rig.usb()->liveFrame().isNull());

        // 按了快门但照片一直没来。
        rig.usbCamera->set([](FakeCamera& c) { c.onShutter = nullptr; });
        rig.usb()->pressShutter();
        QTRY_VERIFY(rig.usb()->unsavedShots().title.contains(QStringLiteral("没有送来照片")));
        QCOMPARE(rig.usb()->phase(), QStringLiteral("ready"));
    }

    void aLostCameraCanBeReconnected() {
        Rig rig;
        rig.start();
        rig.usbCamera->putOnCard(QStringLiteral("A.ARW"), bytesOf('a'));
        rig.connectUsb();
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("lost"));
        QVERIFY(rig.usb()->problem().contains(QStringLiteral("已断开")));
        QVERIFY(!rig.usb()->connected());
        QCOMPARE(rig.usb()->photos()->count(), 0);
        QCOMPARE(rig.usb()->cameraName(), QStringLiteral("Sony ILCE-7M4"));
        // 重新插上后端口变了，“重新连接”要自己找到它。
        rig.usbCamera->set([](FakeCamera& c) {
            c.plugged = true;
            c.usbPort = QStringLiteral("usb:001,008");
        });
        rig.usb()->reconnect();
        QTRY_VERIFY(rig.usb()->listed());
        QCOMPARE(rig.usb()->photos()->count(), 1);
        QCOMPARE(rig.cards(), QStringList());

        // 没插上时说明怎么接；之后自己点“查找相机”只列出来，不会抢着连接。
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("lost"));
        rig.usb()->reconnect();
        QTRY_COMPARE(rig.usb()->problem(), QStringLiteral("没有找到 USB 相机。"));
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = true; });
        rig.usb()->findCameras();
        QTRY_COMPARE(rig.usb()->cameras().size(), 1);
        QTest::qWait(50);
        QCOMPARE(rig.usb()->phase(), QStringLiteral("idle"));
    }

    // 两台同型号的相机从名字上分不出来，不能替用户猜。
    void reconnectingAsksWhichOfTwoIdenticalCamerasToUse() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("lost"));
        rig.usbCamera->set([](FakeCamera& c) {
            c.plugged = true;
            c.usbPort = QStringLiteral("usb:001,009");
            c.twinPort = QStringLiteral("usb:001,008");
        });
        const int before = rig.usbCamera->get(&FakeCamera::opens);
        rig.usb()->reconnect();
        QTRY_COMPARE(rig.usb()->cameras().size(), 2);
        QTest::qWait(50);
        QCOMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        QCOMPARE(rig.usbCamera->get(&FakeCamera::opens), before);
        rig.usb()->connectToCamera(0);
        QTRY_VERIFY(rig.usb()->listed());
    }

    void aSecondConnectIsIgnoredWhileTheFirstIsPending() {
        Rig rig;
        rig.start();
        rig.usb()->findCameras();
        QTRY_COMPARE(rig.usb()->cameras().size(), 1);
        const int before = rig.usbCamera->get(&FakeCamera::opens);
        // 会话还在等清单的锁，没有进入 Connecting，界面也要立刻有反应。
        const int lock = ::open(QFile::encodeName(rig.dir.filePath(QStringLiteral("data/.lock"))).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        QVERIFY(lock >= 0 && ::flock(lock, LOCK_EX) == 0);
        rig.usb()->connectToCamera(0);
        QCOMPARE(rig.usb()->phase(), QStringLiteral("connecting"));
        rig.usb()->connectToCamera(0);
        QTest::qWait(60);
        QCOMPARE(rig.usb()->phase(), QStringLiteral("connecting"));
        ::close(lock);
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        QTest::qWait(60);
        QCOMPARE(rig.usbCamera->get(&FakeCamera::opens), before + 1);
        QCOMPARE(rig.cards(), QStringList());

        // 失败之后可以再连。
        rig.usb()->disconnectCamera();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        rig.usbCamera->set([](FakeCamera& c) { c.openError = {CameraErrorCode::CameraFault, {}}; });
        rig.usb()->connectToCamera(0);
        QTRY_VERIFY(!rig.usb()->problem().isEmpty());
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        rig.usbCamera->set([](FakeCamera& c) { c.openError = {}; });
        rig.usb()->connectToCamera(0);
        QTRY_VERIFY(rig.usb()->connected());
    }

    // RAW 没存下来而同一次快门的 JPEG 存成功了：不能因为后面这张就当作没事。
    void aLostRawStaysReportedAfterItsJpegIsSaved() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        QSignalSpy ready(rig.controller.get(), &CameraWorkspaceController::quitReady);
        rig.usbCamera->set([](FakeCamera& c) {
            c.addCardShot(QStringLiteral("DSC00010.ARW"), bytesOf('r'));
            c.card.erase(QStringLiteral("DSC00010.ARW"));
            c.addCardShot(QStringLiteral("DSC00010.JPG"), bytesOf('j'));
        });
        QTRY_VERIFY(rig.usb()->latestShot().endsWith(QStringLiteral("DSC00010.JPG")));
        const auto stillReported = [&rig] {
            const CameraProblem unsaved = rig.usb()->unsavedShots();
            return unsaved.title == QStringLiteral("有照片没有保存。") && unsaved.steps.first() == QStringLiteral("DSC00010.ARW");
        };
        QVERIFY(stillReported());
        QCOMPARE(rig.toneOf("shots"), QStringLiteral("problem"));

        // 之后的拍摄、导入和断开也都不会清掉它。
        rig.usbCamera->set([](FakeCamera& c) { c.onShutter = [](FakeCamera& f) { f.addCardShot(QStringLiteral("DSC00011.JPG"), bytesOf('k')); }; });
        rig.usb()->pressShutter();
        QTRY_VERIFY(rig.usb()->latestShot().endsWith(QStringLiteral("DSC00011.JPG")));
        rig.usb()->disconnectCamera();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        rig.connectUsb();
        QVERIFY(stillReported());

        // 工作区可能一直关着，退出前要说。那时已经不能马上重新连接，步骤要写成下次打开之后。
        QVERIFY(!rig.controller->requestQuit());
        QTRY_VERIFY(rig.controller->quitProblem().contains(QStringLiteral("DSC00010.ARW")));
        QVERIFY(rig.controller->quitProblem().contains(QStringLiteral("下次打开 RawLab")));
        QVERIFY(!rig.controller->quitProblem().contains(QStringLiteral("刷新照片列表")));
        QCOMPARE(ready.size(), 0);
    }

    void aDismissedShotFailureDoesNotHoldUpQuitting() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        QSignalSpy ready(rig.controller.get(), &CameraWorkspaceController::quitReady);
        rig.usb()->pressShutter();
        QTRY_VERIFY(!rig.usb()->unsavedShots().title.isEmpty());
        rig.usb()->dismissNotice(QStringLiteral("shots"));
        QCOMPARE(rig.cards(), QStringList());
        QVERIFY(!rig.controller->requestQuit());
        QTRY_COMPARE(ready.size(), 1);
        QVERIFY(rig.controller->quitProblem().isEmpty());
    }

    void aPhotoThatCannotBeStoredBlocksQuittingUntilItIsSaved() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        const QString goodFolder = rig.controller->importFolder();
        rig.breakImportFolder();
        rig.usbCamera->shootToMemory(QStringLiteral("capt0000.arw"), bytesOf('h'));
        QTRY_COMPARE(rig.usb()->heldPhoto(), QStringLiteral("capt0000.arw"));
        QTRY_VERIFY(!rig.usb()->heldReason().isEmpty());
        QVERIFY(!rig.controller->requestQuit());
        QVERIFY(!rig.controller->quitting());

        rig.usb()->retryHeldPhoto();
        QTest::qWait(60);
        QCOMPARE(rig.usb()->heldPhoto(), QStringLiteral("capt0000.arw"));

        rig.controller->chooseImportFolder(QUrl::fromLocalFile(goodFolder));
        rig.usb()->retryHeldPhoto();
        QTRY_VERIFY(rig.usb()->heldPhoto().isEmpty());
        QCOMPARE(readFile(rig.usb()->latestShot()), bytesOf('h'));
        QCOMPARE(rig.cards(), QStringList());
    }

    void aRefusedShutterPressIsShownWhenTheCardCouldNotBeListed() {
        Rig rig;
        rig.usbCamera->set([](FakeCamera& c) { c.listError = {CameraErrorCode::TooManyPhotos, {}}; });
        rig.start();
        rig.usb()->findCameras();
        QTRY_COMPARE(rig.usb()->cameras().size(), 1);
        rig.usb()->connectToCamera(0);
        QTRY_VERIFY(rig.usb()->listProblem().contains(QStringLiteral("10000")));
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        const QString reason = rig.usb()->listProblem();
        // 第二次按下时第一次还在拍，相机会拒绝它。
        rig.usb()->pressShutter();
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->problem(), QStringLiteral("相机正忙，请稍后再试。"));
        QCOMPARE(rig.usb()->listProblem(), reason);
    }

    void aHeldPhotoCanBeDiscarded() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        rig.breakImportFolder();
        rig.usbCamera->shootToMemory(QStringLiteral("capt0000.arw"), bytesOf('h'));
        QTRY_VERIFY(!rig.usb()->heldPhoto().isEmpty());
        rig.usb()->discardHeldPhoto();
        QTRY_VERIFY(rig.usb()->heldPhoto().isEmpty());
        QCOMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        QVERIFY(rig.usb()->latestShot().isEmpty());
    }

    void quittingSavesWhatIsOnItsWayFirst() {
        Rig rig;
        rig.start();
        rig.connectUsb();
        QSignalSpy ready(rig.controller.get(), &CameraWorkspaceController::quitReady);
        rig.usbCamera->set([](FakeCamera& c) { c.hold = true; });
        rig.usbCamera->shootToMemory(QStringLiteral("capt0000.arw"), bytesOf('q'));
        QTRY_VERIFY(rig.usbCamera->get(&FakeCamera::halfway));
        QVERIFY(!rig.controller->requestQuit());
        QVERIFY(rig.controller->quitting());
        QTest::qWait(80);
        QCOMPARE(ready.size(), 0);
        rig.usbCamera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(readFile(rig.usb()->latestShot()), bytesOf('q'));
        QVERIFY(rig.usbCamera->get(&FakeCamera::destroyed));
        QVERIFY(rig.controller->requestQuit());
    }

    // 退出途中才发现存不下：不能替用户放弃，也不能让用户退不出去。
    void aPhotoThatCannotBeStoredWhileQuittingWaitsForADecision_data() {
        QTest::addColumn<bool>("discard");
        QTest::newRow("another folder") << false;
        QTest::newRow("discard") << true;
    }
    void aPhotoThatCannotBeStoredWhileQuittingWaitsForADecision() {
        QFETCH(bool, discard);
        Rig rig;
        rig.start();
        rig.connectUsb();
        const QString goodFolder = rig.controller->importFolder();
        rig.breakImportFolder();
        QSignalSpy ready(rig.controller.get(), &CameraWorkspaceController::quitReady);
        rig.usbCamera->set([](FakeCamera& c) { c.hold = true; });
        rig.usbCamera->shootToMemory(QStringLiteral("capt0000.arw"), bytesOf('q'));
        QTRY_VERIFY(rig.usbCamera->get(&FakeCamera::halfway));
        QVERIFY(!rig.controller->requestQuit());
        rig.usbCamera->set([](FakeCamera& c) { c.hold = false; });
        QTRY_COMPARE(rig.usb()->heldPhoto(), QStringLiteral("capt0000.arw"));
        QVERIFY(rig.usb()->heldReason().contains(QStringLiteral("可用空间")));
        QVERIFY(!rig.controller->requestQuit());
        QTest::qWait(80);
        QCOMPARE(ready.size(), 0);
        if (discard) {
            rig.usb()->discardHeldPhoto();
        } else {
            rig.controller->chooseImportFolder(QUrl::fromLocalFile(goodFolder));
            rig.usb()->retryHeldPhoto();
        }
        QTRY_COMPARE(ready.size(), 1);
        QVERIFY(rig.controller->quitProblem().isEmpty());
        if (!discard) QCOMPARE(readFile(rig.usb()->latestShot()), bytesOf('q'));
        QVERIFY(rig.controller->requestQuit());
    }

    void leavingWaitsForTheShotOnItsWay() {
        Rig rig;
        rig.shutterTimeout = 5s;
        rig.start();
        rig.connectUsb();
        rig.usbCamera->set([](FakeCamera& c) {
            c.onShutter = [](FakeCamera& f) { f.addLater(150ms, [](FakeCamera& g) { g.addMemoryShot(QStringLiteral("capt0000.arw"), bytesOf('w')); }); };
        });
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("capturing"));
        rig.usb()->disconnectCamera();
        QCOMPARE(rig.usb()->phase(), QStringLiteral("leaving"));
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        QCOMPARE(readFile(rig.usb()->latestShot()), bytesOf('w'));
        QCOMPARE(rig.cards(), QStringList());

        // 一直没来的，要说清楚照片可能在哪里。
        rig.usbCamera->set([](FakeCamera& c) { c.onShutter = nullptr; });
        rig.usb()->reconnect();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("ready"));
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("capturing"));
        rig.usb()->disconnectCamera();
        QTRY_COMPARE(rig.usb()->unsavedShots().title, QStringLiteral("有照片没有保存。"));
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("idle"));
        QVERIFY(rig.usb()->unsavedShots().steps.join(QString()).contains(QStringLiteral("还在卡上")));
        QVERIFY(rig.usb()->unsavedShots().steps.join(QString()).contains(QStringLiteral("可能已经丢失")));
    }

    void quittingReportsAShotThatNeverArrived() {
        Rig rig;
        rig.shutterTimeout = 5s;
        rig.start();
        rig.connectUsb();
        QSignalSpy ready(rig.controller.get(), &CameraWorkspaceController::quitReady);
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("capturing"));
        QVERIFY(!rig.controller->requestQuit());
        QTRY_VERIFY(rig.controller->quitProblem().contains(QStringLiteral("可能已经丢失")));
        QCOMPARE(ready.size(), 0);
    }

    void unpluggingDuringAShotSaysThePhotoMayBeGone() {
        Rig rig;
        rig.shutterTimeout = 5s;
        rig.start();
        rig.connectUsb();
        rig.usb()->pressShutter();
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("capturing"));
        rig.usbCamera->set([](FakeCamera& c) { c.plugged = false; });
        QTRY_COMPARE(rig.usb()->phase(), QStringLiteral("lost"));
        QTRY_VERIFY(rig.usb()->unsavedShots().steps.join(QString()).contains(QStringLiteral("可能已经丢失")));
        QVERIFY(rig.usb()->problem().contains(QStringLiteral("已断开")));
    }

    void settingsSurviveARestart() {
        Rig rig;
        rig.start();
        const QString folder = rig.dir.filePath(QStringLiteral("Elsewhere"));
        rig.controller->chooseImportFolder(QUrl::fromLocalFile(folder));
        rig.controller->setFollowShots(true);
        rig.wifiCamera->putOnCard(QStringLiteral("A.ARW"), bytesOf('a'));
        rig.wifi()->connectToAddress(QStringLiteral(" 192.168.122.1 "));
        QTRY_VERIFY(rig.wifi()->listed());
        rig.create();
        rig.start();
        QCOMPARE(rig.controller->importFolder(), folder);
        QVERIFY(rig.controller->followShots());
        QCOMPARE(rig.wifi()->address(), QStringLiteral("192.168.122.1"));
        // 换过的位置真的用上了。
        rig.wifi()->connectToAddress(rig.wifi()->address());
        QTRY_VERIFY(rig.wifi()->listed());
        rig.wifi()->photos()->selectAllNew();
        rig.wifi()->importSelected();
        QTRY_VERIFY(!rig.wifi()->result().isEmpty());
        QCOMPARE(QDir(folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 1);
    }

    void accessAuthenticationAsksForWhatTheCameraShows() {
        Rig rig;
        rig.start();
        const QString fingerprint = QStringLiteral("SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU");
        const auto demand = [&](bool changed, bool rejected) {
            CameraError error{CameraErrorCode::AccessAuthRequired, {}};
            error.access = CameraAccessPrompt{rejected ? QStringLiteral("sony") : QString(), fingerprint, QStringLiteral("ssh-ed25519"), changed, rejected};
            rig.wifiCamera->set([&error](FakeCamera& c) { c.openError = error; });
        };
        demand(false, false);
        rig.wifi()->connectToAddress(QStringLiteral("192.168.122.1"));
        QTRY_VERIFY(!rig.wifi()->accessPrompt().isEmpty());
        QCOMPARE(rig.wifi()->accessPrompt().value(QStringLiteral("fingerprint")).toString(), fingerprint);
        QVERIFY(rig.wifi()->problem().isEmpty());
        rig.wifi()->submitAccess(QStringLiteral("sony"), {});
        QVERIFY(!rig.access->submitted(QStringLiteral("192.168.122.1")));

        demand(false, true);
        rig.wifi()->submitAccess(QStringLiteral(" sony "), QStringLiteral("secret"));
        QCOMPARE(rig.access->submitted(QStringLiteral("192.168.122.1"))->fingerprint, fingerprint);
        QCOMPARE(rig.access->submitted(QStringLiteral("192.168.122.1"))->user, QStringLiteral("sony"));
        QTRY_VERIFY(rig.wifi()->accessPrompt().value(QStringLiteral("rejected")).toBool());

        rig.wifi()->cancelAccess();
        QVERIFY(rig.wifi()->accessPrompt().isEmpty());
        demand(true, false);
        rig.wifi()->reconnect();
        QTRY_VERIFY(rig.wifi()->accessPrompt().value(QStringLiteral("changed")).toBool());
        rig.wifi()->forgetAccess();
        QTRY_VERIFY(!rig.access->submitted(QStringLiteral("192.168.122.1")));

        rig.wifiCamera->set([](FakeCamera& c) { c.openError = {}; });
        rig.wifi()->reconnect();
        QTRY_VERIFY(rig.wifi()->connected());
    }

    void liveViewSaysWhyItStoppedUntilItRunsAgain() {
        Rig rig;
        rig.start();
        rig.usbCamera->previewJpeg = jpeg(640, 480);
        rig.usbCamera->onShutter = [](FakeCamera& c) { c.addCardShot(QStringLiteral("DSC00012.JPG"), bytesOf('j')); };
        rig.connectUsb();
        rig.usbCamera->set([](FakeCamera& c) { c.previewJpeg = "broken"; });
        rig.usb()->setLiveView(true);
        QTRY_VERIFY_WITH_TIMEOUT(rig.usb()->liveViewProblem().contains(QStringLiteral("没有送来取景画面")), 10s);
        QVERIFY(!rig.usb()->liveView());
        rig.usb()->pressShutter();
        QTRY_VERIFY(!rig.usb()->latestShot().isEmpty());
        QVERIFY(!rig.usb()->liveViewProblem().isEmpty());
        rig.usbCamera->set([](FakeCamera& c) { c.previewJpeg = jpeg(640, 480); });
        rig.usb()->setLiveView(true);
        QTRY_VERIFY(rig.usb()->liveView());
        QVERIFY(rig.usb()->liveViewProblem().isEmpty());
    }

    void oneIsWrittenInTheSingular() {
        for (const auto& [locale, one, two] : {std::tuple("en_US", "Import 1 File", "Import 2 Files"), std::tuple("de_DE", "1 Datei importieren", "2 Dateien importieren"),
                                               std::tuple("fr_FR", "Importer 1 fichier", "Importer 2 fichiers"), std::tuple("es_ES", "Importar 1 archivo", "Importar 2 archivos")}) {
            QLocale::setDefault(QLocale(QString::fromLatin1(locale)));
            const QString key = QStringLiteral("导入 {0} 个文件");
            QCOMPARE(localizedCount(key, 1), QString::fromUtf8(one));
            QCOMPARE(localizedCount(key, 2), QString::fromUtf8(two));
        }
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QCOMPARE(localizedCount(QStringLiteral("{0} 张失败"), 1), QStringLiteral("1 failed"));
    }

    void onlyVisibleThumbnailsAreRequested() {
        Rig rig;
        rig.start();
        for (int i = 0; i < 50; ++i) {
            const QString name = QStringLiteral("DSC%1.ARW").arg(10000 + i);
            rig.usbCamera->putOnCard(name, bytesOf('a', 1000), 1700000000 - i);
            if (i != 11) rig.usbCamera->thumbnails[name] = jpeg();
        }
        rig.connectUsb();
        CameraPhotoModel* photos = rig.usb()->photos();
        rig.usb()->showRows(10, 13);
        const auto image = [photos](int row) { return photos->data(photos->index(row), CameraPhotoModel::ImageRole).value<QImage>(); };
        QTRY_VERIFY(!image(13).isNull());
        QVERIFY(image(9).isNull() && image(11).isNull() && image(14).isNull());
        // 已有的和确定没有的都不再要。
        rig.usb()->showRows(10, 14);
        QTRY_VERIFY(!image(14).isNull());
        QCOMPARE(rig.usbCamera->get(&FakeCamera::previewed).size(), 5u);

        rig.usb()->openPreview(12);
        QCOMPARE(rig.usb()->previewName(), QStringLiteral("DSC10012.ARW"));
        QVERIFY(rig.usb()->previewLoading() && !rig.usb()->previewImage().isNull());
        QTRY_VERIFY(!rig.usb()->previewLoading());
        rig.usb()->closePreview();
        QVERIFY(rig.usb()->previewName().isEmpty());
    }
};

QTEST_GUILESS_MAIN(CameraWorkspaceTests)
#include "camera_workspace_tests.moc"
