#include "../ai_test_support.h"

#include "Bridge/Updates/UpdateController.h"

#include <QDesktopServices>
#include <QElapsedTimer>
#include <QLocale>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <optional>

using namespace ai_test;
using namespace rawlab;
using Status = UpdateController::Status;

namespace {

constexpr qint64 kNow = 1'800'000'000;
constexpr qint64 kDay = 86400;

QString package(const QString& version) { return QStringLiteral("RawLab-Linux-%1-x86_64.AppImage").arg(version); }

QByteArray release(const QString& tag, const QStringList& assets, bool draft = false, bool prerelease = false) {
    QJsonArray files;
    for (const QString& name : assets) files.append(QJsonObject{{QStringLiteral("name"), name}});
    return QJsonDocument(QJsonObject{
        {QStringLiteral("tag_name"), tag}, {QStringLiteral("draft"), draft},
        {QStringLiteral("prerelease"), prerelease}, {QStringLiteral("assets"), files},
    }).toJson();
}

void collectTexts(QQuickItem* item, QList<QQuickItem*>& out) {
    if (!item->isVisible()) return;
    if (item->property("contentWidth").isValid() && !item->property("text").toString().isEmpty()) out.append(item);
    for (QQuickItem* child : item->childItems()) collectTexts(child, out);
}

const QByteArray kNewer = release(QStringLiteral("v0.5.0"), {package(QStringLiteral("0.5.0"))});

}  // namespace

