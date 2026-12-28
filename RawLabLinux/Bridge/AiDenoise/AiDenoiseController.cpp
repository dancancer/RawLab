#include "AiDenoiseController.h"
#include "AiModelCatalog.h"
#include "../DevelopController.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QSaveFile>

#include <algorithm>

namespace rawlab {
namespace {

struct LicenseInfo {
    const char* title;
    const char* url;
    const char* fileName;
    const char* summary;  // 模型尚未安装时显示，与 Mac 相同
};

constexpr std::array<LicenseInfo, 3> kLicenses{{
    {"Ansel Denoise (GPL-3.0)", "https://www.gnu.org/licenses/gpl-3.0.html", "Ansel-LICENSE.txt",
     "GNU General Public License v3.0 (GPL-3.0)\n"
     "Ansel MSUNet Denoise model weights and architecture.\n"
     "Full license: https://www.gnu.org/licenses/gpl-3.0.html"},
    {"NAFNet (MIT)", "https://github.com/megvii-research/NAFNet", "NAFNet-LICENSE.txt",
     "MIT License\n"
     "Copyright (c) 2022 megvii-model (NAFNet)\n"
     "Source: https://github.com/megvii-research/NAFNet"},
    {"DualDn (CC BY-NC 4.0)", "https://creativecommons.org/licenses/by-nc/4.0/", "DualDn-LICENSE.txt",
     "Creative Commons Attribution-NonCommercial 4.0 International (CC BY-NC 4.0)\n"
     "Copyright (c) 2024 OpenImagingLab\n"
     "NonCommercial — You may not use the model weights or converted artifacts for commercial purposes.\n"
     "Full license: https://creativecommons.org/licenses/by-nc/4.0/"},
}};

void saveDevicePreference(const QString& path, const QString& deviceId) {
    (void)QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("device_id"), deviceId}}).toJson());
    (void)file.commit();
}

QString megabytes(uint64_t bytes) {
    return QString::number(std::max<uint64_t>(1u, (bytes + 500000u) / 1000000u));
}

QString firstDeviceError(const AiDeviceInventory& inventory) {
    // 具体显卡的报错会告诉用户该怎么处理，比总的说明更有用。
    for (const AiDevice& device : inventory.devices) {
        if (!device.error.isEmpty()) return QStringLiteral("%1: %2").arg(device.name, device.error);
    }
    return inventory.error;
}

}  // namespace

AiDenoiseServices AiDenoiseServices::production() {
    AiDenoiseServices services;
    services.core = makeNativeAiDenoiseCore();
    services.descriptor = bundledAiModelDescriptor();
    services.overrideDirectory = qEnvironmentVariable("RAWLAB_AI_MODEL_OVERRIDE");
    return services;
}

AiDenoiseController::AiDenoiseController(DevelopController* owner)
    : QObject(owner), owner_(owner), services_(AiDenoiseServices::production()),
      queue_(std::make_unique<AiTaskQueue>()) {
    debounce_.setSingleShot(true);
    connect(&debounce_, &QTimer::timeout, this, &AiDenoiseController::startPrepare);
    connect(owner, &DevelopController::adjustmentsChanged, this, &AiDenoiseController::changed);
    connect(owner, &DevelopController::photoStateChanged, this, &AiDenoiseController::changed);
    connect(owner, &DevelopController::busyChanged, this, &AiDenoiseController::changed);
    connect(owner, &DevelopController::exportStateChanged, this, &AiDenoiseController::changed);
    connect(owner, &DevelopController::geometryUiChanged, this, &AiDenoiseController::changed);
    connect(owner->workflow(), &WorkflowController::batchExportChanged, this, &AiDenoiseController::changed);
    rebuildStore();
}

AiDenoiseController::~AiDenoiseController() {
    cancelModelTask();
    stopPrepare();
    queue_.reset();
}

void AiDenoiseController::setServices(AiDenoiseServices services) {
    services_ = std::move(services);
    rebuildStore();
}

void AiDenoiseController::setDataDir(const QString& dataDir) {
    if (dataDir == dataDir_) return;
    dataDir_ = dataDir;
    deviceId_.clear();
    deviceKnown_ = false;
    rebuildStore();
}

