#include "SonyAccessStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace rawlab {

SonyAccessStore::SonyAccessStore(QString file) : file_(std::move(file)) {}

void SonyAccessStore::submit(const QString& host, const SonyLogin& login) {
    std::lock_guard<std::mutex> lock(mutex_);
    submitted_.insert(host, login);
}

std::optional<SonyLogin> SonyAccessStore::submitted(const QString& host) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = submitted_.constFind(host);
    return found == submitted_.constEnd() ? std::nullopt : std::optional<SonyLogin>(*found);
}

void SonyAccessStore::remember(const QString& host, const SonyLogin& login) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    submitted_.remove(host);
    QVector<SonyLogin>& logins = known_[host];
    logins.erase(std::remove_if(logins.begin(), logins.end(), [&login](const SonyLogin& known) {
        return SonySshTunnel::fingerprintsMatch(known.fingerprint, login.fingerprint);
    }), logins.end());
    logins.push_front(login);
    save();
}

void SonyAccessStore::rejectPassword(const QString& host) {
    std::lock_guard<std::mutex> lock(mutex_);
    submitted_.remove(host);
    for (SonyLogin& login : known_[host]) login.password.clear();
}

QVector<SonyLogin> SonyAccessStore::known(const QString& host) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    return known_.value(host);
}

void SonyAccessStore::forget(const QString& host) {
    std::lock_guard<std::mutex> lock(mutex_);
    load();
    submitted_.remove(host);
    if (known_.remove(host)) save();
}

void SonyAccessStore::load() {
    if (loaded_) return;
    loaded_ = true;
    QFile file(file_);
    if (!file.open(QIODevice::ReadOnly)) return;
    for (const QJsonValue& entry : QJsonDocument::fromJson(file.read(1 << 20)).object().value(QLatin1String("cameras")).toArray()) {
        const SonyLogin login{entry[QLatin1String("fingerprint")].toString(), entry[QLatin1String("user")].toString(), {}};
        if (!login.fingerprint.isEmpty()) known_[entry[QLatin1String("host")].toString()].push_back(login);
    }
}

// 写不进去只是下次要重新核对指纹，不影响这次连接。
void SonyAccessStore::save() const {
    QJsonArray cameras;
    for (auto host = known_.constBegin(); host != known_.constEnd(); ++host) {
        for (const SonyLogin& login : host.value()) {
            cameras.append(QJsonObject{{QStringLiteral("host"), host.key()},
                                       {QStringLiteral("fingerprint"), login.fingerprint},
                                       {QStringLiteral("user"), login.user}});
        }
    }
    (void)QDir().mkpath(QFileInfo(file_).absolutePath());
    QSaveFile file(file_);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("cameras"), cameras}}).toJson());
    (void)file.commit();
}

}  // namespace rawlab
