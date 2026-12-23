#include <QtTest/QtTest>

#include "Tether/Sony/SonySshTunnel.h"

#include <QFile>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>

using namespace rawlab;
using namespace std::chrono_literals;

namespace {

const std::atomic<bool> kNever{false};
const QString kHost = QStringLiteral("127.0.0.1");

}  // namespace

// 真实的 ssh 客户端对真实的 sshd。普通用户启动的 sshd 不能核对系统密码，所以只覆盖登录成功之前的部分：
// 取指纹、交密码、被拒和密钥变化。登录之后的转发由 sony_wifi_transport_tests 用假 ssh 覆盖。
class SonySshClientTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir dir_;
    QProcess server_;
    quint16 port_ = 0;

    QString key(const QString& name) { return dir_.filePath(name); }

    void serve(const QString& hostKey) {
        if (server_.state() != QProcess::NotRunning) {
            server_.terminate();
            QVERIFY(server_.waitForFinished());
        }
        QFile config(dir_.filePath(QStringLiteral("sshd_config")));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("ListenAddress 127.0.0.1\nPort " + QByteArray::number(port_) + "\nHostKey " + hostKey.toLocal8Bit() +
                     "\nPidFile none\nUsePAM no\nStrictModes no\nLogLevel VERBOSE\nPasswordAuthentication yes\n");
        config.close();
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