void AiDenoiseController::rebuildStore() {
    cancelModelTask();
    modelCancel_.reset();
    resetPhotoTask();
    store_ = std::make_shared<AiModelStore>(
        QDir(dataDir_).filePath(QStringLiteral("AI/DualDn")),
        services_.descriptor, services_.overrideDirectory, services_.download
    );
    model_ = {};
    state_ = AiProbing{};
    emit changed();
    if (probeRequested_) startProbe();
}

void AiDenoiseController::dispatch(const AiDenoiseEvent& event) {
    state_ = reduceAiDenoiseState(state_, event);
    emit changed();
}

QString AiDenoiseController::text(const char* key) const {
    return owner_->trKey(QString::fromUtf8(key));
}

QString AiDenoiseController::text(const char* key, const QStringList& values) const {
    QString out = text(key);
    for (qsizetype i = 0; i < values.size(); ++i) {
        out.replace(QStringLiteral("{%1}").arg(i), values.at(i));
    }
    return out;
}

AiDenoiseController::ModelSnapshot AiDenoiseController::readModel(const AiModelStore& store) {
    ModelSnapshot snapshot;
    snapshot.location = store.resolve();
    if (!snapshot.location) return snapshot;
    for (size_t i = 0u; i < kLicenses.size(); ++i) {
        QFile file(QDir(snapshot.location->directory).filePath(QLatin1String(kLicenses[i].fileName)));
        if (file.open(QIODevice::ReadOnly)) snapshot.licenseTexts[i] = QString::fromUtf8(file.read(256 * 1024));
    }
    return snapshot;
}

void AiDenoiseController::activate() {
    // 没有可用显卡时，打开面板就重新检测一次，插上显卡或装好驱动后不用重启应用。
    if (probeRequested_ && !std::holds_alternative<AiNoHardware>(state_)) return;
    probeRequested_ = true;
    startProbe();
}

void AiDenoiseController::refreshDevices() {
    if (!canSelectDevice()) return;
    probeRequested_ = true;
    startProbe();
}

void AiDenoiseController::startProbe() {
    const uint64_t id = ++probeId_;
    queue_->post([this, id, core = services_.core, store = store_, preference = aiDevicePreferencePath(dataDir_)] {
        AiCapability capability = core->probe();
        ModelSnapshot snapshot = readModel(*store);
        const QString device = loadAiDevicePreference(preference);
        QMetaObject::invokeMethod(this, [this, id, capability = std::move(capability), snapshot = std::move(snapshot), device] {
            if (id != probeId_) return;
            capability_ = capability;
            model_ = snapshot;
            deviceId_ = device;
            deviceKnown_ = true;
            dispatch(ai_event::Probed{
                capability_.built, capability_.hardware, model_.location.has_value(), firstDeviceError(capability_.inventory)
            });
            resumePhoto();
        }, Qt::QueuedConnection);
    });
}

// 模型或显卡刚可用时，已启用 AI 的照片自动继续处理，不用再点一次。
void AiDenoiseController::resumePhoto() {
    if (previewBlocked() && aiModelUsable(state_)) owner_->scheduleRender(false);
}

void AiDenoiseController::selectDevice(const QString& deviceId) {
    if (!canSelectDevice() || (deviceKnown_ && deviceId == deviceId_)) return;
    deviceId_ = deviceId;
    deviceKnown_ = true;
    queue_->post([path = aiDevicePreferencePath(dataDir_), deviceId] { saveDevicePreference(path, deviceId); });
    emit deviceSelected();
    emit changed();
    if (active()) {
        requestPhoto();
        owner_->scheduleRender(false);
    }
}

void AiDenoiseController::downloadModel() {
    if (canInstall()) startInstall({});
}

void AiDenoiseController::importModel(const QUrl& archive) {
    if (canInstall() && archive.isLocalFile()) startInstall(archive.toLocalFile());
}

