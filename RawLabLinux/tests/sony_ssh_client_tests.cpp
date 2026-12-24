#include <QtTest/QtTest>

#include "Tether/Sony/SonyWifiImportTransport.h"
#include "loopback_sony_camera.h"

#include <QFile>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QUuid>

#include <crypt.h>
#include <pwd.h>
#include <unistd.h>

using namespace rawlab;
using namespace std::chrono_literals;

namespace {

const std::atomic<bool> kNever{false};
const QString kHost = QStringLiteral("127.0.0.1");

}  // namespace

// 真实的 ssh 客户端对真实的 sshd：取指纹、交密码、登录后的转发、被拒和密钥变化。
// sshd 以当前用户运行，只能让这个用户登录，它的密码由 fake_shadow 提供。
class SonySshClientTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;
    QProcess server_;
    quint16 port_ = 0;
    const QString password_ = QUuid::createUuid().toString(QUuid::WithoutBraces);

    QString key(const QString& name) { return dir_.filePath(name); }

    void serve(const QString& hostKey) {
        if (server_.state() != QProcess::NotRunning) {
            server_.terminate();
            QVERIFY(server_.waitForFinished());
        }
        QFile config(dir_.filePath(QStringLiteral("sshd_config")));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("ListenAddress 127.0.0.1\nPort " + QByteArray::number(port_) + "\nHostKey " + hostKey.toLocal8Bit() +
                     "\nPidFile none\nUsePAM no\nStrictModes no\nLogLevel VERBOSE\nPasswordAuthentication yes\n"
                     // 登录后除了转发什么也做不了：测试期间它对本机所有用户都是开着的。
                     "ForceCommand /bin/false\nPermitTTY no\nAllowTcpForwarding local\nAllowAgentForwarding no\nX11Forwarding no\n");
        config.close();
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("LD_PRELOAD"), QStringLiteral(RAWLAB_FAKE_SHADOW));
        environment.insert(QStringLiteral("RAWLAB_TEST_SHADOW"), QString::fromLatin1(::crypt(password_.toUtf8().constData(), "$6$rawlab")));
        server_.setProcessEnvironment(environment);
        server_.setProcessChannelMode(QProcess::MergedChannels);
        server_.start(QStringLiteral(RAWLAB_SSHD), {QStringLiteral("-D"), QStringLiteral("-e"), QStringLiteral("-f"), config.fileName()});
        QVERIFY(server_.waitForStarted());
        QByteArray log;
        QTRY_VERIFY2((log += server_.readAll()).contains("listening"), log.constData());
    }
    QString fingerprint(const QString& hostKey) {
        QProcess keygen;
        keygen.start(QStringLiteral("ssh-keygen"), {QStringLiteral("-l"), QStringLiteral("-f"), hostKey + QStringLiteral(".pub")});
        keygen.waitForFinished();
        return QString::fromLocal8Bit(keygen.readAllStandardOutput()).section(QLatin1Char(' '), 1, 1);
    }

