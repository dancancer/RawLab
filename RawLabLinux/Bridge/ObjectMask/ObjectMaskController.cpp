#include "ObjectMaskController.h"
#include "../AiDenoise/AiDenoiseController.h"
#include "../AiDenoise/AiExportPreparer.h"
#include "../DevelopController.h"
#include "../SubjectMask/SubjectMaskController.h"
#include "../SubjectMask/SubjectMaskModels.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QSaveFile>

#include <algorithm>

namespace rawlab {
namespace {

QString panTipPreferencePath(const QString& dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("object-select.json"));
}

bool loadPanTipHidden(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("pan_tip_hidden")).toBool();
}

void savePanTipHidden(const QString& path) {
    (void)QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("pan_tip_hidden"), true}}).toJson());
    (void)file.commit();
}

}  // namespace

ObjectMaskServices ObjectMaskServices::production() {
    ObjectMaskServices s;
    s.descriptor = ObjectMaskModel::bundledDescriptor();
    s.descriptorOverridden = true;
    return s;
}

ObjectMaskController::ObjectMaskController(LocalToolsController* tools, DevelopController* owner)
    : QObject(owner), tools_(tools), owner_(owner) {
    slowTimer_.setSingleShot(true);
    connect(&slowTimer_, &QTimer::timeout, this, [this] {
        if (!state_.isFinding() || slow_) return;
        slow_ = true;
        emit changed();
    });
    writeTimer_.setInterval(100);
    connect(&writeTimer_, &QTimer::timeout, this, &ObjectMaskController::tryWrite);

    connect(owner, &DevelopController::adjustmentsChanged, this, &ObjectMaskController::onAdjustmentsChanged);
    connect(owner, &DevelopController::photoStateChanged, this, &ObjectMaskController::onPhotoStateChanged);
    connect(owner, &DevelopController::frameInfoChanged, this, &ObjectMaskController::changed);
    connect(owner, &DevelopController::exportStateChanged, this, &ObjectMaskController::changed);
    connect(owner, &DevelopController::geometryUiChanged, this, &ObjectMaskController::onGeometryUiChanged);
    connect(owner, &DevelopController::comparingBeforeChanged, this, &ObjectMaskController::changed);
    connect(owner, &DevelopController::historyChanged, this, &ObjectMaskController::changed);
    connect(tools, &LocalToolsController::uiStateChanged, this, &ObjectMaskController::changed);
    connect(tools, &LocalToolsController::masksChanged, this, &ObjectMaskController::changed);
    connect(owner->loupe(), &LoupeController::splitCompareChanged, this, &ObjectMaskController::changed);
    connect(owner->workflow(), &WorkflowController::batchExportChanged, this, &ObjectMaskController::changed);
    connect(owner->agent(), &AgentController::stateChanged, this, &ObjectMaskController::changed);
    connect(owner->ai(), &AiDenoiseController::deviceSelected, this, &ObjectMaskController::leave);
    connect(tools->subject(), &SubjectMaskController::changed, this, &ObjectMaskController::changed);
}

ObjectMaskController::~ObjectMaskController() {
    slowTimer_.stop();
    writeTimer_.stop();
    cancelDownload();
    overlayWorker_.reset();
    downloadQueue_.reset();
    runner_.reset();
}

void ObjectMaskController::setServices(ObjectMaskServices services) {
    slowTimer_.stop();
    writeTimer_.stop();
    pendingWrite_.reset();
    cancelDownload();
    downloadQueue_.reset();
    runner_.reset();
    model_.reset();
    modelRoot_.clear();
    services_ = std::move(services);
    unsupported_ = false;
    downloadNotice_ = DownloadNotice::None;
    writeTimer_.setInterval(std::max(10, services_->writeRetryMs));
    emit changed();
}

const ObjectMaskServices& ObjectMaskController::services() {
    if (!services_) services_ = ObjectMaskServices::production();
    return *services_;
}