void AiDenoiseController::startInstall(const QString& archivePath) {
    const bool imported = !archivePath.isEmpty();
    lastInstallImported_ = imported;
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    modelCancel_ = cancel;
    dispatch(ai_event::InstallStarted{!imported, services_.descriptor->archiveBytes});
    queue_->post([this, cancel, imported, archivePath, store = store_] {
        const auto onStage = [this, cancel](AiModelInstallStage stage, uint64_t completed, uint64_t total) {
            QMetaObject::invokeMethod(this, [this, cancel, stage, completed, total] {
                if (modelCancel_ != cancel) return;
                switch (stage) {
                    case AiModelInstallStage::Downloading: dispatch(ai_event::DownloadProgress{completed, total}); break;
                    case AiModelInstallStage::Verifying: dispatch(ai_event::ArchiveVerifying{}); break;
                    case AiModelInstallStage::Installing: dispatch(ai_event::PackageInstalling{}); break;
                }
            }, Qt::QueuedConnection);
        };
        const AiModelResult result = imported
            ? store->importArchive(archivePath, *cancel, onStage)
            : store->downloadAndInstall(*cancel, onStage);
        ModelSnapshot snapshot = readModel(*store);
        QMetaObject::invokeMethod(this, [this, cancel, imported, result, snapshot = std::move(snapshot)] {
            if (modelCancel_ != cancel) return;
            modelCancel_.reset();
            finishInstall(result, snapshot, imported);
        }, Qt::QueuedConnection);
    });
}

void AiDenoiseController::finishInstall(const AiModelResult& result, ModelSnapshot snapshot, bool imported) {
    model_ = std::move(snapshot);
    if (model_.location) {
        // 取消到达时安装可能已经完成，以磁盘上的实际结果为准。
        dispatch(ai_event::ModelInstalled{});
        resumePhoto();
    } else if (result && result->code != AiModelErrorCode::Cancelled) {
        dispatch(ai_event::ModelTaskFailed{AiFailed::Stage::Install, errorText(*result, imported), result->detail});
    } else {
        dispatch(ai_event::ModelMissing{true});
    }
}

void AiDenoiseController::cancelModelTask() {
    if (modelCancel_) modelCancel_->store(true, std::memory_order_release);
}

void AiDenoiseController::removeModel() {
    if (!canRemove()) return;
    const auto token = std::make_shared<std::atomic<bool>>(false);
    modelCancel_ = token;
    emit changed();
    queue_->post([this, token, store = store_] {
        const AiModelResult result = store->removeDownloaded();
        ModelSnapshot snapshot = readModel(*store);
        QMetaObject::invokeMethod(this, [this, token, result, snapshot = std::move(snapshot)] {
            if (modelCancel_ != token) return;
            modelCancel_.reset();
            model_ = snapshot;
            requestedIdentity_.reset();
            if (result) {
                dispatch(ai_event::ModelTaskFailed{AiFailed::Stage::Remove, errorText(*result, false), result->detail});
            } else {
                dispatch(ai_event::ModelMissing{});
            }
        }, Qt::QueuedConnection);
    });
}

bool AiDenoiseController::working() const noexcept {
    return std::holds_alternative<AiProbing>(state_) || aiModelTaskRunning(state_) ||
           std::holds_alternative<AiPreparing>(state_);
}

double AiDenoiseController::progress() const noexcept {
    const auto fraction = [](uint64_t completed, uint64_t total) {
        return total > 0u ? std::min(1.0, static_cast<double>(completed) / static_cast<double>(total)) : -1.0;
    };
    if (const auto* download = std::get_if<AiDownloading>(&state_)) return fraction(download->completed, download->total);
    if (const auto* prepare = std::get_if<AiPreparing>(&state_)) return fraction(prepare->completed, prepare->total);
    return -1.0;
}

bool AiDenoiseController::canInstall() const noexcept {
    const auto* failure = std::get_if<AiFailed>(&state_);
    return services_.descriptor && !modelCancel_ &&
           (std::holds_alternative<AiNoModel>(state_) || (failure && failure->stage == AiFailed::Stage::Install));
}

QString AiDenoiseController::installActionText() const {
    // 选错导入文件后，这个按钮会改为联网下载，写成“重试”会让人以为是重新导入。
    return text(failed() && !lastInstallImported_ ? "重试" : "下载模型");
}

