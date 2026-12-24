#include "UpdateController.h"
#include "../EditStoreBridge.h"
#include "../SystemProxyFactory.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QVersionNumber>

#include <mutex>

namespace rawlab {
namespace {

constexpr qsizetype kMaxAnswerBytes = 1024 * 1024;
constexpr qint64 kCheckIntervalSeconds = 24 * 60 * 60;

constexpr QLatin1StringView kAutomaticKey("automatic");
constexpr QLatin1StringView kLastAttemptKey("lastAttempt");
constexpr QLatin1StringView kAvailableVersionKey("availableVersion");

// 只接受 1.2 和 1.2.3，前面可以有 v。测试版、资源包等其他写法的标签一律不认。
std::optional<QVersionNumber> strictVersion(const QString& text) {
    static const QRegularExpression pattern(
        QRegularExpression::anchoredPattern(QStringLiteral("v?[0-9]+\\.[0-9]+(?:\\.[0-9]+)?")));
    if (!pattern.match(text).hasMatch()) return std::nullopt;
    QList<int> numbers;
    for (const QString& part : text.mid(text.startsWith(QLatin1Char('v')) ? 1 : 0).split(QLatin1Char('.'))) {
        bool ok = false;
        numbers.append(part.toInt(&ok));
        if (!ok) return std::nullopt;
    }
    numbers.resize(3);
    return QVersionNumber(numbers);
}

QString newerVersion(const QString& candidate, const QString& current) {
    const auto latest = strictVersion(candidate);
    const auto installed = strictVersion(current);
    return latest && installed && *latest > *installed ? latest->toString() : QString();
}

QJsonObject readState(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// 每次只改一个字段，其余照文件里的保留：界面线程、检查线程和同时开着的另一个 RawLab 都会写它，
// 不能把别处刚关掉的自动检查又打开。
void writeState(const QString& path, QLatin1StringView key, const QJsonValue& value) {
    static std::mutex mutex;
    const std::lock_guard<std::mutex> lock(mutex);
    QJsonObject state = readState(path);
    state.insert(key, value);
    (void)QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(state).toJson());
    (void)file.commit();
}

// 没有值表示查询失败，空串表示没有适用的新版本。
std::optional<QString> parseAnswer(const QByteArray& body, const QString& current) {
    const QJsonObject release = QJsonDocument::fromJson(body).object();
    const QJsonValue tag = release.value(QStringLiteral("tag_name"));
    const QJsonValue draft = release.value(QStringLiteral("draft"));
    const QJsonValue prerelease = release.value(QStringLiteral("prerelease"));
    const QJsonValue assets = release.value(QStringLiteral("assets"));
    if (!tag.isString() || !draft.isBool() || !prerelease.isBool() || !assets.isArray()) return std::nullopt;
    QStringList names;
    for (const QJsonValue& asset : assets.toArray()) names.append(asset.toObject().value(QStringLiteral("name")).toString());
    return selectRelease(tag.toString(), draft.toBool(), prerelease.toBool(), names, current);
}

std::optional<QString> fetchNewerVersion(const UpdateServices& services) {
    QNetworkAccessManager manager;
    manager.setProxyFactory(new SystemProxyFactory);
    QNetworkRequest request(services.endpoint);
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("User-Agent", "RawLab-Update-Check");
    const std::unique_ptr<QNetworkReply> reply(manager.get(request));
    QByteArray body;
    QEventLoop loop;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(reply.get(), &QNetworkReply::readyRead, &loop, [&] {
        body += reply->readAll();
        if (body.size() > kMaxAnswerBytes) reply->abort();
    });
    // 限制的是总时间：每隔几秒才来一点数据的连接也要按时结束。
    QTimer::singleShot(services.timeoutMs, reply.get(), &QNetworkReply::abort);
    if (!reply->isFinished()) loop.exec();
    if (reply->error() != QNetworkReply::NoError ||
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        return std::nullopt;
    }
    return parseAnswer(body, services.currentVersion);
}

UpdateServices productionServices() {
    UpdateServices services;
    services.statePath = QDir(EditStoreBridge::defaultXdgDataDir()).filePath(QStringLiteral("updates.json"));
    return services;
}

}  // namespace

QString selectRelease(const QString& tag, bool draft, bool prerelease, const QStringList& assets, const QString& current) {
    if (draft || prerelease) return {};
    const QString version = newerVersion(tag, current);
    return assets.contains(QStringLiteral("RawLab-Linux-%1-x86_64.AppImage").arg(version)) ? version : QString();
}

bool shouldCheckForUpdate(bool manual, bool automatic, qint64 lastAttempt, qint64 now) {
    return manual || (automatic && (lastAttempt == 0 || now < lastAttempt || now - lastAttempt >= kCheckIntervalSeconds));
}

UpdateController::UpdateController(QObject* parent) : UpdateController(productionServices(), parent) {}

UpdateController::UpdateController(UpdateServices services, QObject* parent)
    : QObject(parent), services_(std::move(services)) {
    const QJsonObject state = readState(services_.statePath);
    automatic_ = state.value(kAutomaticKey).toBool(true);
    lastAttempt_ = state.value(kLastAttemptKey).toInteger();
    // 与当前版本重新比较，升级之后旧的提示就不再出现。
    availableVersion_ = newerVersion(state.value(kAvailableVersionKey).toString(), services_.currentVersion);
    if (!availableVersion_.isEmpty()) status_ = Status::Available;
}

UpdateController::~UpdateController() { stopThread(); }

void UpdateController::setAutomatic(bool automatic) {
    if (automatic == automatic_) return;
    automatic_ = automatic;
    writeState(services_.statePath, kAutomaticKey, automatic);
    emit changed();
}

QUrl UpdateController::releaseUrl() const {
    return availableVersion_.isEmpty()
        ? QUrl() : QUrl(QStringLiteral("https://github.com/dancancer/RawLab/releases/tag/v") + availableVersion_);
}

void UpdateController::check(bool manual) {
    const qint64 now = services_.now();
    if (status_ == Status::Checking || !shouldCheckForUpdate(manual, automatic_, lastAttempt_, now)) return;
    lastAttempt_ = now;
    status_ = Status::Checking;
    emit changed();
    // 查代理、加载 TLS 证书和写盘都可能等很久，整件事放到后台线程做。先记下时间再联网，失败也要等 24 小时。
    thread_.reset(QThread::create([this, now, services = services_] {
        writeState(services.statePath, kLastAttemptKey, now);
        const std::optional<QString> found = fetchNewerVersion(services);
        if (found) writeState(services.statePath, kAvailableVersionKey, *found);
        QMetaObject::invokeMethod(this, [this, found] { finish(found); });
    }));
    thread_->start();
}

void UpdateController::finish(const std::optional<QString>& found) {
    stopThread();
    if (found) availableVersion_ = *found;
    status_ = !found ? Status::Failed : availableVersion_.isEmpty() ? Status::Current : Status::Available;
    emit changed();
}

void UpdateController::stopThread() {
    if (!thread_) return;
    thread_->quit();
    thread_->wait();
    thread_.reset();
}

}  // namespace rawlab
