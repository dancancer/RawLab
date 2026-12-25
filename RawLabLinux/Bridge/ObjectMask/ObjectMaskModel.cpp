#include "ObjectMaskModel.h"
#include "../AiDenoise/AiModelCatalog.h"
#include "sony2fuji_object_mask.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace rawlab {
namespace {

AiModelDownloadOptions withResume(AiModelDownloadOptions options) noexcept {
    options.resume = true;
    return options;
}

}  // namespace

std::optional<AiModelDescriptor> ObjectMaskModel::bundledDescriptor() {
    const char* key = sony2fuji_object_mask_catalog_key();
    if (key == nullptr) return std::nullopt;
    return bundledAiModelDescriptor(nullptr, key);
}

ObjectMaskModel::ObjectMaskModel(
    const QString& storageRoot,
    std::optional<AiModelDescriptor> descriptor,
    AiModelDownloadOptions options
)
    : storageRoot_(storageRoot),
      store_(storageRoot, std::move(descriptor), QString(), withResume(options)) {}

uint64_t ObjectMaskModel::downloadBytes() const noexcept {
    const auto& desc = store_.descriptor();
    return desc ? desc->archiveBytes : 0u;
}

uint64_t ObjectMaskModel::usedBytes() const {
    return store_.usedBytes();
}

ObjectMaskModel::Resolved ObjectMaskModel::resolveVerified() {
    const auto& desc = store_.descriptor();
    if (!desc) return {Status::Missing, {}};

    std::lock_guard<std::mutex> lock(mutex_);
    const QString packageDir = QDir(storageRoot_).filePath(desc->manifestSha256);
    const bool dirExists = QFileInfo::exists(packageDir) || QFileInfo(packageDir).isSymLink();
    if (!dirExists) {
        verified_ = false;
        return {Status::Missing, {}};
    }

    const auto location = store_.resolve();
    if (verified_ && location) {
        return {Status::Ready, location->directory};
    }

    // 首次使用前（或结构/大小已不符时）做全量逐文件 SHA-256 校验；坏包立刻删除，免得核心反复报错。
    CoreBlob error;
    const sony2fuji_status status = sony2fuji_ai_model_verify_package(
        QFile::encodeName(packageDir).constData(), desc->json.constData(), 1, error.out()
    );
    if (status == SONY2FUJI_STATUS_OK) {
        verified_ = true;
        return {Status::Ready, packageDir};
    }
    qWarning("Object mask package damaged (%s), removing: %s",
             qPrintable(packageDir), qPrintable(QString::fromUtf8(error.bytes())));
    verified_ = false;
    (void)store_.removeDownloaded();
    return {Status::Damaged, {}};
}

AiModelResult ObjectMaskModel::download(
    const std::atomic<bool>& cancelled,
    const AiModelStore::StageCallback& onStage
) {
    AiModelResult result = store_.downloadAndInstall(cancelled, onStage);
    std::lock_guard<std::mutex> lock(mutex_);
    verified_ = !result;  // downloadAndInstall 刚刚用全量校验发布成功
    return result;
}

AiModelResult ObjectMaskModel::remove() {
    std::lock_guard<std::mutex> lock(mutex_);
    verified_ = false;
    return store_.removeDownloaded();
}

}  // namespace rawlab