bool AiDenoiseController::canRemove() const {
    return !modelCancel_ && !working() && model_.location &&
           model_.location->source == AiModelLocation::Source::Downloaded &&
           !owner_->busy() && !owner_->exporting() && !owner_->workflow()->batchExportRunning();
}

QString AiDenoiseController::removeConfirmText() const {
    return services_.descriptor
        ? text("删除后将释放约 {0} MB 磁盘空间，需要时可重新下载。", {megabytes(services_.descriptor->unpackedBytes)}) : QString();
}

QString AiDenoiseController::modelArchiveName() const {
    return services_.descriptor ? services_.descriptor->archiveName : QString();
}

QString AiDenoiseController::modelUrl() const {
    return services_.descriptor ? services_.descriptor->url.toString() : QString();
}

QVariantList AiDenoiseController::licenses() const {
    QVariantList out;
    for (size_t i = 0u; i < kLicenses.size(); ++i) {
        const QString& installed = model_.licenseTexts[i];
        out.append(QVariantMap{
            {QStringLiteral("title"), QString::fromUtf8(kLicenses[i].title)},
            {QStringLiteral("url"), QString::fromUtf8(kLicenses[i].url)},
            {QStringLiteral("text"), installed.isEmpty() ? QString::fromUtf8(kLicenses[i].summary) : installed}
        });
    }
    return out;
}

QUrl AiDenoiseController::licenseDirectory() const {
    return model_.location ? QUrl::fromLocalFile(model_.location->directory) : QUrl();
}

QVariantList AiDenoiseController::devices() const {
    QVariantList out;
    const auto append = [&out](const QString& id, const QString& name, const QString& error, bool available) {
        out.append(QVariantMap{
            {QStringLiteral("id"), id}, {QStringLiteral("name"), name},
            {QStringLiteral("error"), error}, {QStringLiteral("available"), available}
        });
    };
    if (capability_.inventory.devices.empty()) return out;
    const auto& found = capability_.inventory.devices;
    append({}, text("自动选择显卡"), {},
           std::any_of(found.begin(), found.end(), [](const AiDevice& device) { return device.available; }));
    bool selectedListed = deviceId_.isEmpty();
    for (const AiDevice& device : found) {
        append(device.id, device.name, device.error, device.available);
        selectedListed = selectedListed || device.id == deviceId_;
    }
    if (!selectedListed) append(deviceId_, deviceId_, text("所选 AI 显卡不可用，请重新选择。"), false);
    return out;
}

bool AiDenoiseController::canSelectDevice() const noexcept {
    return !working() && !modelCancel_ && !owner_->exporting() && !owner_->workflow()->batchExportRunning();
}

QString AiDenoiseController::availabilityText(const AiDenoiseState& state) const {
    if (std::holds_alternative<AiProbing>(state)) return text("正在检测 AI 降噪…");
    if (std::holds_alternative<AiUnavailableBuild>(state)) return text("此版本未包含 AI 降噪功能。");
    if (std::holds_alternative<AiNoHardware>(state)) return text("AI 降噪需要支持 Vulkan 的硬件显卡。");
    if (const auto* missing = std::get_if<AiNoModel>(&state)) {
        if (!services_.descriptor) return text("此构建未安装 AI 降噪模型。");
        return missing->downloadCancelled
            ? text("已取消下载 AI 降噪模型。")
            : text("尚未下载 AI 降噪模型（约 {0} MB）。", {megabytes(services_.descriptor->archiveBytes)});
    }
    return {};
}

QString AiDenoiseController::modelStatusText() const {
    if (const QString unavailable = availabilityText(state_); !unavailable.isEmpty()) return unavailable;
    if (const auto* download = std::get_if<AiDownloading>(&state_)) {
        return text("正在下载 AI 降噪模型… {0} / {1} MB",
                    {QString::number((download->completed + 500000u) / 1000000u), megabytes(download->total)});
    }
    if (std::holds_alternative<AiVerifying>(state_)) return text("正在校验 AI 降噪模型…");
    if (std::holds_alternative<AiInstalling>(state_)) return text("正在安装 AI 降噪模型…");
    if (const auto* failure = std::get_if<AiFailed>(&state_); failure && failure->stage != AiFailed::Stage::Prepare) {
        return failure->message;
    }
    if (model_.location && model_.location->source == AiModelLocation::Source::Override) {
        return text("正在使用 RAWLAB_AI_MODEL_OVERRIDE 指定的模型目录。");
    }
    return services_.descriptor
        ? text("已下载 AI 降噪模型（约 {0} MB）。", {megabytes(services_.descriptor->unpackedBytes)}) : QString();
}

