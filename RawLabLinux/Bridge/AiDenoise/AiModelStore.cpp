#include "AiModelStore.h"
#include "AiModelArchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QUuid>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace rawlab {
namespace {

bool isCancelled(const std::atomic<bool>& flag) {
    return flag.load(std::memory_order_acquire);
}

AiModelResult renameFailure(int error) {
    return aiModelFailure(
        error == ENOSPC || error == EDQUOT ? AiModelErrorCode::DiskFull : AiModelErrorCode::FileSystem,
        QString::fromLocal8Bit(std::strerror(error))
    );
}

bool renamePath(const QString& from, const QString& to) {
    return ::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0;
}

// 目录本身若是链接，只删链接，不进入它指向的位置。
bool removeTree(const QString& path) {
    return QFileInfo(path).isSymLink() ? QFile::remove(path) : QDir(path).removeRecursively();
}

bool isPackageDirectoryName(const QString& name) {
    return name.size() == 64 && std::all_of(name.cbegin(), name.cend(), [](QChar ch) {
        return (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'));
    });
}

}  // namespace

AiModelStore::AiModelStore(
    QString storageRoot,
    std::optional<AiModelDescriptor> descriptor,
    QString overrideDirectory,
    AiModelDownloadOptions downloadOptions
)
    : storageRoot_(std::move(storageRoot)),
      descriptor_(std::move(descriptor)),
      overrideDirectory_(std::move(overrideDirectory)),
      downloadOptions_(downloadOptions) {}

QString AiModelStore::temporaryPath(const char* prefix) const {
    return QDir(storageRoot_).filePath(QLatin1String(prefix) + QUuid::createUuid().toString(QUuid::WithoutBraces));
}

std::optional<AiModelLocation> AiModelStore::resolve() const {
    if (!overrideDirectory_.isEmpty()) {
        return AiModelLocation{AiModelLocation::Source::Override, overrideDirectory_};
    }
    if (!descriptor_) return std::nullopt;
    const QString directory = QDir(storageRoot_).filePath(descriptor_->manifestSha256);
    if (sony2fuji_ai_model_verify_package(
            QFile::encodeName(directory).constData(), descriptor_->json.constData(), 0, nullptr
        ) != SONY2FUJI_STATUS_OK) {
        return std::nullopt;
    }
    return AiModelLocation{AiModelLocation::Source::Downloaded, directory};
}

AiModelResult AiModelStore::prepareStorage() const {
    if (!descriptor_) return aiModelFailure(AiModelErrorCode::InvalidCatalog);
    if (!QDir().mkpath(storageRoot_)) {
        return aiModelFailure(AiModelErrorCode::FileSystem, QStringLiteral("Unable to create %1").arg(storageRoot_));
    }
    const QByteArray root = QFile::encodeName(storageRoot_);
    // 上次异常退出留下的临时文件先清掉，再计算剩余空间。
    (void)sony2fuji_ai_model_cleanup_stale_temp(root.constData(), nullptr);

    int32_t sufficient = 0;
    uint64_t required = 0u;
    uint64_t available = 0u;
    CoreBlob error;
    const sony2fuji_status status = sony2fuji_ai_model_check_disk_space(
        root.constData(), descriptor_->json.constData(), kDiskSpaceMarginBytes, &sufficient, &required, &available, error.out()
    );
    if (status != SONY2FUJI_STATUS_OK) {
        return aiModelFailure(AiModelErrorCode::FileSystem, QString::fromUtf8(error.bytes()));
    }
    if (sufficient == 0) {
        AiModelError failure;
        failure.code = AiModelErrorCode::InsufficientDiskSpace;
        failure.requiredBytes = required;
        return failure;
    }
    return std::nullopt;
}

AiModelResult AiModelStore::downloadAndInstall(const std::atomic<bool>& cancelled, const StageCallback& onStage) {
    if (auto failure = prepareStorage()) return failure;
    const uint64_t total = descriptor_->archiveBytes;
    const QString partPath = temporaryPath(".download-") + QStringLiteral(".part");
    const auto cleanup = qScopeGuard([&partPath] { (void)QFile::remove(partPath); });
    onStage(AiModelInstallStage::Downloading, 0u, total);
    if (auto failure = downloadAiModelArchive(
            *descriptor_, partPath, downloadOptions_, cancelled,
            [&onStage, total](uint64_t completed) { onStage(AiModelInstallStage::Downloading, completed, total); }
        )) {
        return failure;
    }
    return verifyAndPublish(partPath, cancelled, onStage);
}

AiModelResult AiModelStore::importArchive(
    const QString& archivePath,
    const std::atomic<bool>& cancelled,
    const StageCallback& onStage
) {
    if (auto failure = prepareStorage()) return failure;
    return verifyAndPublish(archivePath, cancelled, onStage);
}

AiModelResult AiModelStore::verifyAndPublish(
    const QString& archivePath,
    const std::atomic<bool>& cancelled,
    const StageCallback& onStage
) const {
    if (isCancelled(cancelled)) return aiModelFailure(AiModelErrorCode::Cancelled);
    onStage(AiModelInstallStage::Verifying, 0u, 0u);
    if (static_cast<uint64_t>(QFileInfo(archivePath).size()) != descriptor_->archiveBytes) {
        return aiModelFailure(AiModelErrorCode::ArchiveSizeMismatch);
    }
    CoreBlob archiveError;
    if (sony2fuji_ai_model_verify_archive(
            QFile::encodeName(archivePath).constData(), descriptor_->json.constData(), archiveError.out()
        ) != SONY2FUJI_STATUS_OK) {
        return aiModelFailure(AiModelErrorCode::ArchiveDigestMismatch, QString::fromUtf8(archiveError.bytes()));
    }

    if (isCancelled(cancelled)) return aiModelFailure(AiModelErrorCode::Cancelled);
    onStage(AiModelInstallStage::Installing, 0u, 0u);
    const QString stagingDir = temporaryPath(".staging-");
    const auto cleanup = qScopeGuard([&stagingDir] { (void)removeTree(stagingDir); });
    if (auto failure = extractAiModelArchive(archivePath, stagingDir, *descriptor_, cancelled)) return failure;
    // 离线导入的源文件可能在校验后被改动，所以以解包后的逐文件摘要为准。
    CoreBlob packageError;
    if (sony2fuji_ai_model_verify_package(
            QFile::encodeName(stagingDir).constData(), descriptor_->json.constData(), 1, packageError.out()
        ) != SONY2FUJI_STATUS_OK) {
        return aiModelFailure(AiModelErrorCode::PackageVerificationFailed, QString::fromUtf8(packageError.bytes()));
    }
    if (isCancelled(cancelled)) return aiModelFailure(AiModelErrorCode::Cancelled);
    return publish(stagingDir);
}

AiModelResult AiModelStore::publish(const QString& stagingDir) const {
    const QDir root(storageRoot_);
    const QString destination = root.filePath(descriptor_->manifestSha256);
    QString backup;
    if (QFileInfo::exists(destination) || QFileInfo(destination).isSymLink()) {
        backup = temporaryPath(".replacing-");
        if (!renamePath(destination, backup)) return renameFailure(errno);
    }
    if (!renamePath(stagingDir, destination)) {
        const int error = errno;
        if (!backup.isEmpty()) (void)renamePath(backup, destination);
        return renameFailure(error);
    }
    if (!backup.isEmpty()) (void)removeTree(backup);
    // 旧版本的包不再使用，新包生效后才删。
    for (const QString& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (name != descriptor_->manifestSha256 && isPackageDirectoryName(name)) {
            (void)removeTree(root.filePath(name));
        }
    }
    return std::nullopt;
}

AiModelResult AiModelStore::removeDownloaded() {
    const QDir root(storageRoot_);
    for (const QString& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!isPackageDirectoryName(name)) continue;
        // 先改名再删：删到一半失败时，剩下的目录不会被当成可用模型。
        const QString removing = temporaryPath(".removing-");
        if (!renamePath(root.filePath(name), removing)) {
            return aiModelFailure(AiModelErrorCode::RemoveFailed, QString::fromLocal8Bit(std::strerror(errno)));
        }
        if (!removeTree(removing)) {
            return aiModelFailure(AiModelErrorCode::RemoveFailed, removing);
        }
    }
    return std::nullopt;
}

}  // namespace rawlab
