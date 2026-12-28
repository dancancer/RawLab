#include "AiExportPreparer.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

namespace rawlab {

QString aiDevicePreferencePath(const QString& dataDir) {
    return QDir(dataDir).filePath(QStringLiteral("ai-denoise.json"));
}

QString loadAiDevicePreference(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("device_id")).toString();
}

AiSessionConfig makeAiSessionConfig(const std::optional<AiModelLocation>& model, const QString& deviceId) {
    const QString base = qEnvironmentVariable("XDG_CACHE_HOME");
    const QDir cacheRoot(QDir::isAbsolutePath(base) ? base : QDir::home().filePath(QStringLiteral(".cache")));
    AiSessionConfig config;
    config.enabled = model.has_value();
    config.modelDirectory = model ? model->directory.toStdString() : std::string();
    config.cacheDirectory = cacheRoot.filePath(QStringLiteral("RawLab/DualDn")).toStdString();
    config.deviceId = deviceId.toStdString();
    return config;
}

AiExportPreparer::AiExportPreparer(
    std::shared_ptr<AiDenoiseCore> core,
    std::shared_ptr<AiModelStore> store,
    QString preferencePath
) : core_(std::move(core)), store_(std::move(store)), preferencePath_(std::move(preferencePath)) {}

AiDenoiseState AiExportPreparer::prepare(
    const std::string& photoPath,
    const std::string& editStateJson,
    const std::string& lensDatabasePath,
    const AiPrepareProgress& progress,
    AiSessionConfig& outConfig
) {
    if (!availability_) {
        const AiCapability capability = core_->probe();
        const std::optional<AiModelLocation> model = store_->resolve();
        availability_ = reduceAiDenoiseState(AiProbing{}, ai_event::Probed{
            capability.built, capability.hardware, model.has_value(), capability.inventory.error
        });
        config_ = makeAiSessionConfig(model, loadAiDevicePreference(preferencePath_));
    }
    if (!aiModelUsable(*availability_)) return *availability_;

    const AiPrepareResult result = core_->prepare({photoPath, editStateJson, lensDatabasePath, config_}, progress);
    switch (result.status) {
        case AiPrepareResult::Status::Ready:
            outConfig = config_;
            return AiReady{AiReady::Photo::Applied};
        case AiPrepareResult::Status::Cancelled:
            return AiReady{AiReady::Photo::Cancelled};
        case AiPrepareResult::Status::Failed:
            break;
    }
    return AiFailed{AiFailed::Stage::Prepare, result.error, {}};
}

}  // namespace rawlab
