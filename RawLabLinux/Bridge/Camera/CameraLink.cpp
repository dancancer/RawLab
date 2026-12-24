#include "CameraLink.h"

#include "../../Tether/Sony/SonyAccessStore.h"
#include "../LocalizedText.h"

#include <QFileInfo>
#include <QThreadPool>

#include <algorithm>
#include <utility>

namespace rawlab {
namespace {

QString text(const char* key) { return localizedText(QString::fromUtf8(key)); }
QString counted(const char* key, qsizetype count) { return localizedCount(QString::fromUtf8(key), static_cast<int>(count)); }

QVariantMap card(const char* kind, const char* tone, const QString& title, const QStringList& steps = {}) {
    return {{QStringLiteral("kind"), QLatin1String(kind)}, {QStringLiteral("tone"), QLatin1String(tone)},
            {QStringLiteral("title"), title}, {QStringLiteral("steps"), steps}};
}

const char* phaseName(CameraPhase phase) {
    switch (phase) {
        case CameraPhase::Idle: return "idle";
        case CameraPhase::Scanning: return "scanning";
        case CameraPhase::Connecting: return "connecting";
        case CameraPhase::Ready: return "ready";
        case CameraPhase::Listing: return "listing";
        case CameraPhase::Importing: return "importing";
        case CameraPhase::Capturing: return "capturing";
        case CameraPhase::HoldingCapture: return "holding";
        case CameraPhase::Lost: return "lost";
        case CameraPhase::Closed: return "closed";
    }
    return "idle";
}

bool isRaw(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix != QLatin1String("jpg") && suffix != QLatin1String("jpeg") && suffix != QLatin1String("hif") &&
        suffix != QLatin1String("heic") && suffix != QLatin1String("heif");
}

}  // namespace

CameraLink::CameraLink(std::unique_ptr<CameraTetherSession> session, std::shared_ptr<SonyAccessStore> access, QObject* parent)
    : QObject(parent), session_(std::move(session)), access_(std::move(access)) {
    CameraTetherSession* s = session_.get();
    connect(s, &CameraTetherSession::statusChanged, this, &CameraLink::followStatus);
    connect(s, &CameraTetherSession::operationFailed, this, &CameraLink::fail);
    connect(s, &CameraTetherSession::shutterFinished, this, [this](const CameraError& error) {
        if (error) failShot({}, error);
    });
    connect(s, &CameraTetherSession::connectFinished, this, [this] {
        connecting_ = false;
        emit statusChanged();
    });
    connect(s, &CameraTetherSession::liveViewStopped, this, [this](const CameraError& error) {
        liveViewProblem_ = text(error.code == CameraErrorCode::NotSupported ? "相机未提供实时取景，其他可用功能仍可使用。"
                                                                            : "相机没有送来取景画面。请先退出相机上的菜单或回放，再重新打开实时取景。");
        emit statusChanged();
    });
    connect(s, &CameraTetherSession::camerasFound, this, [this](const QVector<CameraPort>& found) {
        ports_ = found;
        cameras_.clear();
        for (const CameraPort& port : found) {
            cameras_.append(QVariantMap{{QStringLiteral("name"), port.model}, {QStringLiteral("address"), port.path}});
        }
        emit camerasChanged();
        if (wifi()) {
            if (!found.isEmpty() && address_.isEmpty()) setAddress(found.first().path);
        } else {
            const bool rejoin = std::exchange(rejoining_, false);
            setProblem(found.isEmpty() ? describeNoCamera(false) : CameraProblem{});
            // 有两台同型号的相机时分不清刚才是哪一台，留给用户从列表里选。
            const auto same = [this](const CameraPort& port) { return port.model == lastPort_.model; };
            if (rejoin && std::count_if(found.begin(), found.end(), same) == 1) connectTo(*std::find_if(found.begin(), found.end(), same));
        }
    });
    connect(s, &CameraTetherSession::cardListed, this, [this](const QVector<CardPhoto>& photos) {
        photos_.setPhotos(photos);
        listed_ = true;
        emit listedChanged();
        requestThumbnails();
    });
    connect(s, &CameraTetherSession::cardPhotoFinished, this, [this](const CardPhoto& photo, const CameraError& error) {
        photos_.finish(photo, !error);
        fromCard_ = true;
    });
    connect(s, &CameraTetherSession::photoImported, this, &CameraLink::savedOriginal);
    connect(s, &CameraTetherSession::photoFailed, this, [this](const QString& name, const CameraError& error) {
        // 卡内导入的失败由结束时的小结和列表上的标记说明，这里只管联机拍到的。
        if (!std::exchange(fromCard_, false)) failShot(name, error);
    });
    connect(s, &CameraTetherSession::captureHeld, this, [this](const QString& name) { unstoredPhoto_ = name; });
    connect(s, &CameraTetherSession::importFinished, this, &CameraLink::summarize);
    connect(s, &CameraTetherSession::recoveryFinished, this, [this](const CameraRecoveryReport& report) {
        QStringList parts;
        if (!report.recovered.isEmpty()) parts << counted("已补存上次中断的 {0} 张照片。", report.recovered.size());
        if (!report.damaged.isEmpty()) parts << counted("上次中断时有 {0} 张只收到一半，残片保留在保存位置。", report.damaged.size());
        if (parts.isEmpty()) return;
        recovery_ = parts.join(QLatin1Char(' '));
        recoveryDamaged_ = !report.damaged.isEmpty();
        emit noticesChanged();
    });
    connect(s, &CameraTetherSession::liveViewFrameReady, this, [this] {
        if (auto frame = session_->takeLiveViewFrame()) {
            liveFrame_ = std::move(frame->image);
            emit liveFrameChanged();
        }
    });
    connect(s, &CameraTetherSession::thumbnailReady, this, [this](const CardPhoto& photo, const QImage& image) { photos_.setImage(photo, image); });
    connect(s, &CameraTetherSession::previewReady, this, [this](const CardPhoto& photo, const QImage& image) {
        if (!previewPhoto_ || previewPhoto_->folder != photo.folder || previewPhoto_->name != photo.name) return;
        previewLoading_ = false;
        previewFailed_ = image.isNull();
        if (!previewFailed_) previewImage_ = image;
        emit previewChanged();
    });
}

CameraLink::~CameraLink() = default;

QString CameraLink::phase() const {
    if (leaving_) return QStringLiteral("leaving");
    if (connecting_ && !connected()) return QStringLiteral("connecting");
    return QString::fromLatin1(phaseName(status_.phase));
}

bool CameraLink::connected() const {
    switch (status_.phase) {
        case CameraPhase::Ready:
        case CameraPhase::Listing:
        case CameraPhase::Importing:
        case CameraPhase::Capturing:
        case CameraPhase::HoldingCapture: return true;
        default: return false;
    }
}

QString CameraLink::cameraName() const {
    const CameraInfo& camera = status_.camera;
    if (camera.model.isEmpty()) return lastPort_.model.isEmpty() ? lastPort_.path : lastPort_.model;
    return camera.model.contains(camera.manufacturer, Qt::CaseInsensitive) ? camera.model : camera.manufacturer + QLatin1Char(' ') + camera.model;
}

double CameraLink::importProgress() const {
    if (status_.importTotal <= 0) return 0.0;
    const double current = status_.importSize == 0 ? 0.0 : std::min(1.0, double(status_.importBytes) / double(status_.importSize));
    return std::min(1.0, (status_.importDone + current) / status_.importTotal);
}

void CameraLink::followStatus() {
    const bool wasConnected = connected();
    const CameraPhase before = status_.phase;
    status_ = session_->status();
    const bool holding = status_.phase == CameraPhase::HoldingCapture;
    if (holding || !connected()) leaving_ = false;
    if (status_.liveView || !connected()) liveViewProblem_.clear();
    if (!status_.liveView && !liveFrame_.isNull()) {
        liveFrame_ = {};
        emit liveFrameChanged();
    }
    emit statusChanged();
    if (const QString held = holding ? unstoredPhoto_ : QString(); held != heldPhoto_) {
        heldPhoto_ = held;
        emit heldPhotoChanged();
    }
    if (wasConnected && !connected()) {
        photos_.clear();
        listed_ = false;
        emit listedChanged();
        closePreview();
    }
    // 信号到达时读到的是最新状态，Connecting 可能一闪而过没被看见，所以只比较连上前后。
    if (!wasConnected && connected()) {
        setProblem({});
        setAccessPrompt({});
        refreshPhotos();
    }
    if (status_.phase == CameraPhase::Lost && before != CameraPhase::Lost) {
        setProblem(describeCameraProblem({CameraErrorCode::ConnectionLost, {}}, wifi()));
    }
}

// 一次快门的照片没存下来会先后从两个信号得知，只有前一个带文件名。
void CameraLink::failShot(const QString& name, const CameraError& error) {
    // 照片还在内存里，由专门的对话框处理。
    if (error.code == CameraErrorCode::CapturePending || error.code == CameraErrorCode::Cancelled) return;
    const CameraErrorCode reason = error.code == CameraErrorCode::NoCamera ? CameraErrorCode::ConnectionLost : error.code;
    if (!name.isEmpty() && !unsavedNames_.contains(name)) unsavedNames_ << name;
    if (!unsavedReasons_.contains(reason)) unsavedReasons_ << reason;
    emit noticesChanged();
}

CameraProblem CameraLink::unsavedShots(bool quitting) const {
    return unsavedReasons_.isEmpty() ? CameraProblem{} : describeUnsavedShots(unsavedNames_, unsavedReasons_, quitting);
}

QVariantList CameraLink::notices() const {
    QVariantList cards;
    if (const CameraProblem unsaved = unsavedShots(); !unsaved.title.isEmpty()) cards << card("shots", "problem", unsaved.title, unsaved.steps);
    if (!problem_.title.isEmpty()) cards << card("problem", "problem", problem_.title, problem_.steps);
    if (!result_.isEmpty()) cards << card("result", resultIncomplete_ ? "neutral" : "done", result_, resultSteps_);
    if (!recovery_.isEmpty()) cards << card("recovery", recoveryDamaged_ ? "neutral" : "done", recovery_);
    return cards;
}

void CameraLink::fail(const CameraError& error) {
    if (error.code == CameraErrorCode::AccessAuthRequired && error.access) {
        const CameraAccessPrompt& access = *error.access;
        setAccessPrompt({{QStringLiteral("address"), lastPort_.path}, {QStringLiteral("fingerprint"), access.fingerprint},
                         {QStringLiteral("keyType"), access.keyType}, {QStringLiteral("user"), access.user},
                         {QStringLiteral("changed"), access.changed}, {QStringLiteral("rejected"), access.rejected}});
        return;
    }
    const CameraProblem problem = describeCameraProblem(error, wifi());
    if (problem.title.isEmpty()) return;
    if (error.code == CameraErrorCode::UnsupportedBuild) supported_ = false;
    // 列表读不出来又没有旧的可看，说明就写在空白处，不会被关掉后只剩一片空白。
    // 被拒绝的操作与列表无关，要在用户当前那一页提示，也不能顶掉列表读不出来的原因。
    const bool refused = error.code == CameraErrorCode::CameraBusy || error.code == CameraErrorCode::CapturePending ||
        error.code == CameraErrorCode::WrongState;
    if (!refused && connected() && !listed_ && photos_.count() == 0) {
        listProblem_ = (QStringList{problem.title} + problem.steps).join(QLatin1Char('\n'));
        emit listedChanged();
    } else {
        setProblem(problem);
    }
}

// 新的操作开始或失败时，上一次的失败和结果都过时了。
void CameraLink::setProblem(const CameraProblem& problem) {
    if (problem.title.isEmpty() && problem_.title.isEmpty() && result_.isEmpty()) return;
    problem_ = problem;
    result_.clear();
    emit noticesChanged();
}

void CameraLink::dismissNotice(const QString& kind) {
    if (kind == QLatin1String("shots")) {
        unsavedNames_.clear();
        unsavedReasons_.clear();
    } else if (kind == QLatin1String("problem")) {
        problem_ = {};
    } else if (kind == QLatin1String("result")) {
        result_.clear();
    } else if (kind == QLatin1String("recovery")) {
        recovery_.clear();
    }
    emit noticesChanged();
}

void CameraLink::clearResult() {
    if (!result_.isEmpty()) dismissNotice(QStringLiteral("result"));
}

QString CameraLink::countText(const QString& key, int count) const { return localizedCount(key, count); }

void CameraLink::setAccessPrompt(const QVariantMap& prompt) {
    if (prompt == accessPrompt_) return;
    accessPrompt_ = prompt;
    emit accessPromptChanged();
}

void CameraLink::setAddress(const QString& address) {
    if (address == address_) return;
    address_ = address;
    emit addressChanged();
}

void CameraLink::findCameras() {
    rejoining_ = false;
    setProblem({});
    // 查找失败时没有新名单，旧的也不能再当真。
    ports_.clear();
    cameras_.clear();
    emit camerasChanged();
    session_->scanCameras();
}

// 上一次要求的连接还没有结果时不再排第二个。
void CameraLink::connectTo(const CameraPort& port) {
    if (connecting_ || connected()) return;
    connecting_ = true;
    setProblem({});
    lastPort_ = port;
    session_->connectCamera(port);
    emit statusChanged();
}

void CameraLink::connectToCamera(int index) {
    if (index >= 0 && index < ports_.size()) connectTo(ports_[index]);
}

void CameraLink::connectToAddress(const QString& address) {
    if (connecting_ || connected()) return;
    setAddress(address.trimmed());
    connectTo({{}, address_});
}

// USB 相机重新插上后端口会变，要先重新查找。
void CameraLink::reconnect() {
    if (wifi()) return connectTo(lastPort_);
    findCameras();
    rejoining_ = true;
}

void CameraLink::disconnectCamera() {
    leaving_ = connected() && status_.phase != CameraPhase::HoldingCapture;
    emit statusChanged();
    session_->cancelCardOperation();
    session_->disconnectCamera();
}

void CameraLink::refreshPhotos() {
    listed_ = false;
    listProblem_.clear();
    emit listedChanged();
    session_->listCard();
}

void CameraLink::importSelected() {
    const QVector<CardPhoto> photos = photos_.selectedPhotos();
    if (photos.isEmpty() || status_.phase != CameraPhase::Ready) return;
    setProblem({});
    session_->importFromCard(photos);
}

void CameraLink::stopImport() { session_->cancelCardOperation(); }

void CameraLink::pressShutter() {
    if (status_.phase != CameraPhase::Ready) return;
    setProblem({});
    session_->pressShutter();
}

void CameraLink::setLiveView(bool enabled) { session_->setLiveView(enabled); }

void CameraLink::retryHeldPhoto() { session_->retryHeldCapture(); }
void CameraLink::discardHeldPhoto() { session_->discardHeldCapture(); }

void CameraLink::savedOriginal(const ImportedOriginal& original) {
    if (std::exchange(fromCard_, false)) return;
    // RAW+JPEG 会先后送来两张，打开和展示的总是 RAW。
    const bool sameShot = QFileInfo(latestShot_).completeBaseName() == QFileInfo(original.path).completeBaseName();
    if (sameShot && isRaw(latestShot_) && !isRaw(original.path)) return;
    latestShot_ = original.path;
    emit latestShotChanged();
    emit shotSaved(original.path);
}

void CameraLink::summarize(const CameraImportSummary& summary) {
    QStringList parts;
    if (summary.imported > 0) parts << counted("已保存 {0} 张", summary.imported);
    if (summary.reused > 0) parts << counted("{0} 张以前导入过", summary.reused);
    if (summary.failed > 0) parts << counted("{0} 张失败", summary.failed);
    if (summary.notStarted > 0) parts << counted("{0} 张未导入", summary.notStarted);
    CameraProblem problem = describeCameraProblem(summary.stoppedBy, wifi());
    const QString result = parts.join(QStringLiteral(" · "));
    if (!problem.title.isEmpty()) {
        if (!result.isEmpty()) problem.steps.push_front(result);
        setProblem(problem);
    } else {
        setProblem({});
        result_ = result;
        resultSteps_ = summary.failed > 0 ? QStringList{text("失败的照片仍保持选中，可以再次导入。")} : QStringList{};
        resultIncomplete_ = summary.failed > 0 || summary.notStarted > 0;
        emit noticesChanged();
    }
    requestThumbnails();
}

void CameraLink::showRows(int first, int last) {
    visibleRows_ = {first, last};
    requestThumbnails();
}

void CameraLink::requestThumbnails() {
    session_->setWantedThumbnails(photos_.missingImages(visibleRows_.first, visibleRows_.second));
}

void CameraLink::openPreview(int row) {
    const std::optional<CardPhoto> photo = photos_.photoAt(row);
    if (!photo) return;
    previewPhoto_ = photo;
    previewName_ = photo->name;
    // 大图到达之前先放大显示缩略图。
    previewImage_ = photos_.data(photos_.index(row), CameraPhotoModel::ImageRole).value<QImage>();
    previewLoading_ = true;
    previewFailed_ = false;
    session_->requestPreview(*photo);
    emit previewChanged();
}

void CameraLink::closePreview() {
    if (!previewPhoto_) return;
    previewPhoto_.reset();
    previewName_.clear();
    previewImage_ = {};
    previewLoading_ = previewFailed_ = false;
    emit previewChanged();
}

void CameraLink::submitAccess(const QString& user, const QString& password) {
    if (accessPrompt_.isEmpty() || user.trimmed().isEmpty() || password.isEmpty()) return;
    access_->submit(lastPort_.path, {accessPrompt_.value(QStringLiteral("fingerprint")).toString(), user.trimmed(), password});
    setAccessPrompt({});
    reconnect();
}

void CameraLink::cancelAccess() { setAccessPrompt({}); }

void CameraLink::forgetAccess() {
    setAccessPrompt({});
    QThreadPool::globalInstance()->start([access = access_, host = lastPort_.path] { access->forget(host); });
}

}  // namespace rawlab