// 所有请求都发往本机的假服务器。设置 RAWLAB_UPDATE_SCREENSHOT_DIR 时顺带保存界面截图供人工查看。
class UpdateTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qputenv("no_proxy", "127.0.0.1"); }

    void init() {
        data_.emplace();
        QVERIFY(data_->isValid());
        qputenv("RAWLAB_DATA_DIR", data_->path().toUtf8());
        now_ = kNow;
    }

    void cleanup() {
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
        qunsetenv("RAWLAB_DATA_DIR");
        QLocale::setDefault(QLocale(QLocale::Chinese, QLocale::China));
    }

    // 前三个用例与 Android 的 UpdateReleaseTest.kt 对应。
    void comparesVersionsNumericallyAndNeverDowngrades() {
        QCOMPARE(select("v0.10.0"), QStringLiteral("0.10.0"));
        QCOMPARE(select("0.5"), QStringLiteral("0.5.0"));
        QCOMPARE(select("v0.4"), QString());
        QCOMPARE(select("v0.4.0"), QString());
        QCOMPARE(select("v0.3.9"), QString());
        QCOMPARE(select("v0.4.1"), QStringLiteral("0.4.1"));
    }

    void ignoresInvalidTagsAndUnpublishedOrOtherPlatformReleases() {
        for (const char* tag : {"assets-v1", "v0.5.0-beta", "v0.5.0/evil", "v0.5.0\n", "bad", "0.-1.0", "", "vv0.5.0",
                                "0.5.0.1", "v99999999999999999999.0.0"}) {
            QCOMPARE(select(tag), QString());
        }
        const QStringList linux{package(QStringLiteral("0.5.0"))};
        QCOMPARE(selectRelease(QStringLiteral("v0.5.0"), false, false, linux, QStringLiteral("unknown")), QString());
        QCOMPARE(selectRelease(QStringLiteral("v0.5.0"), true, false, linux, kCurrent), QString());
        QCOMPARE(selectRelease(QStringLiteral("v0.5.0"), false, true, linux, kCurrent), QString());
        QCOMPARE(selectRelease(QStringLiteral("v0.5.0"), false, false, linux, kCurrent), QStringLiteral("0.5.0"));
        for (const char* other : {"RawLab-Mac-arm64.zip", "RawLab-Android-0.5.0.apk", "RawLab-0.5.0-x86_64.AppImage",
                                  "RawLab-Linux-0.4.9-x86_64.AppImage", "RawLab-Linux-0.5.0-x86_64.AppImage.sha256"}) {
            QCOMPARE(selectRelease(QStringLiteral("v0.5.0"), false, false, {QString::fromLatin1(other)}, kCurrent), QString());
        }
    }

    void manualChecksBypassOptOutAndDailyInterval() {
        QVERIFY(shouldCheckForUpdate(true, false, 100, 101));
        QVERIFY(!shouldCheckForUpdate(false, false, 0, 100000));
        QVERIFY(!shouldCheckForUpdate(false, true, 100, 101));
        QVERIFY(!shouldCheckForUpdate(false, true, 100, 100 + kDay - 1));
        QVERIFY(shouldCheckForUpdate(false, true, 100, 100 + kDay));
        QVERIFY(shouldCheckForUpdate(false, true, 200, 100));
    }

    void answers_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<int>("httpStatus");
        QTest::addColumn<int>("stallAfter");
        QTest::addColumn<int>("expected");
        const auto row = [](const char* name, const QByteArray& body, Status expected, int status = 200, int stall = -1) {
            QTest::newRow(name) << body << status << stall << static_cast<int>(expected);
        };
        row("available", kNewer, Status::Available);
        row("current", release(QStringLiteral("v0.4.0"), {package(QStringLiteral("0.4.0"))}), Status::Current);
        row("no-linux-package", release(QStringLiteral("v0.5.0"), {QStringLiteral("RawLab-Mac-arm64.zip")}), Status::Current);
        row("http-403", kNewer, Status::Failed, 403);
        row("http-204", {}, Status::Failed, 204);
        row("bad-json", "{\"tag_name\": \"v0.5.0\"", Status::Failed);
        row("other-json", "[1, 2]", Status::Failed);
        row("missing-field", "{\"tag_name\": \"v0.5.0\", \"assets\": []}", Status::Failed);
        row("oversize", kNewer + QByteArray(1024 * 1024, ' '), Status::Failed);
        row("stalled", kNewer, Status::Failed, 200, 10);
    }
    void answers() {
        QFETCH(QByteArray, body);
        QFETCH(int, httpStatus);
        QFETCH(int, stallAfter);
        QFETCH(int, expected);
        for (const char* known : {"", "0.4.5"}) {
            writeState({{QStringLiteral("availableVersion"), QString::fromLatin1(known)}, {QStringLiteral("other"), 7}});
            LoopbackServer server({httpStatus, body, {}, true, stallAfter});
            UpdateController updates(services(server, stallAfter < 0 ? 5000 : 300));
            QCOMPARE(updates.status(), *known ? Status::Available : Status::Unchecked);
            updates.check(false);
            QCOMPARE(updates.status(), Status::Checking);
            QTRY_VERIFY(updates.status() != Status::Checking);
            QCOMPARE(updates.status(), static_cast<Status>(expected));
            QCOMPARE(server.requests(), 1);
            // 失败时保留以前找到的版本，查到“没有新版本”时才清掉它。
            const QString version = expected == static_cast<int>(Status::Failed) ? QString::fromLatin1(known)
                                    : expected == static_cast<int>(Status::Available) ? QStringLiteral("0.5.0") : QString();
            QCOMPARE(updates.availableVersion(), version);
            QCOMPARE(updates.releaseUrl(), version.isEmpty()
                ? QUrl() : QUrl(QStringLiteral("https://github.com/dancancer/RawLab/releases/tag/v") + version));
            const QJsonObject state = readState();
            QCOMPARE(state.value(QStringLiteral("availableVersion")).toString(), version);
            QCOMPARE(state.value(QStringLiteral("lastAttempt")).toInteger(), kNow);
            QCOMPARE(state.value(QStringLiteral("other")).toInt(), 7);
        }
    }

    void theRequestCarriesNothingAboutTheUser() {
        LoopbackServer server({200, kNewer});
        UpdateController updates(services(server));
        updates.check(true);
        QTRY_COMPARE(updates.status(), Status::Available);
        QStringList names;
        const QList<QByteArray> lines = server.lastRequest().trimmed().split('\n');
        QCOMPARE(lines.first().trimmed(), QByteArray("GET /test-models.tar.gz HTTP/1.1"));
        for (const QByteArray& line : lines.mid(1)) names.append(QString::fromLatin1(line.left(line.indexOf(':'))).toLower());
        names.sort();
        QCOMPARE(names, QStringList({QStringLiteral("accept"), QStringLiteral("accept-encoding"), QStringLiteral("accept-language"),
                                     QStringLiteral("connection"), QStringLiteral("host"), QStringLiteral("user-agent")}));
        QVERIFY(server.lastRequest().contains("\r\nUser-Agent: RawLab-Update-Check\r\n"));
    }

    void optOutAndDailyLimitSurviveARestart() {
        LoopbackServer server({200, kNewer});
        const auto start = [&](int expectedRequests) {
            UpdateController updates(services(server));
            updates.check(false);
            QTRY_VERIFY(updates.status() != Status::Checking);
            QCOMPARE(server.requests(), expectedRequests);
        };
        start(1);
        now_ += kDay - 1;
        start(1);
        now_ += 1;
        start(2);
        now_ += kDay;
        {
            UpdateController updates(services(server));
            QVERIFY(updates.automatic());
            updates.setAutomatic(false);
            QCOMPARE(updates.availableVersion(), QStringLiteral("0.5.0"));
        }
        start(2);
        UpdateController updates(services(server));
        QVERIFY(!updates.automatic());
        updates.check(true);
        QTRY_COMPARE(updates.status(), Status::Available);
        QCOMPARE(server.requests(), 3);
        QVERIFY(!readState().value(QStringLiteral("automatic")).toBool(true));
    }

    void aFailedCheckAlsoWaitsADay() {
        LoopbackServer server({403});
        for (int i = 0; i < 2; ++i) {
            UpdateController updates(services(server));
            updates.check(false);
            QTRY_VERIFY(updates.status() != Status::Checking);
        }
        QCOMPARE(server.requests(), 1);
    }

    void anotherWindowsOptOutIsNotOverwritten() {
        LoopbackServer server({200, kNewer});
        UpdateController first(services(server));
        UpdateController second(services(server));
        second.setAutomatic(false);
        first.check(true);
        QTRY_COMPARE(first.status(), Status::Available);
        QVERIFY(!readState().value(QStringLiteral("automatic")).toBool(true));
    }

    void twoChecksAtOnceSendOneRequest() {
        LoopbackServer server({200, kNewer});
        UpdateController updates(services(server));
        updates.check(true);
        updates.check(true);
        updates.check(false);
        QTRY_COMPARE(updates.status(), Status::Available);
        QTest::qWait(100);
        QCOMPARE(server.requests(), 1);
    }

    void theNoticeIsGoneAfterUpgradingAndBadStateIsIgnored() {
        for (const char* stored : {"0.4.0", "0.3.0", "0.5.0-beta", "../../evil", ""}) {
            writeState({{QStringLiteral("availableVersion"), QString::fromLatin1(stored)}});
            const UpdateController updates(services());
            QCOMPARE(updates.status(), Status::Unchecked);
            QCOMPARE(updates.releaseUrl(), QUrl());
        }
        QVERIFY(writeFile(statePath(), "not json"));
        const UpdateController updates(services());
        QVERIFY(updates.automatic());
        QCOMPARE(updates.status(), Status::Unchecked);
    }

    void closingDuringACheckDoesNotWaitForTheAnswer() {
        LoopbackServer server({200, kNewer, {}, true, 10});
        auto updates = std::make_unique<UpdateController>(services(server, 60000));
        updates->check(true);
        QTRY_COMPARE(server.requests(), 1);
        QElapsedTimer clock;
        clock.start();
        updates.reset();
        QVERIFY2(clock.elapsed() < 2000, qPrintable(QString::number(clock.elapsed())));
    }

    // 运行真正的程序。https_proxy 指向本机，请求只会到假代理为止；从它收到的 CONNECT 能看出要连哪里。
    void theAppChecksAtStartButNotInSmokeMode() {
        LoopbackServer proxy({403});
        const auto run = [&](const QStringList& arguments, const std::function<bool()>& done) {
            QProcess app;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.remove(QStringLiteral("no_proxy"));
            const QString address = QString(proxy.url()).remove(QStringLiteral("/test-models.tar.gz"));
            env.insert(QStringLiteral("https_proxy"), address);
            env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
            app.setProcessEnvironment(env);
            app.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            app.start(QStringLiteral(RAWLAB_APP), arguments);
            const bool reached = QTest::qWaitFor([&] { return done() || app.state() == QProcess::NotRunning; }, 30000) && done();
            app.terminate();
            QVERIFY(app.state() == QProcess::NotRunning || app.waitForFinished(10000));
            QVERIFY(reached);
        };
        const QString shot = data_->filePath(QStringLiteral("smoke.png"));
        run({QStringLiteral("--smoke"), shot}, [&] { return QFile::exists(shot); });
        if (QTest::currentTestFailed()) return;
        QCOMPARE(proxy.requests(), 0);
        QVERIFY(!QFile::exists(statePath()));

        run({}, [&] { return proxy.requests() > 0; });
        if (QTest::currentTestFailed()) return;
        QVERIFY2(proxy.lastRequest().startsWith("CONNECT api.github.com:443 "), proxy.lastRequest().constData());
        QVERIFY(readState().value(QStringLiteral("lastAttempt")).toInteger() > 0);
    }

    void quittingDoesNotWaitForASlowNameLookup() {
        QProcess app;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (const char* name : {"https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY"}) env.remove(QString::fromLatin1(name));
        env.insert(QStringLiteral("LD_PRELOAD"), QStringLiteral(RAWLAB_SLOW_DNS));
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        app.setProcessEnvironment(env);
        app.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        app.start(QStringLiteral(RAWLAB_APP), QStringList());
        const bool ended = app.waitForFinished(15000);
        if (!ended) {
            app.kill();
            app.waitForFinished();
        }
        QVERIFY(ended);
        QCOMPARE(app.exitStatus(), QProcess::NormalExit);
        QCOMPARE(app.exitCode(), 0);
        QVERIFY(readState().value(QStringLiteral("lastAttempt")).toInteger() > 0);  // 确实走到了联网这一步
    }

    void noticeAndAboutWindow_data() {
        QTest::addColumn<QString>("locale");
        for (const char* name : {"zh_CN", "en_US", "de_DE", "fr_FR", "ja_JP", "es_ES"}) {
            QTest::newRow(name) << QString::fromLatin1(name);
        }
    }
    void noticeAndAboutWindow() {
        QFETCH(QString, locale);
        locale_ = locale.left(2);
        QLocale::setDefault(QLocale(locale));
        QList<QQmlError> warnings;
        QQmlApplicationEngine engine;
        connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError>& list) { warnings += list; });
        engine.loadFromModule("RawLabLinux", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        window_ = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        QVERIFY(window_);
        QVERIFY(QTest::qWaitForWindowExposed(window_));
        QVERIFY(!item("updateNotice")->isVisible());
        const QVariant own = window_->property("updates");

        LoopbackServer newer({200, release(QStringLiteral("v0.19.0"), {package(QStringLiteral("0.19.0"))})});
        UpdateController available(services(newer));
        window_->setProperty("updates", QVariant::fromValue(&available));
        checkAbout("unchecked");
        QVERIFY(!item("updateDownloadButton")->isVisible());
        QTest::mouseClick(window_, Qt::LeftButton, {}, centerOf("updateAutomaticSwitch"));
        QVERIFY(!available.automatic());
        QTest::mouseClick(window_, Qt::LeftButton, {}, centerOf("updateAutomaticSwitch"));
        QVERIFY(available.automatic());
        QTest::mouseClick(window_, Qt::LeftButton, {}, centerOf("updateCheckButton"));
        QTRY_COMPARE(available.status(), Status::Available);
        checkAbout("available");
        QTest::keyClick(window_, Qt::Key_Escape);
        QTRY_VERIFY(!about()->property("visible").toBool());

        // 点提示打开发布页，不抢走焦点，快捷键照常可用。
        QVERIFY(item("updateNotice")->isVisible());
        const QObject* focused = window_->activeFocusItem();
        QVERIFY(focused);
        QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "openLink");
        QTest::mouseClick(window_, Qt::LeftButton, {}, centerOf("updateNotice"));
        QCOMPARE(opened_, QUrl(QStringLiteral("https://github.com/dancancer/RawLab/releases/tag/v0.19.0")));
        QCOMPARE(window_->activeFocusItem(), focused);
        QVERIFY(!about()->property("visible").toBool());
        QTest::mouseMove(window_, QPoint(500, 300));
        for (const QSize& size : {QSize(1000, 680), QSize(1440, 920)}) {
            window_->resize(size);
            QTRY_COMPARE(window_->size(), size);
            checkTexts(QStringLiteral("notice-%1").arg(size.width()), item("menuBarRow"));
            QVERIFY(item("updateNotice")->x() > size.width() / 2);
        }

        writeState({});
        LoopbackServer stalled({200, kNewer, {}, true, 10});
        UpdateController checking(services(stalled));
        window_->setProperty("updates", QVariant::fromValue(&checking));
        QVERIFY(!item("updateNotice")->isVisible());
        checking.check(true);
        checkAbout("checking");
        QVERIFY(!item("updateCheckButton")->isEnabled());

        LoopbackServer same({200, release(QStringLiteral("v0.18.4"), {})});
        UpdateController current(services(same));
        window_->setProperty("updates", QVariant::fromValue(&current));
        current.check(true);
        QTRY_COMPARE(current.status(), Status::Current);
        checkAbout("current");
        QVERIFY(!item("updateNotice")->isVisible());

        LoopbackServer refused({403});
        UpdateController failed(services(refused));
        window_->setProperty("updates", QVariant::fromValue(&failed));
        failed.check(true);
        QTRY_COMPARE(failed.status(), Status::Failed);
        checkAbout("failed");
        QVERIFY(!item("updateDownloadButton")->isVisible());

        // 失败后仍能去下载以前找到的版本；打不开浏览器时要说出来。这是内容最多的状态，用最小的窗口检查。
        writeState({{QStringLiteral("availableVersion"), QStringLiteral("0.19.0")}});
        UpdateController failedLater(services(refused));
        window_->setProperty("updates", QVariant::fromValue(&failedLater));
        failedLater.check(true);
        QTRY_COMPARE(failedLater.status(), Status::Failed);
        QVERIFY(item("updateDownloadButton")->isVisible());
        QVERIFY(item("updateNotice")->isVisible());
        QDesktopServices::setUrlHandler(QStringLiteral("https"), this, "noBrowser");  // 没有这个方法，等于打不开
        QTest::mouseClick(window_, Qt::LeftButton, {}, centerOf("updateDownloadButton"));
        QTRY_VERIFY(item("updateLinkFailedText")->isVisible());
        window_->resize(QSize(1000, 680));
        checkAbout("no-browser");
        QVERIFY2(warnings.isEmpty(), warnings.isEmpty() ? "" : qPrintable(warnings.first().toString()));
        window_->setProperty("updates", own);
    }

