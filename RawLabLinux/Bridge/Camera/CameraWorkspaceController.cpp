#include "CameraWorkspaceController.h"

#include "../../Tether/GphotoUsbTransport.h"
#include "../../Tether/Sony/SonyWifiImportTransport.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace rawlab {
namespace {

QString settingsPath(const CameraImportStore::Locations& locations) {
    return QDir(locations.metadataDir).filePath(QStringLiteral("workspace.json"));
}

CameraWorkspaceController::Sessions realSessions(const CameraImportStore::Locations& locations) {
    const QDir metadata(locations.metadataDir);
    auto access = std::make_shared<SonyAccessStore>(metadata.filePath(QStringLiteral("sony-access.json")));
    SonyWifiImportTransport::Options wifi;
    wifi.clientIdFile = metadata.filePath(QStringLiteral("sony-client-id"));
    return {std::make_unique<CameraTetherSession>(std::make_unique<GphotoUsbTransport>(), locations),
            std::make_unique<CameraTetherSession>(std::make_unique<SonyWifiImportTransport>(std::move(wifi), access), locations), access};
}

}  // namespace

CameraWorkspaceController::CameraWorkspaceController(QObject* parent) : QObject(parent), factory_(realSessions) { files_.setMaxThreadCount(1); }

CameraWorkspaceController::CameraWorkspaceController(CameraImportStore::Locations locations, SessionFactory factory, QObject* parent)
    : QObject(parent), locations_(std::move(locations)), factory_(std::move(factory)) {
    files_.setMaxThreadCount(1);
}

CameraWorkspaceController::~CameraWorkspaceController() { files_.waitForDone(); }

CameraWorkspaceController::Settings CameraWorkspaceController::load(const CameraImportStore::Locations& locations) {
    Settings settings{locations.originalsRoot, {}, false};
    QFile file(settingsPath(locations));
    if (!file.open(QIODevice::ReadOnly)) return settings;
    const QJsonObject saved = QJsonDocument::fromJson(file.read(1 << 16)).object();
    settings.importFolder = saved.value(QLatin1String("importFolder")).toString(settings.importFolder);
    settings.sonyAddress = saved.value(QLatin1String("sonyAddress")).toString();
    settings.followShots = saved.value(QLatin1String("followShots")).toBool();
    return settings;
}

void CameraWorkspaceController::start() {
    if (std::exchange(started_, true)) return;
    files_.start([this] {
        const CameraImportStore::Locations locations = locations_ ? *locations_ : CameraImportStore::Locations::defaults();
        const Settings settings = load(locations);
        QMetaObject::invokeMethod(this, [this, locations, settings] {
            activeLocations_ = locations;
            open(settings);
        }, Qt::QueuedConnection);
    });
}

void CameraWorkspaceController::open(const Settings& settings) {
    if (quitting_) return;
    settings_ = settings;
    CameraImportStore::Locations locations = activeLocations_;
    locations.originalsRoot = settings_.importFolder;
    Sessions sessions = factory_(locations);
    usb_ = new CameraLink(std::move(sessions.usb), nullptr, this);
    wifi_ = new CameraLink(std::move(sessions.wifi), sessions.access, this);
    adopt(usb_);
    adopt(wifi_);
    wifi_->setAddress(settings_.sonyAddress);
    connect(wifi_, &CameraLink::statusChanged, this, [this] {
        if (!wifi_->connected() || settings_.sonyAddress == wifi_->address()) return;
        settings_.sonyAddress = wifi_->address();
        save();
    });
    // 两个会话共用清单，恢复一次就够；连接相机时会话自己还会再确认。
    usb_->recoverInterruptedImports();
    emit settingsChanged();
    emit readyChanged();
}

void CameraWorkspaceController::adopt(CameraLink* link) {
    connect(link, &CameraLink::statusChanged, this, [this] {
        if (!quitting_ || !usb_->closed() || !wifi_->closed() || std::exchange(finishing_, true)) return;
        // Closed 可能先于“照片没保存”的信号被看到，排到它们后面再下结论。
        QMetaObject::invokeMethod(this, &CameraWorkspaceController::finishQuit, Qt::QueuedConnection);
    });
}

void CameraWorkspaceController::finishQuit() {
    // 工作区可能一直关着，用户还没看到的也要在这里说。
    const CameraProblem unsaved = usb_->unsavedShots(true);
    quitProblem_ = (QStringList{unsaved.title} + unsaved.steps).join(QLatin1Char('\n'));
    if (quitProblem_.isEmpty()) emit quitReady();
    else emit quittingChanged();
}

void CameraWorkspaceController::save() {
    const QJsonObject json{{QStringLiteral("importFolder"), settings_.importFolder},
                           {QStringLiteral("sonyAddress"), settings_.sonyAddress},
                           {QStringLiteral("followShots"), settings_.followShots}};
    files_.start([locations = activeLocations_, json] {
        (void)QDir().mkpath(locations.metadataDir);
        QSaveFile file(settingsPath(locations));
        if (!file.open(QIODevice::WriteOnly)) return;
        file.write(QJsonDocument(json).toJson());
        (void)file.commit();
    });
}

QString CameraWorkspaceController::importFolderText() const {
    const QString home = QDir::homePath();
    return settings_.importFolder.startsWith(home + QLatin1Char('/')) ? QLatin1Char('~') + settings_.importFolder.mid(home.size()) : settings_.importFolder;
}

void CameraWorkspaceController::chooseImportFolder(const QUrl& folder) {
    const QString path = folder.toLocalFile();
    if (!ready() || path.isEmpty() || path == settings_.importFolder) return;
    settings_.importFolder = path;
    usb_->setImportFolder(path);
    wifi_->setImportFolder(path);
    save();
    emit settingsChanged();
}

void CameraWorkspaceController::setFollowShots(bool follow) {
    if (follow == settings_.followShots) return;
    settings_.followShots = follow;
    save();
    emit settingsChanged();
}

bool CameraWorkspaceController::requestQuit() {
    if (!ready() || (usb_->closed() && wifi_->closed())) return true;
    if (!usb_->heldPhoto().isEmpty()) return false;
    if (!std::exchange(quitting_, true)) {
        usb_->shutdown();
        wifi_->shutdown();
        emit quittingChanged();
    }
    return false;
}

}  // namespace rawlab
