#include <QtTest/QtTest>

#include "Tether/CameraTetherSession.h"
#include "Tether/Sony/SonyWifiImportTransport.h"
#include "loopback_sony_camera.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTimeZone>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

using namespace rawlab;
using namespace std::chrono_literals;
using Fault = LoopbackSonyCamera::Fault;

namespace {

const std::atomic<bool> kNever{false};
const auto kStay = std::make_shared<const std::atomic<bool>>(false);  // 从不取消的连接
const CameraPort kHere{{}, QStringLiteral("127.0.0.1")};

QByteArray raw(char seed, int size = 700000) {
    QByteArray bytes(size, seed);
    for (int i = 0; i < size; i += 491) bytes[i] = static_cast<char>(i / 491 + seed);
    return bytes.replace(0, 4, QByteArray("II\x2a\x00", 4));
}

QByteArray jpeg(int width = 160, int height = 120) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    image.save(&buffer, "JPEG");
    return bytes;
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void link(const QString& from, const QString& to) { QVERIFY(QFile::link(from, to)); }

struct Rig {
    Rig() {
        options.clientIdFile = dir.filePath(QStringLiteral("client-id"));
        options.port = camera.port();
        options.allowLoopback = true;
        options.timing = {2000ms, 2000ms};
        options.ssh.program = dir.filePath(QStringLiteral("ssh"));
        options.ssh.timeout = 5000ms;
        link(QStringLiteral(RAWLAB_FAKE_SSH), options.ssh.program);
        configure();
    }
    void configure(const QByteArray& extra = {}) {
        QFile config(options.ssh.program + QStringLiteral(".conf"));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("key=" + kKey + "\nuser=sony\npassword=p4ss;$word\ncameraPort=" + QByteArray::number(camera.port()) + "\n" + extra);
    }
    // 相机打开了“访问验证”：直连被拒，只有经过 SSH 才通。
    void requireAccessAuth() {
        options.port = 1;
        configure();
    }
    QByteArray sshLog() const { return readFile(options.ssh.program + QStringLiteral(".log")); }

    void addPhotos(int count) {
        camera.set([count](LoopbackSonyCamera& c) {
            for (int i = 0; i < count; ++i) {
                c.photos.push_back({quint32(1000 + i), 1, "DSC" + QByteArray::number(10000 + i) + ".ARW", raw(char(i), 5000),
                                    1700000000000ULL + quint64(i) * 1000, jpeg()});
            }
        });
    }
    std::unique_ptr<SonyWifiImportTransport> transport() { return std::make_unique<SonyWifiImportTransport>(options, access); }

    inline static const QByteArray kKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
    inline static const QByteArray kOtherKey = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    inline static const QString kFingerprint = QStringLiteral("SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU");

    QTemporaryDir dir;
    LoopbackSonyCamera camera;
    SonyWifiImportTransport::Options options;
    std::shared_ptr<SonyAccessStore> access = std::make_shared<SonyAccessStore>(dir.filePath(QStringLiteral("sony-access.json")));
};

struct Download {
    QByteArray bytes;
    quint64 progress = 0;
    CameraError error;
};
Download fetch(CameraTransport& transport, const CardPhoto& photo, const std::atomic<bool>& abort = kNever) {
    Download result;
    result.error = transport.download(photo, [&](const char* data, size_t size) { result.bytes.append(data, qsizetype(size)); },
                                      [&](quint64 received) { result.progress = received; }, abort);
    return result;
}

}  // namespace