QString AiDenoiseController::detailText() const {
    if (const auto* hardware = std::get_if<AiNoHardware>(&state_)) return hardware->reason;
    if (const auto* failure = std::get_if<AiFailed>(&state_)) return failure->detail;
    return {};
}

QString AiDenoiseController::errorText(const AiModelError& error, bool imported) const {
    switch (error.code) {
        case AiModelErrorCode::InsecureUrl: return text("模型下载地址不安全，已阻止下载。");
        case AiModelErrorCode::NetworkUnavailable: return text("无法连接网络，请检查网络后重试。");
        case AiModelErrorCode::NetworkTimeout: return text("下载超时，请检查网络后重试。");
        case AiModelErrorCode::HttpStatus:
            return error.httpStatus == 404
                ? text("服务器上暂未找到模型文件（HTTP 404），请稍后重试或更新应用。")
                : text("下载失败（HTTP {0}），请稍后重试。", {QString::number(error.httpStatus)});
        case AiModelErrorCode::InsufficientDiskSpace:
            return text("磁盘可用空间不足，至少需要约 {0} MB。", {megabytes(error.requiredBytes)});
        case AiModelErrorCode::DiskFull: return text("磁盘可用空间不足，请清理空间后重试。");
        case AiModelErrorCode::ArchiveSizeMismatch:
        case AiModelErrorCode::ArchiveDigestMismatch:
            if (imported) return text("所选文件不是此版本需要的模型包，请选择 {0}。", {modelArchiveName()});
            return error.code == AiModelErrorCode::ArchiveSizeMismatch
                ? text("下载的模型文件大小与校验信息不符，已清除临时文件，请重试。")
                : text("下载的模型文件校验失败，已清除临时文件，请重试。");
        case AiModelErrorCode::UnsafeArchive:
        case AiModelErrorCode::PackageVerificationFailed:
            return text("模型压缩包校验失败，已清除临时文件，请重试。");
        case AiModelErrorCode::RemoveFailed: return text("无法删除已下载的模型文件，请重试。");
        case AiModelErrorCode::InvalidCatalog:
        case AiModelErrorCode::Cancelled:
        case AiModelErrorCode::FileSystem: break;
    }
    return text("下载或安装模型失败，请重试。");
}

QString AiDenoiseController::phaseText(int preparePhase) const {
    switch (preparePhase) {
        case 2: return text("正在处理 RAW 噪声");
        case 3: return text("正在处理颜色噪声");
        case 4: return text("正在保存 AI 结果");
        default: return text("正在准备 AI 降噪");
    }
}

AiSessionConfig AiDenoiseController::sessionConfig() const {
    AiSessionConfig config = makeAiSessionConfig(model_.location, deviceId_);
    config.enabled = config.enabled && aiModelUsable(state_);
    return config;
}

std::shared_ptr<AiExportPreparer> AiDenoiseController::makeExportPreparer() const {
    return std::make_shared<AiExportPreparer>(services_.core, store_, aiDevicePreferencePath(dataDir_));
}

QString AiDenoiseController::exportItemText(const AiDenoiseState& state) const {
    if (const auto* preparing = std::get_if<AiPreparing>(&state)) return phaseText(preparing->phase);
    const auto* failure = std::get_if<AiFailed>(&state);
    const QString reason = failure ? text("AI 降噪失败：{0}", {failure->message}) : availabilityText(state);
    return reason.isEmpty() ? reason : reason + QLatin1Char('\n') + text("可以打开这张照片，关闭 AI 降噪后再导出。");
}

}  // namespace rawlab