public slots:
    void openLink(const QUrl& url) { opened_ = url; }

private:
    QString select(const char* tag) const {
        QStringList assets;
        for (const char* version : {"0.10.0", "0.5.0", "0.4.1", "0.4.0", "0.3.9"}) assets.append(package(QString::fromLatin1(version)));
        return selectRelease(QString::fromLatin1(tag), false, false, assets, kCurrent);
    }

    QString statePath() const { return data_->filePath(QStringLiteral("updates.json")); }
    void writeState(const QJsonObject& state) { QVERIFY(writeFile(statePath(), QJsonDocument(state).toJson())); }
    QJsonObject readState() const {
        QFile file(statePath());
        return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
    }
    UpdateServices services() {
        UpdateServices services;
        services.statePath = statePath();
        services.endpoint = QUrl(QStringLiteral("http://127.0.0.1:9/"));
        services.currentVersion = kCurrent;
        services.now = [this] { return now_; };
        return services;
    }
    UpdateServices services(const LoopbackServer& server, int timeoutMs = 5000) {
        UpdateServices out = services();
        out.endpoint = QUrl(server.url());
        out.timeoutMs = timeoutMs;
        return out;
    }

    QQuickItem* item(const char* name) { return window_->findChild<QQuickItem*>(QString::fromLatin1(name)); }
    QObject* about() { return window_->findChild<QObject*>(QStringLiteral("aboutPopup")); }
    QPoint centerOf(const char* name) {
        const QQuickItem* target = item(name);
        return target->mapToScene(QPointF(target->width() / 2.0, target->height() / 2.0)).toPoint();
    }

    void checkAbout(const char* state) {
        QVERIFY(QMetaObject::invokeMethod(about(), "open"));
        QTRY_VERIFY(about()->property("opened").toBool());
        checkTexts(QStringLiteral("about-") + QString::fromLatin1(state), about()->property("contentItem").value<QQuickItem*>());
    }

    // 文字都要翻译过、没有残留的占位符，并且不超出自己和所在区域。
    void checkTexts(const QString& name, QQuickItem* area) {
        QTest::qWait(shots_.isEmpty() ? 60 : 300);
        const QImage frame = window_->grabWindow();
        if (!shots_.isEmpty()) QVERIFY(frame.save(QStringLiteral("%1/%2-%3.png").arg(shots_, name, locale_)));
        static const QRegularExpression han(QStringLiteral("[\\x{4E00}-\\x{9FFF}]"));
        QList<QQuickItem*> texts;
        collectTexts(area, texts);
        QVERIFY2(!texts.isEmpty(), qPrintable(name));
        for (const QQuickItem* text : texts) {
            const QString value = text->property("text").toString();
            const QByteArray where = (name + QStringLiteral(": ") + value).toUtf8();
            QVERIFY2(locale_ == QLatin1String("zh") || locale_ == QLatin1String("ja") || !value.contains(han), where.constData());
            QVERIFY2(!value.contains(QStringLiteral("{0}")), where.constData());
            QVERIFY2(text->property("contentWidth").toReal() <= text->width() + 1.0, where.constData());
            QVERIFY2(!text->property("truncated").toBool(), where.constData());
            const QRectF box = text->mapRectToItem(area, QRectF(QPointF(), text->size()));
            QVERIFY2(box.left() >= -1.0 && box.right() <= area->width() + 1.0 && box.bottom() <= area->height() + 1.0, where.constData());
        }
    }

    const QString kCurrent = QStringLiteral("0.4.0");
    const QString shots_ = qEnvironmentVariable("RAWLAB_UPDATE_SCREENSHOT_DIR");
    std::optional<QTemporaryDir> data_;
    qint64 now_ = kNow;
    QQuickWindow* window_ = nullptr;
    QString locale_;
    QUrl opened_;
};

QTEST_MAIN(UpdateTests)
#include "update_tests.moc"