class SonyWifiTransportTests : public QObject {
    Q_OBJECT

private slots:
    void listsPagesPreviewsAndDownloadsOriginals() {
        Rig rig;
        rig.addPhotos(250);
        rig.camera.set([](LoopbackSonyCamera& c) {
            // 大于会话机一次请求的 3 MiB，分几块取回。
            c.photos.push_back({5000, 2, "DSC09999.JPG", jpeg() + raw('j', 7 << 20), 1710000000000ULL, jpeg(640, 480)});
        });
        const auto transport = rig.transport();
        CameraInfo info;
        const CameraError opened = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY2(!opened, qPrintable(opened.detail));
        QCOMPARE(info.model, QStringLiteral("ILCE-7M4"));
        QCOMPARE(info.serial, QStringLiteral("1234567"));
        QVERIFY(!info.canPressShutter && !info.canPreview);

        std::vector<CardPhoto> photos;
        QVERIFY(!transport->listCard(&photos, kNever));
        QCOMPARE(photos.size(), 251u);
        QCOMPARE(photos[0].name, QStringLiteral("DSC10000.ARW"));
        QCOMPARE(photos[249].modifiedEpochSec, 1700000249);
        QVERIFY(photos[0].folder != photos[1].folder);

        QByteArray preview;
        QVERIFY(!transport->cardPreview(photos[250], false, &preview, kNever));
        QCOMPARE(QImage::fromData(preview).size(), QSize(640, 480));

        const Download large = fetch(*transport, photos[250]);
        QVERIFY2(!large.error, qPrintable(large.error.detail));
        QCOMPARE(large.bytes, rig.camera.photos.back().bytes);
        QCOMPARE(large.progress, photos[250].size);
        QCOMPARE(rig.camera.count(LoopbackSonyCamera::kChunk), 3);
        QCOMPARE(fetch(*transport, photos[7]).bytes, raw(char(7), 5000));
        QCOMPARE(transport->pressShutter().code, CameraErrorCode::NotSupported);
    }

