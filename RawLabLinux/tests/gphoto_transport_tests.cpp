#include <QtTest/QtTest>

#include "Tether/GphotoUsbTransport.h"
#include "Tether/UsbDeviceHolder.h"
#include "fake_libgphoto2.h"

#include <gphoto2/gphoto2-camera.h>
#include <gphoto2/gphoto2-setting.h>

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <dlfcn.h>
#include <unistd.h>

using namespace rawlab;

namespace {

const std::atomic<bool> kNever{false};
const auto kStay = std::make_shared<const std::atomic<bool>>(false);  // 从不取消的连接
const CameraPort kFakePort{QStringLiteral("Fake Camera"), QStringLiteral("usb:250,251")};

void writeFile(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

#define RESOLVE(library, name) reinterpret_cast<decltype(&::name)>(::dlsym(library, #name))

// ptp2 把内存拍摄放进驱动缓存的那几步。每个进程第一次这样做时，libgphoto2 会自己保存一遍全部设置。
void cacheAShotLikePtp2(void* library) {
    CameraFilesystem* filesystem = nullptr;
    CameraFile* file = nullptr;
    GPContext* context = RESOLVE(library, gp_context_new)();
    QVERIFY(RESOLVE(library, gp_filesystem_new)(&filesystem) >= GP_OK);
    QVERIFY(RESOLVE(library, gp_file_new)(&file) >= GP_OK);
    QVERIFY(RESOLVE(library, gp_file_append)(file, "shot", 4) >= GP_OK);
    QVERIFY(RESOLVE(library, gp_filesystem_append)(filesystem, "/", "capt0000.jpg", context) >= GP_OK);
    QVERIFY(RESOLVE(library, gp_filesystem_set_file_noop)(filesystem, "/", "capt0000.jpg", GP_FILE_TYPE_NORMAL, file, context) >= GP_OK);
    RESOLVE(library, gp_file_unref)(file);
    RESOLVE(library, gp_filesystem_free)(filesystem);
    RESOLVE(library, gp_context_unref)(context);
}

FakeGphoto2& fake() {
    static const auto accessor = reinterpret_cast<FakeGphoto2Accessor>(
        ::dlsym(::dlopen(RAWLAB_FAKE_GPHOTO2, RTLD_NOW | RTLD_LOCAL), "fake_gphoto2"));
    return *accessor();
}

CameraError downloadInto(CameraTransport& transport, const CapturedPhoto& photo, QByteArray* bytes,
                         const std::atomic<bool>& abort = kNever) {
    return transport.download(photo, [bytes](const char* data, size_t size) {
        bytes->append(data, static_cast<qsizetype>(size));
    }, [](quint64) {}, abort);
}

}  // namespace

class GphotoTransportTests : public QObject {
    Q_OBJECT

private slots:
    // libgphoto2 会读写 ~/.gphoto/settings，不碰测试者自己的。
    void initTestCase() { qputenv("HOME", home_.path().toUtf8()); }
    void init() { fake() = FakeGphoto2{}; }

    // 以下三个用例使用系统安装的 libgphoto2.so.6。
    // 连接期间随时可能崩溃，所以我们改的 capturetarget 不能出现在用户的设置文件里。
    void theUsersGphotoSettingsFileIsNeverChanged_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("no settings yet") << QByteArray();
        QTest::newRow("own settings") << QByteArray("gphoto2=port=usb:\nptp2=capturetarget=sdram\n");
    }
    void theUsersGphotoSettingsFileIsNeverChanged() {
        QFETCH(QByteArray, before);
        const QString settings = home_.filePath(QStringLiteral(".gphoto/settings"));
        QFile::remove(settings);
        if (!before.isEmpty()) writeFile(settings, before);
        QTemporaryDir card;
        writeFile(card.filePath(QStringLiteral("DSC00001.JPG")), "jpeg");
        // 与被测代码用的是同一份已加载的库，读到的是它内存里的设置。
        void* const library = ::dlopen("libgphoto2.so.6", RTLD_NOW);
        const auto target = [library] {
            char value[1024] = {};
            RESOLVE(library, gp_setting_get)(const_cast<char*>("ptp2"), const_cast<char*>("capturetarget"), value);
            return QByteArray(value);
        };

        GphotoUsbTransport transport;
        CameraInfo info;
        QVERIFY(!transport.open({QStringLiteral("Directory Browse"), QStringLiteral("disk:") + card.path()}, CaptureTarget::MemoryCard, &info, kStay));
        QCOMPARE(target(), QByteArray("card"));
        QCOMPARE(readFile(settings), before);
        cacheAShotLikePtp2(library);
        QCOMPARE(readFile(settings), before);
        QCOMPARE(QFile::exists(settings), !before.isEmpty());
        transport.close();
        QVERIFY(target() != QByteArray("card"));
        QCOMPARE(readFile(settings), before);
    }