std::shared_ptr<ObjectMaskModel> ObjectMaskController::model() {
    const QString root = QDir(owner_->dataDir()).filePath(QStringLiteral("AI/ObjectMask"));
    if (!model_ || root != modelRoot_) {
        modelRoot_ = root;
        const auto& svc = services();
        const auto desc = svc.descriptorOverridden ? svc.descriptor : ObjectMaskModel::bundledDescriptor();
        model_ = std::make_shared<ObjectMaskModel>(root, desc, svc.download);
    }
    return model_;
}

ObjectMaskRunner& ObjectMaskController::runner() {
    if (!runner_) {
        const auto& svc = services();
        std::shared_ptr<ObjectMaskCore> core = svc.core ? svc.core : makeNativeObjectMaskCore(model());
        runner_ = std::make_unique<ObjectMaskRunner>(
            std::move(core),
            [this](const ObjectMaskRunner::Change& fn) { change(fn); },
            [this] { onModelDamaged(); },
            svc.settleDelayMs,
            this
        );
    }
    return *runner_;
}

AiTaskQueue& ObjectMaskController::downloadQueue() {
    if (!downloadQueue_) downloadQueue_ = std::make_unique<AiTaskQueue>();
    return *downloadQueue_;
}

ObjectMaskOverlayWorker& ObjectMaskController::overlayWorker() {
    if (!overlayWorker_) {
        const QPointer<ObjectMaskController> guard(this);
        overlayWorker_ = std::make_unique<ObjectMaskOverlayWorker>(
            [this, guard](QImage image, uint64_t photoEpoch, uint64_t overlayEpoch) {
                QMetaObject::invokeMethod(
                    this,
                    [this, guard, img = std::move(image), photoEpoch, overlayEpoch]() mutable {
                        if (!guard) return;
                        handleOverlayFrame(img, photoEpoch, overlayEpoch);
                    },
                    Qt::QueuedConnection
                );
            }
        );
    }
    return *overlayWorker_;
}

bool ObjectMaskController::canSelect() const {
    return tools_->subjectReady() && tools_->subject()->idle() && !isOpen() && !unsupported_ &&
           tools_->layerCount() < static_cast<int>(kLocalMaskMaxLayers);
}

bool ObjectMaskController::working() const noexcept {
    if (needsModel()) return downloading();
    const auto h = state_.hint(slow_);
    if (!h) return false;
    return h->kind == ObjectSelectState::HintKind::Preparing ||
           h->kind == ObjectSelectState::HintKind::Finding ||
           h->kind == ObjectSelectState::HintKind::Refining;
}

bool ObjectMaskController::needsModel() const noexcept {
    const auto h = state_.hint(false);
    return isOpen() && h && h->kind == ObjectSelectState::HintKind::ModelMissing;
}

bool ObjectMaskController::downloading() const noexcept {
    return downloadPhase_ != DownloadPhase::Idle;
}

double ObjectMaskController::downloadProgress() const noexcept {
    if (downloadPhase_ != DownloadPhase::Downloading || totalMegabytes_ <= 0) return -1.0;
    return std::clamp(static_cast<double>(doneMegabytes_) / static_cast<double>(totalMegabytes_), 0.0, 1.0);
}

bool ObjectMaskController::deviceMissing() const noexcept {
    const auto h = state_.hint(false);
    return h && h->kind == ObjectSelectState::HintKind::Notice &&
           h->notice == ObjectSelectState::Notice::DeviceMissing;
}

bool ObjectMaskController::canUndoStep() const {
    return state_.canStepBack() || owner_->canUndo();
}

QString ObjectMaskController::undoStepText() const {
    return state_.canStepBack() ? text("退一步") : owner_->undoActionText();
}

