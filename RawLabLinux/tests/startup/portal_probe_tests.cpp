#include "App/PortalProbe.h"

#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

namespace {

// 占用 portal 的名字；silent 时收下调用但永远不回答，就像卡住的服务。
class FakePortal final : public QDBusVirtualObject {
public:
    bool silent = false;
    QString asked;

    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        asked = message.path() + QLatin1Char(' ') + message.interface() + QLatin1Char('.') + message.member() +
                QLatin1Char(' ') + message.arguments().value(0).toStringList().join(QLatin1Char(','));
        if (!silent) connection.send(message.createReply(QVariant(QVariantMap())));
        return true;
    }
};

}  // namespace

// 在专用的总线上运行，不会碰到桌面上真正的 portal。
class PortalProbeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        const QString daemon = QStandardPaths::findExecutable(QStringLiteral("dbus-daemon"));
        if (daemon.isEmpty()) QSKIP("dbus-daemon not found (Debian/Ubuntu package dbus-daemon): the portal probe is NOT tested");
        // 不带任何可启动服务的目录，装了 portal 的机器上也不会被拉起来。
        QFile config(dir_.filePath(QStringLiteral("bus.conf")));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write("<busconfig><type>session</type><listen>unix:dir=" + dir_.path().toUtf8() + "</listen>"
                     "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/>"
                     "<allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>");
        config.close();
        bus_.start(daemon, {QStringLiteral("--config-file=") + config.fileName(), QStringLiteral("--nofork"), QStringLiteral("--print-address")});
        QVERIFY2(bus_.waitForReadyRead(5000), bus_.readAllStandardError().constData());
        qputenv("DBUS_SESSION_BUS_ADDRESS", bus_.readLine().trimmed());

        portal_.moveToThread(&thread_);
        thread_.start();
        QVERIFY2(service().isConnected(), qPrintable(service().lastError().message()));
        QVERIFY(service().registerVirtualObject(QStringLiteral("/org/freedesktop/portal/desktop"), &portal_));
    }

    void cleanupTestCase() {
        thread_.quit();
        thread_.wait();
        bus_.terminate();
        bus_.waitForFinished(5000);
    }

    void withoutAServiceItReturnsAtOnce() {
        QElapsedTimer clock;
        clock.start();
        QVERIFY(rawlab::portalAnswersInTime(5000));
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
    }

    void aSilentServiceIsGivenUpAfterTheTimeout() {
        QVERIFY(service().registerService(kService));
        portal_.silent = true;
        QElapsedTimer clock;
        clock.start();
        QVERIFY(!rawlab::portalAnswersInTime(500));
        QVERIFY2(clock.elapsed() >= 400 && clock.elapsed() < 3000, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(service().unregisterService(kService));
    }

    void anAnsweringServiceIsUsed() {
        QVERIFY(service().registerService(kService));
        portal_.silent = false;
        portal_.asked.clear();
        QVERIFY(rawlab::portalAnswersInTime(5000));
        QCOMPARE(portal_.asked, QStringLiteral("/org/freedesktop/portal/desktop org.freedesktop.portal.Settings.ReadAll "
                                               "org.freedesktop.appearance"));
        QVERIFY(service().unregisterService(kService));
    }

private:
    static QDBusConnection service() {
        return QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fake-portal"));
    }

    const QString kService = QStringLiteral("org.freedesktop.portal.Desktop");
    QTemporaryDir dir_;
    QProcess bus_;
    QThread thread_;
    FakePortal portal_;
};

QTEST_GUILESS_MAIN(PortalProbeTests)
#include "portal_probe_tests.moc"