    void theSystemLibraryLoadsWithoutACamera() {
        GphotoUsbTransport transport;
        std::vector<CameraPort> ports;
        const CameraError error = transport.enumerate(&ports);
        QVERIFY2(!error, qPrintable(error.detail));
        for (const CameraPort& port : ports) QVERIFY(port.path.startsWith(QStringLiteral("usb:")));

        CameraInfo info;
        const CameraError missing = transport.open(
            {QStringLiteral("USB PTP Class Camera"), QStringLiteral("usb:250,251")}, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(missing.code, CameraErrorCode::NoCamera);
        std::vector<CardPhoto> photos;
        QCOMPARE(transport.listCard(&photos, kNever).code, CameraErrorCode::WrongState);
    }

    void theSystemLibraryListsAndDownloadsThroughItsDirectoryDriver() {
        QTemporaryDir card;
        const QByteArray raw = QByteArray(200000, 'r') + "end", jpeg(70000, 'j');
        writeFile(card.filePath(QStringLiteral("DCIM/100TEST/DSC00001.ARW")), raw);
        writeFile(card.filePath(QStringLiteral("DCIM/100TEST/DSC00001.JPG")), jpeg);
        writeFile(card.filePath(QStringLiteral("DCIM/100TEST/MOVIE.MP4")), "video");
        writeFile(card.filePath(QStringLiteral("ROOT.JPG")), "a real file in the top folder");
        GphotoUsbTransport transport;
        CameraInfo info;
        const CameraError error = transport.open(
            {QStringLiteral("Directory Browse"), QStringLiteral("disk:") + card.path()}, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY2(!error, qPrintable(error.detail));
        QVERIFY(!info.canPressShutter && !info.canPreview);
        std::vector<CardPhoto> photos;
        QVERIFY(!transport.listCard(&photos, kNever));
        QCOMPARE(photos.size(), 3u);
        const CardPhoto first = *std::find_if(photos.begin(), photos.end(), [](const CardPhoto& photo) {
            return photo.name.endsWith(QStringLiteral("ARW"));
        });
        QCOMPARE(first.folder, QStringLiteral("/DCIM/100TEST"));
        QCOMPARE(first.size, quint64(raw.size()));
        QCOMPARE(first.modifiedEpochSec, QFileInfo(card.filePath(QStringLiteral("DCIM/100TEST/DSC00001.ARW"))).lastModified().toSecsSinceEpoch());
        QByteArray bytes;
        QVERIFY(!downloadInto(transport, first, &bytes));
        QCOMPARE(bytes, raw);
        const std::atomic<bool> cancelled{true};
        QCOMPARE(transport.listCard(&photos, cancelled).code, CameraErrorCode::Cancelled);
        QByteArray partial;
        QCOMPARE(downloadInto(transport, first, &partial, cancelled).code, CameraErrorCode::Cancelled);
    }

    void aMissingOrUnsuitableLibraryIsAReadableState() {
        CameraInfo info;
        std::vector<CameraPort> ports;
        GphotoUsbTransport absent(QByteArrayLiteral("libgphoto2-not-installed.so.6"));
        QCOMPARE(absent.enumerate(&ports).code, CameraErrorCode::LibraryMissing);
        QCOMPARE(absent.open({}, CaptureTarget::MemoryCard, &info, kStay).code, CameraErrorCode::LibraryMissing);
        QCOMPARE(GphotoUsbTransport(QByteArrayLiteral("libm.so.6")).enumerate(&ports).code, CameraErrorCode::LibraryIncompatible);
        for (const char* version : {"2.4.14", "2.6.0", "garbage"}) {
            fake().version = version;
            QCOMPARE(GphotoUsbTransport(RAWLAB_FAKE_GPHOTO2).enumerate(&ports).code, CameraErrorCode::LibraryIncompatible);
        }
        fake().version = "2.5.33.1";
        QVERIFY(!GphotoUsbTransport(RAWLAB_FAKE_GPHOTO2).enumerate(&ports));
        QCOMPARE(ports.size(), 1u);
        QCOMPARE(ports[0].path, QStringLiteral("usb:250,251"));
    }

    void aClaimedDeviceIsReportedAndLeavesNothingOpen() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().initResult = GP_ERROR_IO_USB_CLAIM;
        const CameraError error = transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::DeviceClaimed);
        QVERIFY(error.holder);
        fake().initResult = GP_OK;
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        QCOMPARE(info.model, QStringLiteral("Fake 1"));
        QCOMPARE(info.serial, QStringLiteral("SN42"));
        QCOMPARE(fake().openCameras, 1);
        transport.close();
        QCOMPARE(fake().openCameras, 0);
    }