void ObjectMaskController::select() {
    if (!canSelect()) return;
    tools_->endBrushStroke();
    if (tools_->rangeEyedropperActive()) tools_->setRangeEyedropperActive(false);
    if (!tools_->localMasksToolActive()) tools_->setActiveTool(LocalToolsController::ToolLocalMasks);
    const auto photo = tools_->objectPhoto();
    if (!photo) return;
    const bool hasRoom = hasRoomForObjectMask(tools_->maskStack());
    downloadNotice_ = DownloadNotice::None;
    panTipOpen_ = !loadPanTipHidden(panTipPreferencePath(owner_->dataDir()));
    change([&photo, hasRoom](ObjectSelectState& s) { return s.open(*photo, hasRoom); });
}

// 模型还没装好、所选显卡不在时工具用不了，先不显示。
bool ObjectMaskController::panTipVisible() const noexcept {
    return panTipOpen_ && isOpen() && !needsModel() && !deviceMissing();
}

void ObjectMaskController::closePanTip(bool persist) {
    if (persist) savePanTipHidden(panTipPreferencePath(owner_->dataDir()));
    panTipOpen_ = false;
    emit changed();
}

void ObjectMaskController::stepBack() {
    change([](ObjectSelectState& s) { return s.stepBack(); });
}

void ObjectMaskController::finish() {
    change([](ObjectSelectState& s) { return s.finish(); });
}

void ObjectMaskController::cancel() {
    if (isOpen() && downloading()) cancelDownload();
    downloadNotice_ = DownloadNotice::None;
    closeTool();
}

bool ObjectMaskController::cancelFromUi() {
    if (!isOpen()) return false;
    cancel();
    return true;
}

void ObjectMaskController::closeTool() {
    if (!isOpen()) return;
    change([](ObjectSelectState& s) { return s.cancel(); });
}

void ObjectMaskController::leave() {
    change([](ObjectSelectState& s) { return s.leave(); });
}

void ObjectMaskController::undoStep() {
    if (state_.canStepBack()) stepBack();
    else owner_->undo();
}

void ObjectMaskController::drawBox(const QRectF& box) {
    if (!isOpen()) return;
    change([&box](ObjectSelectState& s) { return s.draw(box); });
}

void ObjectMaskController::clickAt(double x, double y, std::optional<size_t> hit) {
    if (!isOpen()) return;
    change([x, y, hit](ObjectSelectState& s) { return s.click(x, y, hit); });
}

void ObjectMaskController::handleLowMemory() {
    if (!isOpen()) {
        leave();
        return;
    }
    change([](ObjectSelectState& s) {
        auto first = s.suspend();
        auto second = s.resume();
        for (auto& e : second) first.push_back(std::move(e));
        return first;
    });
}

void ObjectMaskController::change(
    const std::function<std::vector<ObjectSelectState::Effect>(ObjectSelectState&)>& fn
) {
    const bool wasOpen = state_.isOpen();
    const auto prevSelection = state_.selection();
    const ObjectPrompt prevPrompt = state_.prompt();
    const auto effects = fn(state_);

    if (state_.notice() == ObjectSelectState::Notice::Unsupported) {
        unsupported_ = true;
    }
    if (!state_.isOpen()) {
        pendingWrite_.reset();
        writeTimer_.stop();
    } else if (needsModel() && !model_) {
        (void)model();
    }
    if (prevPrompt != state_.prompt() || wasOpen != state_.isOpen()) {
        ++promptRevision_;
        emit promptChanged();
    }
    if (prevSelection != state_.selection() || wasOpen != state_.isOpen()) {
        if (state_.isOpen()) {
            refreshOverlay();
        } else {
            clearOverlay();
            if (wasOpen) tools_->requestMaskOverlayRefresh(false);
        }
    }
    updateSlowTimer();
    // 「选择主体」能不能按也看这个工具开没开。
    if (wasOpen != state_.isOpen()) emit tools_->subject()->changed();
    emit changed();
    for (const auto& effect : effects) performEffect(effect);
}

