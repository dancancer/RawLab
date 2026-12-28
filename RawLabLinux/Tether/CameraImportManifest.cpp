#include "CameraImportManifest.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace rawlab {
namespace {

QString digestKey(const QString& sourceId, const QString& sha256) {
    return sourceId + QLatin1Char('\n') + sha256;
}

QString cardKey(const QString& sourceId, const QString& name, quint64 size, qint64 modifiedEpochSec) {
    return QStringLiteral("%1\n%2\n%3\n%4").arg(sourceId, name).arg(size).arg(modifiedEpochSec);
}

struct FileDescriptor {
    int fd = -1;
    ~FileDescriptor() {
        if (fd >= 0) ::close(fd);
    }
};

}  // namespace

CameraError cameraStorageError(int errnoValue, const QString& context) {
    CameraError error;
    // EFBIG 与磁盘满的处理方式相同：这个位置放不下这张照片，换个目录或清理空间。
    error.code = (errnoValue == ENOSPC || errnoValue == EDQUOT || errnoValue == EFBIG)
        ? CameraErrorCode::StorageFull
        : CameraErrorCode::StorageUnavailable;
    error.detail = QStringLiteral("%1: %2").arg(context, QString::fromLocal8Bit(std::strerror(errnoValue)));
    return error;
}

CameraImportManifest::Lock::Lock(CameraImportManifest& manifest) {
    if (!QDir().mkpath(manifest.directory_)) {
        error_ = cameraStorageError(errno, manifest.directory_);
        return;
    }
    const QString lockPath = QDir(manifest.directory_).filePath(QStringLiteral(".lock"));
    fd_ = ::open(QFile::encodeName(lockPath).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd_ < 0) {
        error_ = cameraStorageError(errno, lockPath);
        return;
    }
    while (::flock(fd_, LOCK_EX) != 0) {
        if (errno != EINTR) {
            error_ = cameraStorageError(errno, lockPath);
            return;
        }
    }
    error_ = manifest.refresh();
}

CameraImportManifest::Lock::~Lock() {
    if (fd_ >= 0) ::close(fd_);
}

CameraImportManifest::CameraImportManifest(QString directory) : directory_(std::move(directory)) {}

CameraError CameraImportManifest::refresh() {
    const QString path = QDir(directory_).filePath(QStringLiteral("manifest.jsonl"));
    QFile file(path);
    struct stat st {};
    const bool present = file.open(QIODevice::ReadOnly) && ::fstat(file.handle(), &st) == 0;
    if (!present && QFile::exists(path)) {
        return cameraStorageError(EACCES, path);
    }
    if (!present || st.st_ino != readInode_ || st.st_size < readOffset_) {
        entries_.clear();
        committedByDigest_.clear();
        committedByCardPhoto_.clear();
        readOffset_ = 0;
        unreadableRecords_ = 0;
        readInode_ = present ? st.st_ino : 0;
    }
    if (!present) return {};
    if (!file.seek(readOffset_)) return cameraStorageError(EIO, path);
    while (!file.atEnd()) {
        const QByteArray line = file.readLine();
        // 没有换行符的结尾是上次断电写到一半的记录，等下一次追加把它隔成单独一行。
        if (!line.endsWith('\n')) break;
        readOffset_ += line.size();
        apply(line);
    }
    return {};
}

void CameraImportManifest::apply(const QByteArray& line) {
    const QJsonObject record = QJsonDocument::fromJson(line).object();
    const QString op = record.value(QStringLiteral("op")).toString();
    const QString id = record.value(QStringLiteral("id")).toString();
    if (op.isEmpty() || id.isEmpty()) {
        ++unreadableRecords_;
        return;
    }
    if (op == QLatin1String("begin")) {
        Entry entry;
        entry.id = id;
        entry.sourceId = record.value(QStringLiteral("source")).toString();
        entry.cameraName = record.value(QStringLiteral("name")).toString();
        entry.cameraFolder = record.value(QStringLiteral("folder")).toString();
        entry.fromCameraMemory = record.value(QStringLiteral("storage")).toString() == QLatin1String("memory");
        entry.size = static_cast<quint64>(record.value(QStringLiteral("size")).toInteger());
        entry.modifiedEpochSec = record.value(QStringLiteral("modified")).toInteger();
        entry.partialPath = record.value(QStringLiteral("partial")).toString();
        entry.sha256 = record.value(QStringLiteral("sha256")).toString();
        entries_.insert(id, entry);
        return;
    }
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        ++unreadableRecords_;
        return;
    }
    if (op == QLatin1String("prepared")) {
        it->path = record.value(QStringLiteral("path")).toString();
        it->sha256 = record.value(QStringLiteral("sha256")).toString();
        it->size = static_cast<quint64>(record.value(QStringLiteral("size")).toInteger());
        it->stage = Stage::Prepared;
    } else if (op == QLatin1String("committed") && it->stage != Stage::Committed) {
        it->stage = Stage::Committed;
        committedByDigest_.insert(digestKey(it->sourceId, it->sha256), id);
        if (!it->fromCameraMemory && it->modifiedEpochSec > 0) {
            committedByCardPhoto_.insert(cardKey(it->sourceId, it->cameraName, it->size, it->modifiedEpochSec), id);
        }
    } else if (op == QLatin1String("abandoned")) {
        it->stage = Stage::Abandoned;
    } else if (op == QLatin1String("damaged")) {
        it->stage = Stage::Damaged;
    }
}

