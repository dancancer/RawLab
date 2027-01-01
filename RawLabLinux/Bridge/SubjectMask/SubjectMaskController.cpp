#include "SubjectMaskController.h"
#include "../AiDenoise/AiExportPreparer.h"
#include "../DevelopController.h"
#include "../ObjectMask/ObjectSelection.h"

#include <QDir>

namespace rawlab {

SubjectMaskServices SubjectMaskServices::production() {
    SubjectMaskServices services;
    services.core = makeNativeSubjectMaskCore();
    services.descriptors = SubjectMaskModels::bundledDescriptors();
    return services;
}

SubjectMaskController::SubjectMaskController(LocalToolsController* tools, DevelopController* owner)
    : tools_(tools), owner_(owner), state_(SubjectMaskHost{
          [this] { return tools_->subjectPhoto(); },
          [this] {
              return tools_->subjectReady() && !tools_->objectOpen() &&
                     tools_->layerCount() < static_cast<int>(kLocalMaskMaxLayers);
          },
          [this] { return tools_->subjectReady() && tools_->subjectHandsFree() && !dialogOpen_; },
          [this](SubjectMaskLevel limit, const SubjectMaskCancel& cancel) { startDetect(limit, cancel); },
          [this](SubjectMaskLevel level, const SubjectMaskCancel& cancel) { startDownload(level, cancel); },
          [this](SubjectMaskLevel level) { return models()->downloadBytes(level); },
          [this](const std::shared_ptr<const RasterMaskParams>& raster, SubjectMaskTarget target) {
              const bool background = (target == SubjectMaskTarget::Background);
              if (!tools_->addSubjectLayer(
                      raster,
                      background ? QStringLiteral("背景") : QStringLiteral("主体"),
                      background ? QStringLiteral("选择背景") : QStringLiteral("选择主体"),
                      background)) {
                  return false;
              }
              // 按过 Esc 或看过分屏对比后，面板还开着，蒙版工具却关了，选好也看不到、画不了。
              if (panelOpen_) tools_->setActiveTool(LocalToolsController::ToolLocalMasks);
              return true;
          },
          [this] { settle(); }
      }) {
    // 拖动滑块或对话框没有结束时先不写入，否则会和那次调整合成一步撤销，或者打断它。
    writeTimer_.setInterval(100);
    connect(&writeTimer_, &QTimer::timeout, this, [this] { state_.tryWrite(); });
    connect(owner, &DevelopController::adjustmentsChanged, this, &SubjectMaskController::sync);
    connect(owner, &DevelopController::photoStateChanged, this, &SubjectMaskController::sync);
    connect(owner, &DevelopController::frameInfoChanged, this, &SubjectMaskController::changed);
    connect(owner, &DevelopController::exportStateChanged, this, &SubjectMaskController::changed);
    connect(owner, &DevelopController::geometryUiChanged, this, &SubjectMaskController::changed);
    connect(owner, &DevelopController::comparingBeforeChanged, this, &SubjectMaskController::changed);
    connect(tools, &LocalToolsController::uiStateChanged, this, &SubjectMaskController::changed);
    connect(owner->loupe(), &LoupeController::splitCompareChanged, this, &SubjectMaskController::changed);
    connect(owner->workflow(), &WorkflowController::batchExportChanged, this, &SubjectMaskController::changed);
    connect(owner->agent(), &AgentController::stateChanged, this, &SubjectMaskController::changed);
    state_.sync(tools_->maskStack());
}

SubjectMaskController::~SubjectMaskController() {
    if (cancel_) cancel_->store(true, std::memory_order_release);
    queue_.reset();
}

void SubjectMaskController::setServices(SubjectMaskServices services) {
    services_ = std::move(services);
    models_.reset();
}

const SubjectMaskServices& SubjectMaskController::services() {
    if (!services_) services_ = SubjectMaskServices::production();
    return *services_;
}

std::shared_ptr<SubjectMaskModels> SubjectMaskController::models() {
    const QString root = QDir(owner_->dataDir()).filePath(QStringLiteral("AI/SubjectMask"));
    if (!models_ || root != modelsRoot_) {
        modelsRoot_ = root;
        models_ = std::make_shared<SubjectMaskModels>(root, services().descriptors, services().download);
    }
    return models_;
}

AiTaskQueue& SubjectMaskController::queue() {
    if (!queue_) queue_ = std::make_unique<AiTaskQueue>();
    return *queue_;
}

void SubjectMaskController::sync() {
    state_.sync(tools_->maskStack());
    settle();
}

void SubjectMaskController::settle() {
    if (!state_.waitingToWrite()) writeTimer_.stop();
    else if (!writeTimer_.isActive()) writeTimer_.start();
    emit changed();
}

void SubjectMaskController::startDetect(SubjectMaskLevel limit, const SubjectMaskCancel& cancel) {
    cancel_ = cancel;
    SubjectMaskRequest request = tools_->subjectRequest();
    request.limit = limit;
    request.cancelled = cancel;
    queue().post([this, request = std::move(request), models = models(), core = services().core,
                  preference = aiDevicePreferencePath(owner_->dataDir())]() mutable {
        SubjectMaskDetection found;
        found.outcome = SubjectMaskOutcome::Cancelled;
        if (!request.isCancelled()) {
            request.lensDatabasePath = DevelopWorker::discoverLensDatabasePath();
            request.modelDirectories = models->directories();
            request.deviceId = loadAiDevicePreference(preference).toStdString();
            found = core->detect(request);
        }
        QMetaObject::invokeMethod(this, [this, cancel = request.cancelled, found = std::move(found)] {
            // 降到低一档后成功也会有内容：高一档真有毛病时，要在记录里看得到。
            if (!found.message.isEmpty()) qWarning("Select subject: %s", qPrintable(found.message));
            state_.finishDetect(cancel, found);
            settle();
        }, Qt::QueuedConnection);
    });
}

void SubjectMaskController::startDownload(SubjectMaskLevel level, const SubjectMaskCancel& cancel) {
    cancel_ = cancel;
    queue().post([this, level, cancel, models = models()] {
        const AiModelResult result = models->download(level, *cancel, [&](AiModelInstallStage stage, uint64_t completed, uint64_t) {
            QMetaObject::invokeMethod(this, [this, cancel, stage, completed] {
                state_.reportDownload(cancel, stage, completed);
            }, Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(this, [this, cancel, result, bytes = models->usedBytes()] {
            if (result && result->code != AiModelErrorCode::Cancelled) {
                qWarning("Subject model download failed (%d): %s", static_cast<int>(result->code), qPrintable(result->detail));
            }
            modelBytes_ = bytes;
            state_.finishDownload(cancel, result);
            settle();
        }, Qt::QueuedConnection);
    });
}

void SubjectMaskController::refreshModels() {
    removeFailed_ = false;
    postModelTask(false);
}

void SubjectMaskController::removeModels() {
    if (!canRemoveModels()) return;
    removing_ = true;
    postModelTask(true);
    emit changed();
}

void SubjectMaskController::postModelTask(bool remove) {
    queue().post([this, remove, models = models()] {
        const bool failed = remove && models->remove();
        QMetaObject::invokeMethod(this, [this, remove, failed, bytes = models->usedBytes()] {
            modelBytes_ = bytes;
            if (remove) {
                removing_ = false;
                removeFailed_ = failed;
            }
            emit changed();
        }, Qt::QueuedConnection);
    });
}

QString SubjectMaskController::text(const char* key, const QStringList& values) const {
    QString out = owner_->trKey(QString::fromUtf8(key));
    for (qsizetype i = 0; i < values.size(); ++i) out.replace(QStringLiteral("{%1}").arg(i), values.at(i));
    return out;
}

QString SubjectMaskController::progressText() const {
    switch (state_.phase()) {
        case SubjectMaskPhase::Idle: return {};
        case SubjectMaskPhase::Detecting: return text("正在识别主体…");
        case SubjectMaskPhase::Downloading:
            return text("正在下载识别模型… {0} / {1} MB",
                        {QString::number(state_.doneMegabytes()), QString::number(state_.totalMegabytes())});
        case SubjectMaskPhase::Installing: return text("正在检查并安装识别模型…");
        case SubjectMaskPhase::NeedsModel: break;
    }
    const uint64_t bytes = models_ ? models_->downloadBytes(state_.missingLevel()) : 0u;
    const QString need = text("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。",
                              {text("选择主体"), QString::number(SubjectMaskState::megabytes(bytes))});
    // 更细的一档这次放不下，才会要求下载小一档的；先说原因，用户可以选择腾出内存。
    return state_.levelLowered() ? text("可用内存不够。请关掉一些应用后再试。") + QLatin1Char('\n') + need : need;
}

double SubjectMaskController::progress() const noexcept {
    if (state_.phase() != SubjectMaskPhase::Downloading || state_.totalMegabytes() == 0) return -1.0;
    return static_cast<double>(state_.doneMegabytes()) / state_.totalMegabytes();
}

QString SubjectMaskController::noticeText() const {
    switch (state_.notice()) {
        case SubjectMaskNotice::None: break;
        case SubjectMaskNotice::Outdated:
            return text(selectsOnlyObjects(tools_->maskStack()) ? "照片设置已变化，请重新选择物体。"
                                                                : "照片设置已变化，请重新选择主体。");
        case SubjectMaskNotice::NoSubject: return text("没有找到明显的主体。");
        case SubjectMaskNotice::Unsupported: return text("此设备不支持选择主体。");
        case SubjectMaskNotice::DeviceMissing: return text("所选 AI 显卡不可用，请重新选择。");
        case SubjectMaskNotice::OutOfMemory: return text("可用内存不够。请关掉一些应用后再试。");
        case SubjectMaskNotice::TooComplex: return text("主体轮廓太复杂，蒙版超出大小上限。");
        case SubjectMaskNotice::StackFull: return text("蒙版数据已达上限，请先删除不用的蒙版。");
        case SubjectMaskNotice::Failed: return text("选择主体失败，请重试。");
        case SubjectMaskNotice::DownloadInterrupted: return text("下载没有完成。请检查网络后再试。");
        case SubjectMaskNotice::DownloadUnavailable: return text("暂时下载不到识别模型。请稍后再试，或更新 RawLab。");
        case SubjectMaskNotice::DownloadDamaged: return text("下载的文件不完整，已删除。请重新下载。");
        case SubjectMaskNotice::DownloadNoSpace:
            return text("存储空间不够，需要约 {0} MB 可用空间。", {QString::number(state_.requiredMegabytes())});
        case SubjectMaskNotice::DownloadNotSaved: return text("无法保存识别模型。请检查存储空间后再试。");
    }
    return {};
}

QString SubjectMaskController::modelsText() const {
    return modelBytes_ == 0u ? QString() : QStringLiteral("%1 MB").arg(std::max(1, SubjectMaskState::megabytes(modelBytes_)));
}

bool SubjectMaskController::canRemoveModels() const noexcept {
    return modelBytes_ > 0u && !removing_ && (idle() || needsModel());
}

QString SubjectMaskController::removeConfirmText() const {
    return text("将释放约 {0}。下次选择主体时需要重新下载。", {modelsText()});
}

}  // namespace rawlab