void ObjectMaskController::performEffect(const ObjectSelectState::Effect& effect) {
    if (effect.kind == ObjectSelectState::EffectKind::Write) {
        pendingWrite_ = PendingWrite{effect.ticket, effect.selection};
        tryWrite();
        return;
    }
    const auto& svc = services();
    std::string deviceId;
    if (svc.deviceId) {
        deviceId = svc.deviceId();
    } else if (const auto known = owner_->ai()->knownSelectedDevice()) {
        deviceId = known->toStdString();
    } else {
        deviceId = loadAiDevicePreference(aiDevicePreferencePath(owner_->dataDir())).toStdString();
    }
    const ObjectRasterBudget free = freeRasterBudget(tools_->maskStack());
    const QString subjectRoot = QDir(owner_->dataDir()).filePath(QStringLiteral("AI/SubjectMask"));
    const auto fineDirs = svc.fineModelDirectories
        ? svc.fineModelDirectories
        : ObjectMaskRunner::FineDirectoriesProvider([subjectRoot] {
            const SubjectMaskModels subjectModels(subjectRoot, SubjectMaskModels::bundledDescriptors());
            return subjectModels.directories();
        });
    runner().perform(
        effect,
        [this](const SubjectMaskCancel& cancel, ObjectMaskRunner::PictureDeliver deliver) {
            requestPicture(cancel, std::move(deliver));
        },
        deviceId,
        free,
        fineDirs
    );
}

void ObjectMaskController::requestPicture(const SubjectMaskCancel& cancel, ObjectMaskRunner::PictureDeliver deliver) {
    if (!owner_->hasPhoto()) {
        deliver(QImage());
        return;
    }
    SubjectMaskRequest request = tools_->subjectRequest();
    request.cancelled = cancel;
    const auto customRender = services().renderPicture;
    runner().postPictureTask([request = std::move(request), customRender, deliver = std::move(deliver)]() mutable {
        QImage picture;
        if (!request.isCancelled()) {
            request.lensDatabasePath = DevelopWorker::discoverLensDatabasePath();
            picture = customRender ? customRender(request) : renderSubjectPicture(request);
        }
        deliver(std::move(picture));
    });
}

void ObjectMaskController::tryWrite() {
    if (!pendingWrite_) {
        writeTimer_.stop();
        return;
    }
    const auto photo = tools_->objectPhoto();
    if (!photo || !state_.mayWrite(pendingWrite_->ticket, *photo)) {
        pendingWrite_.reset();
        writeTimer_.stop();
        return;
    }
    if (!tools_->subjectReady() || !tools_->subjectHandsFree() || dialogOpen_) {
        if (!writeTimer_.isActive()) writeTimer_.start();
        return;
    }
    const PendingWrite work = std::move(*pendingWrite_);
    pendingWrite_.reset();
    writeTimer_.stop();
    const bool written = tools_->addSubjectLayer(work.selection.raster, QStringLiteral("物体"), QStringLiteral("选择物体"));
    change([&work, written](ObjectSelectState& s) {
        return written ? s.written(work.ticket) : s.notWritten(work.ticket);
    });
}

void ObjectMaskController::updateSlowTimer() {
    if (!state_.isFinding()) {
        slowTimer_.stop();
        if (slow_) {
            slow_ = false;
            emit changed();
        }
        return;
    }
    if (!slow_ && !slowTimer_.isActive()) {
        slowTimer_.start(std::max(0, services().slowDelayMs));
    }
}

void ObjectMaskController::refreshOverlay() {
    overlayGeometry_ = owner_->darkroomState().params.geometry.normalized();
    const auto sel = state_.selection();
    if (!sel || !sel->raster || !owner_->hasPhoto()) {
        clearOverlay();
        return;
    }
    const uint64_t epoch = ++overlaySequence_;
    auto job = tools_->buildObjectMaskOverlayJob(sel->raster, sel->hasFineEdge, epoch);
    if (!job) {
        clearOverlay();
        return;
    }
    overlayRequestEpoch_ = epoch;
    overlayWorker().enqueue(std::move(*job));
}