    void theHolderOfADeviceIsNamed() {
        QCOMPARE(usbDeviceNode(QStringLiteral("usb:001,007")), QStringLiteral("/dev/bus/usb/001/007"));
        QVERIFY(usbDeviceNode(QStringLiteral("disk:/media/card")).isEmpty());

        // 真实的 /proc：另一个进程打开着文件。
        QTemporaryDir dir;
        const QString node = QFileInfo(dir.path()).canonicalFilePath() + QStringLiteral("/node");
        writeFile(node, "x");
        QCOMPARE(findUsbDeviceHolder(node).kind, CameraDeviceHolder::Kind::Unknown);
        QProcess other;
        other.start(QStringLiteral("sh"), {QStringLiteral("-c"), QStringLiteral("exec 9<\"$0\"; echo ready; exec sleep 30"), node});
        QVERIFY(other.waitForReadyRead());
        QTRY_COMPARE(findUsbDeviceHolder(node).processName, QStringLiteral("sleep"));
        QCOMPARE(findUsbDeviceHolder(node).kind, CameraDeviceHolder::Kind::OtherProgram);
        QCOMPARE(findUsbDeviceHolder(node).pid, other.processId());
        other.kill();
        other.waitForFinished();

        const QHash<QString, CameraDeviceHolder::Kind> desktops{
            {QStringLiteral("gvfsd-gphoto2"), CameraDeviceHolder::Kind::Gvfs},
            {QStringLiteral("gvfs-gphoto2-vo"), CameraDeviceHolder::Kind::Gvfs},
            {QStringLiteral("kioslave5"), CameraDeviceHolder::Kind::KioKamera},
            {QStringLiteral("kioworker"), CameraDeviceHolder::Kind::KioKamera}};
        for (auto it = desktops.begin(); it != desktops.end(); ++it) {
            QTemporaryDir proc;
            writeFile(proc.filePath(QStringLiteral("4321/comm")), it.key().toUtf8() + '\n');
            QVERIFY(QDir().mkpath(proc.filePath(QStringLiteral("4321/fd"))));
            QVERIFY(QFile::link(node, proc.filePath(QStringLiteral("4321/fd/12"))));
            const CameraDeviceHolder holder = findUsbDeviceHolder(node, proc.path());
            QCOMPARE(holder.kind, it.value());
            QCOMPARE(holder.pid, 4321);
        }
    }

