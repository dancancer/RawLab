#include "ObjectMaskModel.h"
#include "../AiDenoise/AiModelCatalog.h"
#include "sony2fuji_object_mask.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <unistd.h>

namespace rawlab {
namespace {

AiModelDownloadOptions withResume(AiModelDownloadOptions options) noexcept {
    options.resume = true;
    return options;
}

// 只有核心明确报出清单/成员摘要或结构不符时才认定坏包并删除；临时 I/O、文件忙、权限受限等必须保留文件。
bool isConfirmedPackageDamage(sony2fuji_status status, const QByteArray& errorJson) {
    if (status != SONY2FUJI_STATUS_INVALID_ARGUMENT) return false;
    const QJsonObject err = QJsonDocument::fromJson(errorJson).object();
    if (err.value(QStringLiteral("reason")).toString() != QStringLiteral("ai_model_error")) {
        return false;
    }
    const QString msg = err.value(QStringLiteral("message")).toString();
    return msg.startsWith(QStringLiteral("File SHA-256 mismatch")) ||
           msg.startsWith(QStringLiteral("File size mismatch")) ||
           msg.startsWith(QStringLiteral("Missing expected items")) ||
           msg.startsWith(QStringLiteral("Unexpected item in package")) ||
           msg.startsWith(QStringLiteral("Duplicate item in package")) ||
           msg.startsWith(QStringLiteral("Package contains symlink")) ||
           msg.startsWith(QStringLiteral("Expected directory at")) ||
           msg.startsWith(QStringLiteral("Expected regular file at")) ||
           msg.startsWith(QStringLiteral("File has multiple hard links")) ||
           msg == QStringLiteral("Package directory missing or invalid");
}

}  // namespace

ObjectMaskModel::Status ObjectMaskModel::classifyVerifyFailure(sony2fuji_status status, const QByteArray& errorJson) {
    if (status == SONY2FUJI_STATUS_OUT_OF_MEMORY) return Status::OutOfMemory;
    return isConfirmedPackageDamage(status, errorJson) ? Status::Damaged : Status::Failed;
}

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
    const QFileInfo dirInfo(packageDir);
    const bool dirExists = dirInfo.exists() || dirInfo.isSymLink();
    if (!dirExists) {
        verified_ = false;
        return {Status::Missing, {}};
    }
    if (dirInfo.isDir() && !dirInfo.isSymLink() &&
        ::access(QFile::encodeName(packageDir).constData(), R_OK | X_OK) != 0) {
        qWarning("Object mask package directory unreadable (%s), keeping files", qPrintable(packageDir));
        verified_ = false;
        return {Status::Failed, {}};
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
    verified_ = false;
    if (!QFileInfo::exists(packageDir) && !QFileInfo(packageDir).isSymLink()) {
        return {Status::Missing, {}};
    }
    const QByteArray errBytes = error.bytes();
    const Status failure = classifyVerifyFailure(status, errBytes);
    if (failure != Status::Damaged) {
        qWarning("Object mask package check failed (%s, status=%d), keeping files: %s",
                 qPrintable(packageDir), static_cast<int>(status), qPrintable(QString::fromUtf8(errBytes)));
        return {failure, {}};
    }
    qWarning("Object mask package damaged (%s), removing: %s",
             qPrintable(packageDir), qPrintable(QString::fromUtf8(errBytes)));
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