private slots:
    void initTestCase() {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        port_ = probe.serverPort();
        for (const auto& [name, type] : {std::pair("first", "ed25519"), std::pair("second", "ecdsa")}) {
            QCOMPARE(QProcess::execute(QStringLiteral("ssh-keygen"), {QStringLiteral("-q"), QStringLiteral("-N"), QString(), QStringLiteral("-t"),
                                                                      QString::fromLatin1(type), QStringLiteral("-f"), key(QString::fromLatin1(name))}), 0);
        }
    }
    void cleanupTestCase() {
        server_.terminate();
        server_.waitForFinished();
    }

    void theFingerprintIsTheOneSshKeygenShows() {
        serve(key(QStringLiteral("first")));
        SonySshTunnel tunnel({QStringLiteral("ssh"), port_, 15740, 10000ms});
        SonyHostKey found;
        const CameraError error = tunnel.probe(kHost, &found, kNever);
        QVERIFY2(!error, qPrintable(error.detail));
        QCOMPARE(found.fingerprint, fingerprint(key(QStringLiteral("first"))));
        QCOMPARE(found.type, QStringLiteral("ssh-ed25519"));
    }

    // 相机打开“访问验证”后的完整过程：先只给指纹，确认后登录，再从转发的套接字里列出并取回原件。
    void aConfirmedLoginImportsThroughTheTunnel() {
        serve(key(QStringLiteral("first")));
        LoopbackSonyCamera camera;
        const QByteArray original = QByteArray("II\x2a\x00", 4) + QByteArray(300000, 'r');
        camera.photos.push_back({1, 1, "DSC00001.ARW", original, 1700000000000ULL, {}});
        SonyWifiImportTransport::Options options;
        options.clientIdFile = dir_.filePath(QStringLiteral("client-id"));
        options.port = 1;  // 直连不通，只能经过 SSH
        options.allowLoopback = true;
        options.ssh = {QStringLiteral("ssh"), port_, camera.port(), 10000ms};
        const auto access = std::make_shared<SonyAccessStore>(dir_.filePath(QStringLiteral("sony-access.json")));
        SonyWifiImportTransport transport(options, access);
        const auto stay = std::make_shared<const std::atomic<bool>>(false);
        CameraInfo info;
        CameraError error = transport.open({{}, kHost}, CaptureTarget::MemoryCard, &info, stay);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QCOMPARE(error.access->fingerprint, fingerprint(key(QStringLiteral("first"))));

        access->submit(kHost, {error.access->fingerprint, QString::fromLocal8Bit(::getpwuid(::getuid())->pw_name), password_});
        error = transport.open({{}, kHost}, CaptureTarget::MemoryCard, &info, stay);
        const QByteArray log = server_.readAll();
        QVERIFY2(!error, (error.detail.toUtf8() + '\n' + log).constData());
        QCOMPARE(info.model, QStringLiteral("ILCE-7M4"));
        std::vector<CardPhoto> photos;
        QVERIFY(!transport.listCard(&photos, kNever));
        QCOMPARE(photos.size(), 1u);
        QByteArray received;
        QVERIFY(!transport.download(photos[0], [&received](const char* data, size_t size) { received.append(data, qsizetype(size)); }, [](quint64) {}, kNever));
        QCOMPARE(received, original);
        transport.close();
        QVERIFY(!QByteArray(log + server_.readAll()).contains(password_.toUtf8()));
        QFile saved(dir_.filePath(QStringLiteral("sony-access.json")));
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QVERIFY(!saved.readAll().contains(password_.toUtf8()));
    }

    void aRejectedPasswordIsReported() {
        serve(key(QStringLiteral("first")));
        SonySshTunnel tunnel({QStringLiteral("ssh"), port_, 15740, 10000ms});
        SonyHostKey found;
        QVERIFY(!tunnel.probe(kHost, &found, kNever));
        const CameraError error = tunnel.open(kHost, {found.fingerprint, QStringLiteral("sony"), QStringLiteral("wrong")}, kNever);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QVERIFY(error.access->rejected);
        QByteArray log;
        QTRY_VERIFY2((log += server_.readAll()).contains("Failed password"), log.constData());
        QVERIFY(!tunnel.alive());
    }

    void aKeyThatChangesAfterTheCheckNeverSeesThePassword() {
        serve(key(QStringLiteral("first")));
        SonySshTunnel tunnel({QStringLiteral("ssh"), port_, 15740, 10000ms});
        SonyHostKey found;
        QVERIFY(!tunnel.probe(kHost, &found, kNever));
        serve(key(QStringLiteral("second")));
        const CameraError error = tunnel.open(kHost, {found.fingerprint, QStringLiteral("sony"), QStringLiteral("secret")}, kNever);
        QCOMPARE(error.code, CameraErrorCode::AccessAuthRequired);
        QVERIFY(error.access->changed);
        server_.terminate();
        QVERIFY(server_.waitForFinished());
        QVERIFY(!server_.readAll().contains("password"));
    }

    void aHostWithoutSshIsNotACamera() {
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const quint16 port = closed.serverPort();
        closed.close();
        SonySshTunnel tunnel({QStringLiteral("ssh"), port, 15740, 10000ms});
        SonyHostKey found;
        QCOMPARE(tunnel.probe(kHost, &found, kNever).code, CameraErrorCode::NoCamera);
    }
};

QTEST_GUILESS_MAIN(SonySshClientTests)
#include "sony_ssh_client_tests.moc"