    void capturesInCameraMemoryAreToldApartFromCardFiles() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().operations = GP_OPERATION_TRIGGER_CAPTURE;
        fake().files = {{"/capt0000.arw", std::string(5000, 'm')}, {"/store_00010001/DCIM/100/DSC1.ARW", std::string(7000, 'c')}};
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(info.canPressShutter);
        QVERIFY(!transport.pressShutter());
        QCOMPARE(fake().triggers, 1);
        fake().events = {{GP_EVENT_FILE_ADDED, "/capt0000.arw"},
                         {GP_EVENT_FOLDER_ADDED, "/store_00010001/DCIM/101"},
                         {GP_EVENT_FILE_ADDED, "/store_00010001/DCIM/100/CLIP.XML"},
                         {GP_EVENT_FILE_ADDED, "/store_00010001/DCIM/100/DSC1.ARW"}};
        std::vector<CapturedPhoto> arrived;
        for (int i = 0; i < 6; ++i) {
            std::optional<CapturedPhoto> photo;
            QVERIFY(!transport.nextCapture(0, &photo));
            if (photo) arrived.push_back(*photo);
        }
        QCOMPARE(arrived.size(), 2u);
        QVERIFY(std::holds_alternative<MemoryCapture>(arrived[0]));
        QVERIFY(std::holds_alternative<CardPhoto>(arrived[1]));
        QCOMPARE(std::get<CardPhoto>(arrived[1]).size, 7000u);
        QByteArray bytes;
        QVERIFY(!downloadInto(transport, arrived[0], &bytes));
        QCOMPARE(bytes, QByteArray(5000, 'm'));
    }

    void olderCanonCapturesInAStoreRootAreMemoryCaptures() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().files = {{"/store_80000001/capt0000.jpg", "memory"},
                        {"/store_00010001/capt0007.jpg", "copied there by the user"},
                        {"/store_00010001/DCIM/100CANON/CAPT0001.JPG", "card"},
                        {"/store_00010001/DCIM/100CANON/capt0002.jpg", "card"}};
        fake().events = {{GP_EVENT_FILE_ADDED, "/store_80000001/capt0000.jpg"},
                         {GP_EVENT_FILE_ADDED, "/store_00010001/DCIM/100CANON/CAPT0001.JPG"},
                         {GP_EVENT_FILE_ADDED, "/store_00010001/DCIM/100CANON/capt0002.jpg"}};
        QVERIFY(!transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        std::optional<CapturedPhoto> photo;
        QVERIFY(!transport.nextCapture(0, &photo) && photo);
        QVERIFY(std::holds_alternative<MemoryCapture>(*photo));
        QVERIFY(!transport.nextCapture(0, &photo) && photo);
        QVERIFY(std::holds_alternative<CardPhoto>(*photo));
        QVERIFY(!transport.nextCapture(0, &photo) && photo);
        QVERIFY(std::holds_alternative<CardPhoto>(*photo));

        // 驱动把那张内存拍摄也列在目录里，读卡时不能再出现；用户自己放在卡根目录的同类名字照常列出。
        std::vector<CardPhoto> photos;
        QVERIFY(!transport.listCard(&photos, kNever));
        QStringList names;
        for (const CardPhoto& card : photos) names += card.folder + QLatin1Char('/') + card.name;
        names.sort();
        QCOMPARE(names, (QStringList{QStringLiteral("/store_00010001/DCIM/100CANON/CAPT0001.JPG"),
                                     QStringLiteral("/store_00010001/DCIM/100CANON/capt0002.jpg"),
                                     QStringLiteral("/store_00010001/capt0007.jpg")}));
    }

    void theCardListingLeavesOutShotsHeldInCameraMemory() {
        CameraInfo info;
        std::vector<CardPhoto> photos;
        fake().files = {{"/capt0000.arw", "memory"}, {"/store_00010001/DCIM/100/DSC1.ARW", "card"}};
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        QVERIFY(!transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        QVERIFY(!transport.listCard(&photos, kNever));
        QCOMPARE(photos.size(), 1u);
        QCOMPARE(photos[0].name, QStringLiteral("DSC1.ARW"));

        // 不走 PTP 的老相机，根目录里是真正的文件。
        fake().driver = "sierra";
        QVERIFY(!transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        QVERIFY(!transport.listCard(&photos, kNever));
        QCOMPARE(photos.size(), 2u);
    }

    // RAW+JPEG 的两张之间夹着属性变化和“拍摄完成”事件。会话断开前靠 nextCapture 返回空来判断已经取完。
    void otherEventsDoNotHideThePhotoBehindThem() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        QVERIFY(!transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        fake().events = {{GP_EVENT_FILE_ADDED, "/capt0000.arw"}, {GP_EVENT_UNKNOWN, ""},
                         {GP_EVENT_CAPTURE_COMPLETE, ""}, {GP_EVENT_FILE_ADDED, "/capt0000.jpg"}};
        std::optional<CapturedPhoto> photo;
        QVERIFY(!transport.nextCapture(0, &photo) && photo);
        QVERIFY(!transport.nextCapture(0, &photo) && photo);
        QCOMPARE(std::get<MemoryCapture>(*photo).name, QStringLiteral("capt0000.jpg"));
        QVERIFY(!transport.nextCapture(0, &photo) && !photo);

        // 相机不停上报时也要按时交还线程。
        fake().events.assign(10000, {GP_EVENT_UNKNOWN, ""});
        QVERIFY(!transport.nextCapture(0, &photo) && !photo);
        QVERIFY(fake().events.size() > 9000);
    }

    void camerasWithoutATriggerUseTheBlockingCapture() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().operations = GP_OPERATION_CAPTURE_IMAGE;
        fake().capturePath = "/store_00010001/DCIM/100/IMG_1.JPG";
        fake().files = {{fake().capturePath, "jpeg"}};
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(!transport.pressShutter());
        std::optional<CapturedPhoto> photo;
        QVERIFY(!transport.nextCapture(0, &photo));
        QVERIFY(photo);
        QCOMPARE(std::get<CardPhoto>(*photo).name, QStringLiteral("IMG_1.JPG"));
        QVERIFY(!transport.nextCapture(0, &photo));
        QVERIFY(!photo);
    }

    void theCaptureTargetIsAppliedAndTheUsersSettingRestored() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        QCOMPARE(fake().settings["ptp2/capturetarget"], std::string("card"));
        transport.close();
        QCOMPARE(fake().settings["ptp2/capturetarget"], std::string("sdram"));

        fake().settings["ptp2/capturetarget"] = "card";
        QVERIFY(!transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        QCOMPARE(fake().settings["ptp2/capturetarget"], std::string("sdram"));
        transport.close();
        QCOMPARE(fake().settings["ptp2/capturetarget"], std::string("card"));

        fake().initResult = GP_ERROR_IO_USB_CLAIM;
        QVERIFY(transport.open(kFakePort, CaptureTarget::CameraMemory, &info, kStay));
        QCOMPARE(fake().settings["ptp2/capturetarget"], std::string("card"));
    }

    void aBrokenTransferIsAConnectionLoss() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().files = {{"/store_1/DSC1.ARW", std::string(50000, 'x')}};
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        const CardPhoto photo{QStringLiteral("/store_1"), QStringLiteral("DSC1.ARW"), 50000, 0};
        QByteArray bytes;
        fake().failDownloadAfter = 20000;
        QCOMPARE(downloadInto(transport, photo, &bytes).code, CameraErrorCode::ConnectionLost);
        QCOMPARE(bytes.size(), 20000);
        fake().failDownloadAfter = -1;

        const std::atomic<bool> abort{true};
        bytes.clear();
        QCOMPARE(downloadInto(transport, photo, &bytes, abort).code, CameraErrorCode::Cancelled);
        QVERIFY(fake().cancelSeen);
        QVERIFY(bytes.size() < 50000);
        // 取消标记只对那一次下载有效。
        bytes.clear();
        QVERIFY(!downloadInto(transport, photo, &bytes));
        QCOMPARE(bytes.size(), 50000);
        char buffer[16];
        QCOMPARE(transport.readCard(photo, 0, buffer, sizeof(buffer)).code, CameraErrorCode::NotSupported);
    }

    void onlyJpegsAreShownWholeInThePreview() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().files = {{"/store_1/DSC1.ARW", "raw"}, {"/store_1/DSC1.JPG", "jpeg"}};
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        const auto preview = [&transport](const QString& name, bool large) {
            QByteArray bytes;
            const CameraError error = transport.cardPreview({QStringLiteral("/store_1"), name, 4, 0}, large, &bytes, kNever);
            return error ? QByteArray("failed") : bytes;
        };
        QCOMPARE(preview(QStringLiteral("DSC1.ARW"), false), QByteArray("thumb:raw"));
        QCOMPARE(preview(QStringLiteral("DSC1.ARW"), true), QByteArray("thumb:raw"));
        QCOMPARE(preview(QStringLiteral("DSC1.JPG"), false), QByteArray("thumb:jpeg"));
        QCOMPARE(preview(QStringLiteral("DSC1.JPG"), true), QByteArray("jpeg"));
        QCOMPARE(preview(QStringLiteral("GONE.JPG"), true), QByteArray("failed"));
    }

    void stoppingLiveViewReleasesTheViewfinder() {
        GphotoUsbTransport transport(RAWLAB_FAKE_GPHOTO2);
        CameraInfo info;
        fake().operations = GP_OPERATION_CAPTURE_PREVIEW;
        fake().preview = "frame";
        QVERIFY(!transport.open(kFakePort, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(info.canPreview);
        QByteArray frame;
        QVERIFY(!transport.previewFrame(&frame));
        QCOMPARE(frame, QByteArray("frame"));
        transport.stopPreview();
        QCOMPARE(fake().viewfinder, 0);
    }

private:
    QTemporaryDir home_;
};

QTEST_GUILESS_MAIN(GphotoTransportTests)
#include "gphoto_transport_tests.moc"
