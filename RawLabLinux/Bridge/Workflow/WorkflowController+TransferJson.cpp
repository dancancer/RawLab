#include "WorkflowController.h"
#include "../DevelopController.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>

namespace rawlab {
namespace {

constexpr qint64 kMaxTransferJsonBytes = 8LL * 1024LL * 1024LL;

QString resolveLocalFilePath(const QUrl& url) {
    if (url.isLocalFile()) {
        return url.toLocalFile();
    }
    if (url.isValid() && url.scheme().isEmpty()) {
        return url.toString();
    }
    return {};
}

}  // namespace

void WorkflowController::reportTransferNotice(const QString& message, bool isError) {
    transferStatusMessage_ = message;
    emit transferChanged();

    owner_->saveStatusText_ = message;
    owner_->saveError_ = isError;
    if (!message.isEmpty() && owner_->agent_) {
        owner_->agent_->clearStatusNotice();
    }
    if (!message.isEmpty() && !owner_->exporting_ && !owner_->exportStatusMessage_.isEmpty()) {
        owner_->exportStatusMessage_.clear();
        emit owner_->exportStateChanged();
    }
    emit owner_->persistenceChanged();
}

QString WorkflowController::defaultTransferJsonPath() const {
    if (!owner_->hasPhoto() || owner_->currentPath_.isEmpty()) {
        return {};
    }
    const QFileInfo fi(owner_->currentPath_);
    return QDir(fi.absolutePath()).filePath(fi.completeBaseName() + QStringLiteral("-transfer.json"));
}

QUrl WorkflowController::defaultTransferJsonFolderUrl() const {
    if (!owner_->hasPhoto() || owner_->currentPath_.isEmpty()) {
        return {};
    }
    return QUrl::fromLocalFile(QFileInfo(owner_->currentPath_).absolutePath());
}

QUrl WorkflowController::defaultTransferJsonUrl() const {
    const QString path = defaultTransferJsonPath();
    return path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
}

bool WorkflowController::exportTransferJsonToUrl(const QUrl& fileUrl) {
    return exportTransferJsonToPath(resolveLocalFilePath(fileUrl));
}

bool WorkflowController::exportTransferJsonToPath(const QString& filePath) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) {
        return false;
    }
    if (!owner_->hasPhoto()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("请先打开照片")), true);
        return false;
    }
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }

    QJsonObject payload;
    QString err;
    // 导出的文件会发给别人，来源只写照片文件名，不带本机目录和用户名。
    if (!AdjustmentTransferBridge::captureTransferPayload(
            owner_->state_, owner_->catalog_, owner_->isRasterPhoto_,
            AdjustmentTransferBridge::exportSourceFileName(owner_->currentPath_),
            TransferModuleScope::allSelected(), payload, &err)) {
        reportTransferNotice(owner_->trKey(err), true);
        return false;
    }

    const QByteArray bytes = QJsonDocument(payload).toJson(QJsonDocument::Indented);
    // 先写临时文件再原子改名，写入失败时不留半个目标文件。
    QSaveFile save(cleanPath);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }
    if (save.write(bytes) != bytes.size()) {
        save.cancelWriting();
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }
    if (!save.commit()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }

    reportTransferNotice(owner_->trKey(QStringLiteral("调整已保存")), false);
    return true;
}

bool WorkflowController::importTransferJsonFromUrl(const QUrl& fileUrl) {
    return importTransferJsonFromPath(resolveLocalFilePath(fileUrl));
}

bool WorkflowController::importTransferJsonFromPath(const QString& filePath) {
    if (owner_->agent() && owner_->agent()->takeoverLocked()) {
        return false;
    }
    if (!owner_->hasPhoto()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("请先打开照片")), true);
        return false;
    }
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }

    QFile file(cleanPath);
    if (!file.open(QIODevice::ReadOnly)) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }
    if (file.size() > kMaxTransferJsonBytes) {
        reportTransferNotice(owner_->trKey(QStringLiteral("调整参数 JSON 文件过大（上限 8 MB）。")), true);
        return false;
    }
    // 再按上限多读 1 字节，避免非常规文件或并发写入绕过 size() 检查。
    const QByteArray raw = file.read(kMaxTransferJsonBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        reportTransferNotice(owner_->trKey(QStringLiteral("无法读取或写入文件，请检查路径和访问权限。")), true);
        return false;
    }
    if (raw.size() > kMaxTransferJsonBytes) {
        reportTransferNotice(owner_->trKey(QStringLiteral("调整参数 JSON 文件过大（上限 8 MB）。")), true);
        return false;
    }

    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (raw.trimmed().isEmpty() || parseErr.error != QJsonParseError::NoError) {
        reportTransferNotice(owner_->trKey(QStringLiteral("所选文件不是有效的 JSON 文件。")), true);
        return false;
    }
    if (!doc.isObject()) {
        reportTransferNotice(owner_->trKey(QStringLiteral("所选文件不是有效的调整参数 JSON，或包含不支持的字段。")), true);
        return false;
    }

    // 严格按核心 validateTransferPayload 规则校验，不放宽未知字段或版本限制。
    QJsonObject normalized;
    QString err;
    if (!AdjustmentTransferBridge::validateTransferPayload(doc.object(), &normalized, &err)) {
        reportTransferNotice(owner_->trKey(err), true);
        return false;
    }

    if (!applyTransferPayloadToActivePhoto(normalized, QStringLiteral("导入调整参数"), &err)) {
        reportTransferNotice(err, true);
        return false;
    }

    reportTransferNotice(owner_->trKey(QStringLiteral("已导入")), false);
    return true;
}

}  // namespace rawlab