    void olderBodiesUseTheirOwnListingAndLeaveCardModeOnClose() {
        Rig rig;
        rig.addPhotos(2);
        rig.camera.set([](LoopbackSonyCamera& c) { c.legacy = true; });
        const auto transport = rig.transport();
        CameraInfo info;
        const CameraError opened = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY2(!opened, qPrintable(opened.detail));
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->listCard(&photos, kNever));
        QCOMPARE(photos.size(), 2u);
        // 老机型只有机身时钟的读数，按本地时间理解。
        QCOMPARE(QDateTime::fromSecsSinceEpoch(photos[0].modifiedEpochSec).toString(Qt::ISODate), QStringLiteral("2024-03-01T10:11:12"));
        QCOMPARE(fetch(*transport, photos[1]).bytes, raw(char(1), 5000));
        const int before = rig.camera.count(LoopbackSonyCamera::kLeaveContents);
        transport->close();
        QTRY_COMPARE(rig.camera.count(LoopbackSonyCamera::kLeaveContents), before + 1);
    }

    void brokenAnswersNeverBecomeOriginals_data() {
        QTest::addColumn<Fault>("fault");
        QTest::addColumn<CameraErrorCode>("code");
        QTest::newRow("header shorter than itself") << Fault::GarbageHeader << CameraErrorCode::CameraFault;
        QTest::newRow("packet far beyond the budget") << Fault::HugeHeader << CameraErrorCode::CameraFault;
        QTest::newRow("data for another request") << Fault::WrongTransaction << CameraErrorCode::CameraFault;
        QTest::newRow("fewer bytes than declared") << Fault::TruncatedData << CameraErrorCode::CameraFault;
        QTest::newRow("chunk smaller than requested") << Fault::ShortChunk << CameraErrorCode::CameraFault;
        QTest::newRow("refused") << Fault::Refuse << CameraErrorCode::CameraFault;
        QTest::newRow("hangs up halfway") << Fault::HangUp << CameraErrorCode::ConnectionLost;
        QTest::newRow("goes silent") << Fault::Stall << CameraErrorCode::ConnectionLost;
    }
    void brokenAnswersNeverBecomeOriginals() {
        QFETCH(Fault, fault);
        QFETCH(CameraErrorCode, code);
        Rig rig;
        rig.options.timing.stall = 400ms;
        rig.addPhotos(3);
        const auto transport = rig.transport();
        CameraInfo info;
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->listCard(&photos, kNever));
        rig.camera.set([fault](LoopbackSonyCamera& c) {
            c.fault = fault;
            c.faultyOperation = LoopbackSonyCamera::kChunk;
            c.faultsLeft = 1;
        });
        const Download broken = fetch(*transport, photos[1]);
        QCOMPARE(broken.error.code, code);
        QVERIFY(broken.bytes.isEmpty());
        // 换一条连接，编号重新核对后继续。
        const Download again = fetch(*transport, photos[1]);
        QVERIFY2(!again.error, qPrintable(again.error.detail));
        QCOMPARE(again.bytes, raw(char(1), 5000));
    }

    void aPreviewInPlaceOfTheOriginalIsRefused() {
        Rig rig;
        rig.camera.set([](LoopbackSonyCamera& c) { c.photos.push_back({1, 1, "DSC00001.ARW", jpeg(), 1700000000000ULL, jpeg()}); });
        const auto transport = rig.transport();
        CameraInfo info;
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(!transport->listCard(&photos, kNever));
        const Download result = fetch(*transport, photos[0]);
        QCOMPARE(result.error.code, CameraErrorCode::TransferIncomplete);
        QVERIFY(result.bytes.isEmpty());
    }

    void aReconnectFindsTheSamePhotoUnderItsNewNumber() {
        Rig rig;
        rig.addPhotos(3);
        const auto transport = rig.transport();
        CameraInfo info;
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(!transport->listCard(&photos, kNever));
        rig.camera.set([](LoopbackSonyCamera& c) {
            std::swap(c.photos[0].content, c.photos[2].content);
            c.photos.erase(c.photos.begin() + 1);
        });
        rig.camera.hangUp();
        std::optional<CapturedPhoto> none;
        QTRY_VERIFY(!transport->nextCapture(10, &none) && rig.camera.connections == 4);
        QCOMPARE(fetch(*transport, photos[0]).bytes, raw(char(0), 5000));
        QCOMPARE(fetch(*transport, photos[2]).bytes, raw(char(2), 5000));
        QCOMPARE(fetch(*transport, photos[1]).error.code, CameraErrorCode::CameraFault);

        // 同一地址换成另一台相机，不能当作原来那台继续。
        rig.camera.set([](LoopbackSonyCamera& c) { c.serial = "999"; });
        rig.camera.hangUp();
        QCOMPARE(fetch(*transport, photos[0]).error.code, CameraErrorCode::ConnectionLost);
    }

    void aCameraThatGivesNoPreviewsIsNotAskedForever() {
        Rig rig;
        rig.addPhotos(6);
        rig.camera.set([](LoopbackSonyCamera& c) { for (auto& photo : c.photos) photo.preview.clear(); });
        const auto transport = rig.transport();
        CameraInfo info;
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        QVERIFY(!transport->listCard(&photos, kNever));
        QByteArray bytes;
        for (const CardPhoto& photo : photos) QVERIFY(transport->cardPreview(photo, false, &bytes, kNever));
        QCOMPARE(rig.camera.count(LoopbackSonyCamera::kPreview), 3);
        QCOMPARE(fetch(*transport, photos[5]).bytes, raw(char(5), 5000));
    }

    void onlyLocalAddressesAreDialled() {
        Rig rig;
        rig.options.allowLoopback = false;
        const auto transport = rig.transport();
        CameraInfo info;
        for (const char* host : {"127.0.0.1", "8.8.8.8", "camera.local", "", "192.168.1.1:80", "-oProxyCommand=x"}) {
            QCOMPARE(transport->open({{}, QString::fromLatin1(host)}, CaptureTarget::MemoryCard, &info, kStay).code, CameraErrorCode::AddressNotAllowed);
        }
        QCOMPARE(rig.camera.connections, 0);
        QVERIFY(rig.sshLog().isEmpty());
    }

    void camerasWithoutCardAccessSaySo() {
        Rig rig;
        rig.camera.set([](LoopbackSonyCamera& c) { c.photoOperations = false; });
        CameraInfo info;
        QCOMPARE(rig.transport()->open(kHere, CaptureTarget::MemoryCard, &info, kStay).code, CameraErrorCode::NotSupported);
        QVERIFY(rig.sshLog().isEmpty());
    }

    void theGatewayIsSuggestedAndWirelessComesFirst() {
        const QByteArray table =
            "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
            "enp3s0\t00000000\t0101A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n"
            "enp3s0\t0001A8C0\t00000000\t0001\t0\t0\t100\t00FFFFFF\t0\t0\t0\n"
            "wlp2s0\t007AA8C0\t00000000\t0001\t0\t0\t600\t00FFFFFF\t0\t0\t0\n"
            "tun0\t00000000\t08080808\t0003\t0\t0\t50\t00000000\t0\t0\t0\n";
        const auto wireless = [](const QString& name) { return name.startsWith(QStringLiteral("wl")); };
        QCOMPARE(sonyCameraHostCandidates(table, wireless), QStringList({QStringLiteral("192.168.122.1"), QStringLiteral("192.168.1.1")}));
        QVERIFY(sonyCameraHostCandidates("garbage\nx y z\n", wireless).isEmpty());
    }

    void accessAuthenticationNeedsAConfirmedFingerprint() {
        Rig rig;
        rig.addPhotos(1);
        rig.requireAccessAuth();
        const auto transport = rig.transport();
        CameraInfo info;
        CameraError error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QCOMPARE(error.access->fingerprint, Rig::kFingerprint);
        QCOMPARE(error.access->keyType, QStringLiteral("ssh-ed25519"));
        QVERIFY(!error.access->changed && !error.access->rejected);
        QVERIFY(!rig.sshLog().contains("\npassword "));

        rig.access->submit(kHere.path, {Rig::kFingerprint, QStringLiteral("sony"), QStringLiteral("wrong")});
        error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QVERIFY(error.access->rejected);
        QCOMPARE(error.access->user, QStringLiteral("sony"));
        QVERIFY(!QFile::exists(rig.dir.filePath(QStringLiteral("sony-access.json"))));

        rig.access->submit(kHere.path, {Rig::kFingerprint, QStringLiteral("sony"), QStringLiteral("p4ss;$word")});
        error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY2(!error, qPrintable(error.detail));
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->listCard(&photos, kNever));
        QCOMPARE(fetch(*transport, photos[0]).bytes, raw(char(0), 5000));
        transport->close();

        // 本次运行内再次连接不必重新输入。
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        transport->close();

        // 密码只出现在终端输入里，不在参数、环境和磁盘上。
        for (const QByteArray& line : rig.sshLog().split('\n')) {
            QVERIFY2(line.startsWith("password ") || !line.contains("p4ss"), line.constData());
            if (line.startsWith("env ")) QVERIFY2(line.startsWith("env LC_ALL=") || line.startsWith("env PATH="), line.constData());
        }
        const QString saved = rig.dir.filePath(QStringLiteral("sony-access.json"));
        QVERIFY(readFile(saved).contains(Rig::kFingerprint.toUtf8()));
        QVERIFY(!readFile(saved).contains("p4ss"));
        QCOMPARE(QFile::permissions(saved) & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());

        // 重启后只剩指纹和用户名：密钥不必再当作新的，但要重新输入密码。
        rig.access = std::make_shared<SonyAccessStore>(saved);
        const auto restarted = rig.transport();
        error = restarted->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QCOMPARE(error.access->user, QStringLiteral("sony"));
        QVERIFY(!error.access->changed);
        rig.access->forget(kHere.path);
        QVERIFY(!readFile(saved).contains("SHA256"));
    }

    void aChangedHostKeyIsRefusedBeforeAnyPassword() {
        Rig rig;
        rig.requireAccessAuth();
        const auto transport = rig.transport();
        CameraInfo info;
        const SonyLogin login{Rig::kFingerprint, QStringLiteral("sony"), QStringLiteral("p4ss;$word")};
        rig.access->submit(kHere.path, login);
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        transport->close();
        QVERIFY(QFile::remove(rig.options.ssh.program + QStringLiteral(".log")));

        // 已经记住的相机换了密钥。
        rig.configure("key=" + Rig::kOtherKey + "\n");
        CameraError error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QVERIFY(error.access->changed);
        QVERIFY(error.access->fingerprint != Rig::kFingerprint);

        // 用户核对的是旧指纹，提交时相机已经换了密钥。
        rig.access->submit(kHere.path, login);
        error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY(error.access && error.access->changed);

        // 核对之后、登录之前换掉。
        rig.configure("loginKey=" + Rig::kOtherKey + "\n");
        error = transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QVERIFY(error.access->changed);
        QVERIFY(!rig.sshLog().contains("\npassword "));
    }

    void aWrongPasswordIsOfferedOnlyOnce() {
        Rig rig;
        rig.requireAccessAuth();
        rig.configure("prompts=2\n");
        rig.access->submit(kHere.path, {Rig::kFingerprint, QStringLiteral("sony"), QStringLiteral("wrong")});
        CameraInfo info;
        const CameraError error = rig.transport()->open(kHere, CaptureTarget::MemoryCard, &info, kStay);
        QVERIFY(error.access && error.access->rejected);
        QCOMPARE(rig.sshLog().count("\npassword "), 1);
    }

    void aMissingSshClientIsNamed() {
        Rig rig;
        rig.options.port = 1;
        rig.options.ssh.program = QStringLiteral("no-such-ssh");
        CameraInfo info;
        QCOMPARE(rig.transport()->open(kHere, CaptureTarget::MemoryCard, &info, kStay).code, CameraErrorCode::SshClientMissing);
    }

    void aSessionImportsOverWifiThroughTheSameStore() {
        Rig rig;
        rig.addPhotos(3);
        rig.options.timing.stall = 5000ms;
        CameraTetherSession session(rig.transport(), {rig.dir.filePath(QStringLiteral("originals")), rig.dir.filePath(QStringLiteral("data"))});
        QVector<CardPhoto> listing;
        QVector<ImportedOriginal> imported;
        QVector<CameraImportSummary> summaries;
        QVector<QSize> thumbnails;
        connect(&session, &CameraTetherSession::cardListed, this, [&](const QVector<CardPhoto>& photos) { listing = photos; });
        connect(&session, &CameraTetherSession::photoImported, this, [&](const ImportedOriginal& original) { imported.push_back(original); });
        connect(&session, &CameraTetherSession::importFinished, this, [&](const CameraImportSummary& summary) { summaries.push_back(summary); });
        connect(&session, &CameraTetherSession::thumbnailReady, this, [&](const CardPhoto&, const QImage& image) { thumbnails.push_back(image.size()); });
        session.connectCamera(kHere);
        QTRY_COMPARE(session.status().phase, CameraPhase::Ready);
        session.listCard();
        QTRY_COMPARE(listing.size(), 3);
        session.setWantedThumbnails(listing);
        QTRY_COMPARE(thumbnails, QVector<QSize>(3, QSize(160, 120)));
        session.importFromCard({listing[0], listing[1]});
        QTRY_COMPARE(summaries.size(), 1);
        QCOMPARE(summaries[0].imported, 2);
        QCOMPARE(readFile(imported[0].path), raw(char(0), 5000));
        QCOMPARE(QFileInfo(imported[0].path).lastModified().toSecsSinceEpoch(), 1700000000);
        session.listCard();
        QTRY_COMPARE(listing[0].imported, true);
        QVERIFY(listing[1].imported && !listing[2].imported);

        // 慢速下载途中取消，立即放弃这一张；随后还能继续导入。
        rig.camera.set([](LoopbackSonyCamera& c) {
            c.photos[2].bytes = raw('z', 4 << 20);
            c.chunkDelayMs = 100;
        });
        session.listCard();
        QTRY_COMPARE(listing[2].size, quint64(4 << 20));
        session.importFromCard({listing[2]});
        QTRY_VERIFY(session.status().importBytes > 200000);
        QElapsedTimer elapsed;
        elapsed.start();
        session.cancelCardOperation();
        QTRY_COMPARE(summaries.size(), 2);
        QVERIFY(elapsed.elapsed() < 1000);
        QCOMPARE(summaries[1].stoppedBy.code, CameraErrorCode::Cancelled);
        QCOMPARE(summaries[1].notStarted, 1);
        QCOMPARE(imported.size(), 2);
        rig.camera.set([](LoopbackSonyCamera& c) { c.chunkDelayMs = 5; });
        session.importFromCard({listing[2]});
        QTRY_COMPARE_WITH_TIMEOUT(summaries.size(), 3, 10000);
        QCOMPARE(summaries[2].imported, 1);
        QCOMPARE(readFile(imported[2].path), raw('z', 4 << 20));

        // 相机关机：接不回来，进入断线状态。
        rig.camera.set([](LoopbackSonyCamera& c) { c.accepting = false; });
        rig.camera.hangUp();
        QTRY_COMPARE_WITH_TIMEOUT(session.status().phase, CameraPhase::Lost, 10000);
    }

    // 上次中断的导入正由另一个 RawLab 收尾时，第二次点“连接”会排在第一次后面，然后被拒绝。
    // 用 -DCMAKE_CXX_FLAGS=-fsanitize=address 构建时，这里还能发现连接用了已经释放的取消标志。
    void aRepeatedConnectLeavesTheConnectionUsable() {
        Rig rig;
        rig.options.timing.stall = 30000ms;
        rig.addPhotos(1);
        const QString data = rig.dir.filePath(QStringLiteral("data"));
        QVERIFY(QDir().mkpath(data));
        const int lock = ::open(QFile::encodeName(data + QStringLiteral("/.lock")).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        QVERIFY(lock >= 0 && ::flock(lock, LOCK_EX) == 0);
        CameraTetherSession session(rig.transport(), {rig.dir.filePath(QStringLiteral("originals")), data});
        QSignalSpy finished(&session, &CameraTetherSession::connectFinished);
        QSignalSpy listed(&session, &CameraTetherSession::cardListed);
        session.connectCamera(kHere);
        session.connectCamera(kHere);
        QTest::qWait(50);
        QCOMPARE(finished.size(), 0);
        ::close(lock);
        QTRY_COMPARE(finished.size(), 2);
        QCOMPARE(session.status().phase, CameraPhase::Ready);
        session.listCard();
        QTRY_COMPARE(listed.size(), 1);
        // 断开时仍能打断正在进行的请求。
        rig.camera.set([](LoopbackSonyCamera& c) {
            c.fault = Fault::Stall;
            c.faultyOperation = LoopbackSonyCamera::kPage;
        });
        session.listCard();
        QTRY_COMPARE(session.status().phase, CameraPhase::Listing);
        session.disconnectCamera();
        QTRY_COMPARE_WITH_TIMEOUT(session.status().phase, CameraPhase::Idle, 1500);
    }

    // 相机接受连接后马上挂断，也没有打开 SSH：要说没连上，不能说“连接已断开”。
    void aCameraThatHangsUpRightAwayWasNeverConnected() {
        Rig rig;
        rig.options.ssh.program = QStringLiteral("/bin/false");
        rig.camera.set([](LoopbackSonyCamera& c) { c.accepting = false; });
        CameraTetherSession session(rig.transport(), {rig.dir.filePath(QStringLiteral("originals")), rig.dir.filePath(QStringLiteral("data"))});
        QSignalSpy failed(&session, &CameraTetherSession::operationFailed);
        session.connectCamera(kHere);
        QTRY_COMPARE(failed.size(), 1);
        QCOMPARE(failed[0][0].value<CameraError>().code, CameraErrorCode::NoCamera);
        QCOMPARE(session.status().phase, CameraPhase::Idle);
    }

    void disconnectingDoesNotWaitForASilentCamera() {
        Rig rig;
        rig.options.timing.stall = 30000ms;
        rig.camera.set([](LoopbackSonyCamera& c) {
            c.fault = Fault::Stall;
            c.faultyOperation = LoopbackSonyCamera::kDeviceInfo;
        });
        CameraTetherSession session(rig.transport(), {rig.dir.filePath(QStringLiteral("originals")), rig.dir.filePath(QStringLiteral("data"))});
        session.connectCamera(kHere);
        QTRY_COMPARE(rig.camera.count(LoopbackSonyCamera::kDeviceInfo), 1);
        QCOMPARE(session.status().phase, CameraPhase::Connecting);
        session.disconnectCamera();
        QTRY_COMPARE_WITH_TIMEOUT(session.status().phase, CameraPhase::Idle, 1000);
    }

    void aCameraEventDoesNotDisturbTheConnection() {
        Rig rig;
        rig.addPhotos(1);
        const auto transport = rig.transport();
        CameraInfo info;
        QVERIFY(!transport->open(kHere, CaptureTarget::MemoryCard, &info, kStay));
        rig.camera.sendEvent(0xc201);
        std::optional<CapturedPhoto> none;
        for (int i = 0; i < 5; ++i) QVERIFY(!transport->nextCapture(20, &none) && !none);
        std::vector<CardPhoto> photos;
        QVERIFY(!transport->listCard(&photos, kNever));
        QCOMPARE(rig.camera.connections, 2);
    }
};

QTEST_GUILESS_MAIN(SonyWifiTransportTests)
#include "sony_wifi_transport_tests.moc"