void ObjectMaskController::clearOverlay() {
    const uint64_t nextEpoch = ++overlaySequence_;
    overlayRequestEpoch_ = 0u;
    overlayGeometry_.reset();
    if (overlayWorker_) {
        overlayWorker_->cancel(nextEpoch);
    }
    if (!overlayImage_.isNull()) {
        overlayImage_ = QImage();
        overlayPhotoEpoch_ = 0u;
        ++overlayRevision_;
        emit overlayChanged();
    }
}

void ObjectMaskController::handleOverlayFrame(const QImage& image, uint64_t photoEpoch, uint64_t overlayEpoch) {
    if (!isOpen() || overlayEpoch == 0u || overlayEpoch != overlayRequestEpoch_ ||
        photoEpoch != owner_->currentPhotoEpoch()) {
        return;
    }
    overlayImage_ = image;
    overlayPhotoEpoch_ = photoEpoch;
    ++overlayRevision_;
    emit overlayChanged();
}

void ObjectMaskController::onAdjustmentsChanged() {
    if (!isOpen()) {
        emit changed();
        return;
    }
    if (const auto photo = tools_->objectPhoto()) {
        const auto opened = state_.photo();
        if (opened && (photo->path != opened->path || photo->photoEpoch != opened->photoEpoch)) {
            leave();
            return;
        }
        change([&photo](ObjectSelectState& s) { return s.photoChanged(*photo); });
    }
    if (isOpen()) {
        const GeometryState currentGeom = owner_->darkroomState().params.geometry.normalized();
        if (!overlayGeometry_ || !(*overlayGeometry_ == currentGeom)) {
            refreshOverlay();
        }
    }
    emit changed();
}

void ObjectMaskController::onPhotoStateChanged() {
    if (!owner_->hasPhoto()) leave();
    emit changed();
}

void ObjectMaskController::onGeometryUiChanged() {
    if (owner_->cropToolActive()) leave();
    emit changed();
}

void ObjectMaskController::onModelDamaged() {
    downloadNotice_ = DownloadNotice::Damaged;
    modelBytes_ = 0u;
    emit changed();
}

void ObjectMaskController::downloadModel() {
    if (downloading()) return;
    auto mdl = model();
    if (!mdl || !mdl->hasDescriptor()) return;
    const auto token = std::make_shared<std::atomic<bool>>(false);
    downloadCancel_ = token;
    downloadPhase_ = DownloadPhase::Downloading;
    downloadNotice_ = DownloadNotice::None;
    totalMegabytes_ = std::max(1, megabytes(mdl->downloadBytes()));
    doneMegabytes_ = 0;
    requiredMegabytes_ = 0;
    emit changed();

    const QPointer<ObjectMaskController> guard(this);
    downloadQueue().post([this, guard, token, mdl] {
        const AiModelResult result = mdl->download(*token, [this, guard, token](
            AiModelInstallStage stage, uint64_t completed, uint64_t total
        ) {
            QMetaObject::invokeMethod(this, [this, guard, token, stage, completed, total] {
                if (!guard || downloadCancel_ != token) return;
                const DownloadPhase phase = stage == AiModelInstallStage::Downloading
                    ? DownloadPhase::Downloading
                    : (stage == AiModelInstallStage::Verifying ? DownloadPhase::Verifying : DownloadPhase::Installing);
                const int tot = total > 0u ? std::max(1, megabytes(total)) : totalMegabytes_;
                const int done = std::min(megabytes(completed), tot);
                if (phase == downloadPhase_ && done == doneMegabytes_ && tot == totalMegabytes_) return;
                downloadPhase_ = phase;
                totalMegabytes_ = tot;
                doneMegabytes_ = done;
                emit changed();
            }, Qt::QueuedConnection);
        });
        const uint64_t bytes = mdl->usedBytes();
        QMetaObject::invokeMethod(this, [this, guard, token, result, bytes] {
            if (!guard || downloadCancel_ != token) return;
            downloadCancel_.reset();
            downloadPhase_ = DownloadPhase::Idle;
            modelBytes_ = bytes;
            if (!result) {
                downloadNotice_ = DownloadNotice::None;
                change([](ObjectSelectState& s) { return s.modelInstalled(); });
            } else if (result->code == AiModelErrorCode::Cancelled) {
                downloadNotice_ = DownloadNotice::None;
                emit changed();
            } else {
                qWarning("Object mask model download failed (%d): %s",
                         static_cast<int>(result->code), qPrintable(result->detail));
                requiredMegabytes_ = megabytes(result->requiredBytes);
                downloadNotice_ = mapDownloadError(result->code);
                emit changed();
            }
        }, Qt::QueuedConnection);
    });
}

