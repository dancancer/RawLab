#include "CameraLink.h"

#include "../../Tether/Sony/SonyAccessStore.h"
#include "../LocalizedText.h"

#include <QFileInfo>
#include <QThreadPool>

namespace rawlab {
namespace {

QString text(const char* key) { return localizedText(QString::fromUtf8(key)); }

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
        if (error) failShot(error);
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
            if (found.isEmpty()) setProblem(describeNoCamera(false));
            else setProblem({});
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
        if (std::exchange(fromCard_, false)) return;
        failedPhoto_ = name;
        failShot(error);
    });
    connect(s, &CameraTetherSession::importFinished, this, &CameraLink::summarize);
    connect(s, &CameraTetherSession::recoveryFinished, this, [this](const CameraRecoveryReport& report) {
        const auto part = [](const char* key, qsizetype count) { return text(key).replace(QStringLiteral("{0}"), QString::number(count)); };
        QStringList parts;
        if (!report.recovered.isEmpty()) parts << part("已补存上次中断的 {0} 张照片。", report.recovered.size());
        if (!report.damaged.isEmpty()) parts << part("上次中断时有 {0} 张只收到一半，残片保留在保存位置。", report.damaged.size());
        if (parts.isEmpty()) return;
        recovery_ = parts.join(QLatin1Char(' '));
        emit problemChanged();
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
        if (!image.isNull()) previewImage_ = image;
        emit previewChanged();
    });
}

CameraLink::~CameraLink() = default;

QString CameraLink::phase() const { return leaving_ ? QStringLiteral("leaving") : QString::fromLatin1(phaseName(status_.phase)); }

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
    if (!status_.liveView && !liveFrame_.isNull()) {
        liveFrame_ = {};
        emit liveFrameChanged();
    }
    emit statusChanged();
    if (const QString held = holding ? failedPhoto_ : QString(); held != heldPhoto_) {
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
        // 断线时还有照片没收到的话，failShot 已经说得更详细。
        const CameraProblem lost = describeCameraProblem(status_.error, wifi());
        if (problem_.title != lost.title) setProblem(lost);
    }
}

void CameraLink::failShot(const CameraError& error) {
    CameraProblem problem = describeCameraProblem(error, wifi());
    if (problem.title.isEmpty()) return;
    const CameraProblem missing = describeCameraProblem({CameraErrorCode::ShotMayBeLost, {}, {}, {}}, wifi());
    if (error.code == CameraErrorCode::ConnectionLost) problem.steps += missing.steps;
    setProblem(problem);
    unsavedShot_ = missing.title + QLatin1Char('\n') + (error.code == CameraErrorCode::ShotMayBeLost ? missing.steps.join(QLatin1Char('\n')) : problem.title);
}

void CameraLink::fail(const CameraError& error) {
    if (error.code == CameraErrorCode::AccessAuthRequired && error.access) {
        const CameraAccessPrompt& access = *error.access;
        setAccessPrompt({{QStringLiteral("address"), lastPort_.path}, {QStringLiteral("fingerprint"), access.fingerprint},
                         {QStringLiteral("keyType"), access.keyType}, {QStringLiteral("user"), access.user},
                         {QStringLiteral("changed"), access.changed}, {QStringLiteral("rejected"), access.rejected}});
        return;
    }
    if (const CameraProblem problem = describeCameraProblem(error, wifi()); !problem.title.isEmpty()) setProblem(problem);
}

void CameraLink::setProblem(const CameraProblem& problem) {
    if (problem.title.isEmpty()) unsavedShot_.clear();
    if (problem.title.isEmpty() && problem_.title.isEmpty() && notice_.isEmpty()) return;
    problem_ = problem;
    notice_.clear();
    emit problemChanged();
}

void CameraLink::setNotice(const QString& notice) {
    problem_ = {};
    notice_ = notice;
    emit problemChanged();
}

void CameraLink::dismissProblem() {
    if (problem_.title.isEmpty() && notice_.isEmpty()) recovery_.clear();
    unsavedShot_.clear();
    problem_ = {};
    notice_.clear();
    emit problemChanged();
}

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
    setProblem({});
    session_->scanCameras();
}

void CameraLink::connectToCamera(int index) {
    if (index < 0 || index >= ports_.size()) return;
    setProblem({});
    lastPort_ = ports_[index];
    session_->connectCamera(lastPort_);
}

void CameraLink::connectToAddress(const QString& address) {
    setProblem({});
    setAddress(address.trimmed());
    lastPort_ = {{}, address_};
    session_->connectCamera(lastPort_);
}

void CameraLink::reconnect() {
    setProblem({});
    session_->connectCamera(lastPort_);
}

void CameraLink::disconnectCamera() {
    leaving_ = connected() && status_.phase != CameraPhase::HoldingCapture;
    emit statusChanged();
    session_->cancelCardOperation();
    session_->disconnectCamera();
}

void CameraLink::refreshPhotos() { session_->listCard(); }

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
void CameraLink::discardHeldPhoto() {
    setProblem({});
    session_->discardHeldCapture();
}

void CameraLink::savedOriginal(const ImportedOriginal& original) {
    if (std::exchange(fromCard_, false)) return;
    // RAW+JPEG 会先后送来两张，打开和展示的总是 RAW。
    const bool sameShot = QFileInfo(latestShot_).completeBaseName() == QFileInfo(original.path).completeBaseName();
    if (sameShot && isRaw(latestShot_) && !isRaw(original.path)) return;
    setProblem({});
    latestShot_ = original.path;
    emit latestShotChanged();
    emit shotSaved(original.path);
}

void CameraLink::summarize(const CameraImportSummary& summary) {
    const auto part = [](const char* key, int count) { return text(key).replace(QStringLiteral("{0}"), QString::number(count)); };
    QStringList parts;
    if (summary.imported > 0) parts << part("已保存 {0} 张", summary.imported);
    if (summary.reused > 0) parts << part("{0} 张以前导入过", summary.reused);
    if (summary.failed > 0) parts << part("{0} 张失败", summary.failed);
    if (summary.notStarted > 0) parts << part("{0} 张未导入", summary.notStarted);
    const CameraProblem problem = describeCameraProblem(summary.stoppedBy, wifi());
    const QString result = parts.join(QStringLiteral(" · "));
    if (!problem.title.isEmpty()) {
        CameraProblem withResult = problem;
        if (!result.isEmpty()) withResult.steps.push_front(result);
        setProblem(withResult);
    } else if (!result.isEmpty()) {
        setNotice(result);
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
    session_->requestPreview(*photo);
    emit previewChanged();
}

void CameraLink::closePreview() {
    if (!previewPhoto_) return;
    previewPhoto_.reset();
    previewName_.clear();
    previewImage_ = {};
    previewLoading_ = false;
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