CameraError CameraImportManifest::append(const QJsonObject& record) {
    const QString path = QDir(directory_).filePath(QStringLiteral("manifest.jsonl"));
    FileDescriptor out;
    out.fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    struct stat st {};
    if (out.fd < 0 || ::fstat(out.fd, &st) != 0) return cameraStorageError(errno, path);

    QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    char last = '\n';
    if (st.st_size > 0 && ::pread(out.fd, &last, 1, st.st_size - 1) == 1 && last != '\n') line.prepend('\n');

    qsizetype written = 0;
    while (written < line.size()) {
        const ssize_t n = ::write(out.fd, line.constData() + written, static_cast<size_t>(line.size() - written));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            const int cause = n < 0 ? errno : ENOSPC;
            if (::ftruncate(out.fd, st.st_size) != 0) { /* 残行会在下次读取时被跳过 */ }
            return cameraStorageError(cause, path);
        }
        written += n;
    }
    if (::fsync(out.fd) != 0) return cameraStorageError(errno, path);
    if (st.st_size == 0) {
        FileDescriptor dir;
        dir.fd = ::open(QFile::encodeName(directory_).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir.fd >= 0) (void)::fsync(dir.fd);
    }
    return refresh();
}

CameraError CameraImportManifest::begin(const Entry& entry) {
    return append({
        {QStringLiteral("op"), QStringLiteral("begin")},
        {QStringLiteral("id"), entry.id},
        {QStringLiteral("source"), entry.sourceId},
        {QStringLiteral("name"), entry.cameraName},
        {QStringLiteral("folder"), entry.cameraFolder},
        {QStringLiteral("storage"), entry.fromCameraMemory ? QStringLiteral("memory") : QStringLiteral("card")},
        {QStringLiteral("size"), static_cast<qint64>(entry.size)},
        {QStringLiteral("modified"), entry.modifiedEpochSec},
        {QStringLiteral("partial"), entry.partialPath},
        {QStringLiteral("sha256"), entry.sha256},
    });
}

CameraError CameraImportManifest::prepared(
    const QString& id, const QString& path, const QString& sha256, quint64 size) {
    return append({
        {QStringLiteral("op"), QStringLiteral("prepared")},
        {QStringLiteral("id"), id},
        {QStringLiteral("path"), path},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("size"), static_cast<qint64>(size)},
    });
}

CameraError CameraImportManifest::committed(const QString& id) {
    return append({{QStringLiteral("op"), QStringLiteral("committed")}, {QStringLiteral("id"), id}});
}

CameraError CameraImportManifest::abandoned(const QString& id, const QString& reason) {
    return append({{QStringLiteral("op"), QStringLiteral("abandoned")},
                   {QStringLiteral("id"), id},
                   {QStringLiteral("reason"), reason}});
}

CameraError CameraImportManifest::damaged(const QString& id, const QString& reason) {
    return append({{QStringLiteral("op"), QStringLiteral("damaged")},
                   {QStringLiteral("id"), id},
                   {QStringLiteral("reason"), reason}});
}

QStringList CameraImportManifest::committedWithDigest(const QString& sourceId, const QString& sha256) const {
    return committedByDigest_.values(digestKey(sourceId, sha256));
}

QStringList CameraImportManifest::committedFromCard(const QString& sourceId, const CardPhoto& photo) const {
    if (photo.modifiedEpochSec <= 0) return {};
    return committedByCardPhoto_.values(cardKey(sourceId, photo.name, photo.size, photo.modifiedEpochSec));
}

}  // namespace rawlab