void ObjectMaskController::cancelDownload() {
    if (downloadCancel_) downloadCancel_->store(true, std::memory_order_release);
}

void ObjectMaskController::refreshModels() {
    removeFailed_ = false;
    auto mdl = model();
    const QPointer<ObjectMaskController> guard(this);
    runner().postOnSessionQueue([this, guard, mdl] {
        const uint64_t bytes = mdl ? mdl->usedBytes() : 0u;
        QMetaObject::invokeMethod(this, [this, guard, bytes] {
            if (!guard) return;
            modelBytes_ = bytes;
            emit changed();
        }, Qt::QueuedConnection);
    });
}

void ObjectMaskController::removeModels() {
    if (!canRemoveModels()) return;
    removing_ = true;
    removeFailed_ = false;
    // C9：先 leave 让会话队列关闭会话，再在同一个会话队列里删除文件。
    leave();
    auto mdl = model();
    const QPointer<ObjectMaskController> guard(this);
    runner().postOnSessionQueue([this, guard, mdl] {
        const bool failed = mdl && mdl->remove().has_value();
        const uint64_t bytes = mdl ? mdl->usedBytes() : 0u;
        QMetaObject::invokeMethod(this, [this, guard, failed, bytes] {
            if (!guard) return;
            modelBytes_ = bytes;
            removing_ = false;
            removeFailed_ = failed;
            emit changed();
        }, Qt::QueuedConnection);
    });
    emit changed();
}

QString ObjectMaskController::modelsText() const {
    return modelBytes_ == 0u ? QString() : QStringLiteral("%1 MB").arg(std::max(1, megabytes(modelBytes_)));
}

bool ObjectMaskController::canRemoveModels() const noexcept {
    return modelBytes_ > 0u && !removing_ && !downloading();
}

QString ObjectMaskController::removeConfirmText() const {
    return text("删除后将释放约 {0} MB 磁盘空间，需要时可重新下载。", {QString::number(std::max(1, megabytes(modelBytes_)))});
}

QString ObjectMaskController::text(const char* key, const QStringList& values) const {
    QString out = owner_->trKey(QString::fromUtf8(key));
    for (qsizetype i = 0; i < values.size(); ++i) out.replace(QStringLiteral("{%1}").arg(i), values.at(i));
    return out;
}

QString ObjectMaskController::hintText() const {
    const auto h = state_.hint(slow_);
    if (!h) return {};
    switch (h->kind) {
        case ObjectSelectState::HintKind::ModelMissing: {
            if (downloadPhase_ == DownloadPhase::Downloading) {
                return text("正在下载识别模型… {0} / {1} MB",
                            {QString::number(doneMegabytes_), QString::number(totalMegabytes_)});
            }
            if (downloadPhase_ == DownloadPhase::Verifying || downloadPhase_ == DownloadPhase::Installing) {
                return text("正在检查并安装识别模型…");
            }
            if (const QString err = downloadNoticeMessage(); !err.isEmpty()) return err;
            const uint64_t bytes = model_ ? model_->downloadBytes()
                : (services_ && services_->descriptor ? services_->descriptor->archiveBytes : 0u);
            return text("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。",
                        {text("选择物体"), QString::number(std::max(1, megabytes(bytes)))});
        }
        case ObjectSelectState::HintKind::Preparing: return text("正在准备照片…可以先画框。");
        case ObjectSelectState::HintKind::Draw: return text("贴着物体拖一个框，把它整个圈进去。也可以直接点物体。");
        case ObjectSelectState::HintKind::Finding: return text("正在识别物体…");
        case ObjectSelectState::HintKind::Correct: return text("点没选上的地方会加上，点多选的地方会去掉。");
        case ObjectSelectState::HintKind::StillWrong: return text("还是不对？可以重新画框，或者退回到开头，直接点物体。");
        case ObjectSelectState::HintKind::Refining: return text("正在处理边缘…");
        case ObjectSelectState::HintKind::Notice: return h->notice ? noticeMessage(*h->notice) : QString();
    }
    return {};
}

QString ObjectMaskController::noticeText() const {
    if (isOpen()) return {};
    if (unsupported_) return text("此设备不支持选择物体。");
    return state_.notice() ? noticeMessage(*state_.notice()) : QString();
}

QString ObjectMaskController::noticeMessage(ObjectSelectState::Notice notice) const {
    switch (notice) {
        case ObjectSelectState::Notice::NothingFound: return text("这里没有找到清楚的物体。换个地方点，或拖一个框把它圈进去。");
        case ObjectSelectState::Notice::EdgesNotRefined: return text("这次的边缘没有修细，可以用画笔修整。");
        case ObjectSelectState::Notice::PhotoChanged: return text("照片设置已变化，请重新选择物体。");
        case ObjectSelectState::Notice::TooManyPoints: return text("点已经够多了。先按「完成」，再用画笔修改。");
        case ObjectSelectState::Notice::Failed: return text("选择物体失败，请重试。");
        case ObjectSelectState::Notice::Unsupported: return text("此设备不支持选择物体。");
        case ObjectSelectState::Notice::DeviceMissing: return text("所选 AI 显卡不可用，请重新选择。");
        case ObjectSelectState::Notice::MaskTooLarge: return text("物体轮廓太复杂，蒙版超出大小上限。");
        case ObjectSelectState::Notice::OutOfMemory: return text("可用内存不够。请关掉一些应用后再试。");
        case ObjectSelectState::Notice::StackFull: return text("蒙版数据已达上限，请先删除不用的蒙版。");
    }
    return {};
}

QString ObjectMaskController::downloadNoticeMessage() const {
    switch (downloadNotice_) {
        case DownloadNotice::None: return {};
        case DownloadNotice::Interrupted: return text("下载没有完成。请检查网络后再试。");
        case DownloadNotice::Unavailable: return text("暂时下载不到识别模型。请稍后再试，或更新 RawLab。");
        case DownloadNotice::Damaged: return text("下载的文件不完整，已删除。请重新下载。");
        case DownloadNotice::NoSpace:
            return text("存储空间不够，需要约 {0} MB 可用空间。", {QString::number(std::max(1, requiredMegabytes_))});
        case DownloadNotice::NotSaved: return text("无法保存识别模型。请检查存储空间后再试。");
    }
    return {};
}

ObjectMaskController::DownloadNotice ObjectMaskController::mapDownloadError(AiModelErrorCode code) noexcept {
    switch (code) {
        case AiModelErrorCode::NetworkUnavailable:
        case AiModelErrorCode::NetworkTimeout:
            return DownloadNotice::Interrupted;
        case AiModelErrorCode::HttpStatus:
        case AiModelErrorCode::InsecureUrl:
        case AiModelErrorCode::InvalidCatalog:
            return DownloadNotice::Unavailable;
        case AiModelErrorCode::ArchiveSizeMismatch:
        case AiModelErrorCode::ArchiveDigestMismatch:
        case AiModelErrorCode::UnsafeArchive:
        case AiModelErrorCode::PackageVerificationFailed:
            return DownloadNotice::Damaged;
        case AiModelErrorCode::InsufficientDiskSpace:
            return DownloadNotice::NoSpace;
        default:
            return DownloadNotice::NotSaved;
    }
}

}  // namespace rawlab
