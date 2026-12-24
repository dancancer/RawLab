#include "CameraImportStore.h"

#include "Bridge/EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace rawlab {
namespace {

using Stage = CameraImportManifest::Stage;

constexpr size_t kReadBlock = 1u << 20;
constexpr qsizetype kMaxFileNameBytes = 255;

QByteArray native(const QString& path) { return QFile::encodeName(path); }

QString partialDirIn(const QString& root) { return QDir(root).filePath(QStringLiteral(".partial")); }

// 相机给的名字不可信：去掉路径分隔符和控制字符，不生成隐藏文件。长度由 numberedPath 处理。
QString safeFileName(const QString& cameraName) {
    QString name = cameraName;
    for (QChar& c : name) {
        if (c == QLatin1Char('/') || c == QLatin1Char('\\') || c.category() == QChar::Other_Control) c = QLatin1Char('_');
    }
    if (name.startsWith(QLatin1Char('.'))) name[0] = QLatin1Char('_');
    return name.trimmed().isEmpty() ? QStringLiteral("photo") : name;
}

// 相机内存拍摄的名字（capt0000.arw）每次连接都从头编号，加上时间才有意义且能按名字排序。
QString storedFileName(const CameraImportManifest::Entry& entry) {
    const QString name = safeFileName(entry.cameraName);
    if (!entry.fromCameraMemory) return name;
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-")) + name;
}

QString numberedPath(const QString& dir, const QString& name, int attempt) {
    // 过长的“扩展名”只是名字里碰巧有个点，不能挤掉主名。
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    const bool hasSuffix = dot > 0 && name.size() - dot <= 16;
    QString stem = hasSuffix ? name.left(dot) : name;
    const QString tail = (attempt == 1 ? QString() : QStringLiteral("-%1").arg(attempt)) + (hasSuffix ? name.mid(dot) : QString());
    // PTP 文件名可达 255 个字符，中文按 UTF-8 是三倍字节。从主名末尾按完整字符截短，序号和扩展名保留。
    while (native(stem + tail).size() > kMaxFileNameBytes) stem.chop(stem.back().isLowSurrogate() ? 2 : 1);
    return QDir(dir).filePath(stem + tail);
}

bool pathExists(const QString& path) {
    struct stat st {};
    return ::lstat(native(path).constData(), &st) == 0;
}

bool isRegularFileOfSize(const QString& path, quint64 size, qint64* modifiedEpochSec = nullptr) {
    struct stat st {};
    if (::lstat(native(path).constData(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (modifiedEpochSec != nullptr) *modifiedEpochSec = st.st_mtim.tv_nsec == 0 ? st.st_mtim.tv_sec : -1;
    return static_cast<quint64>(st.st_size) == size;
}

// 先丢掉页缓存再读，校验的是磁盘上的内容而不是刚写进内存的那份。
CameraError hashFile(int fd, const QString& path, QString* sha256) {
    (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    std::vector<char> block(kReadBlock);
    for (off_t offset = 0;;) {
        const ssize_t n = ::pread(fd, block.data(), block.size(), offset);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return cameraStorageError(errno, path);
        if (n == 0) break;
        digest.addData(QByteArrayView(block.data(), n));
        offset += n;
    }
    *sha256 = QString::fromLatin1(digest.result().toHex());
    return {};
}

bool fileMatches(const QString& path, quint64 size, const QString& sha256) {
    if (!isRegularFileOfSize(path, size)) return false;
    const int fd = ::open(native(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    QString actual;
    const bool matches = !hashFile(fd, path, &actual) && actual == sha256;
    ::close(fd);
    return matches;
}

// 目标已存在时失败并置 errno = EEXIST。NFS 等文件系统不支持 RENAME_NOREPLACE，硬链接同样不会覆盖。
bool renameWithoutOverwrite(const QString& from, const QString& to) {
    const QByteArray source = native(from), target = native(to);
    if (::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0) return true;
    if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) return false;
    if (::link(source.constData(), target.constData()) != 0) return false;
    (void)::unlink(source.constData());
    return true;
}

void syncDirectory(const QString& path) {
    const int fd = ::open(native(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    (void)::fsync(fd);
    ::close(fd);
}

CameraError ensureDirectory(const QString& path) {
    if (QFileInfo(path).isDir()) return {};
    errno = 0;
    if (!QDir().mkpath(path)) return cameraStorageError(errno != 0 ? errno : EACCES, path);
    syncDirectory(QFileInfo(path).absolutePath());
    return {};
}

}  // namespace

QString CameraInfo::sourceId() const {
    QString slug;
    for (const QChar c : model) {
        if (c.unicode() < 128 && (c.isLetterOrNumber() || c == QLatin1Char('-'))) slug += c;
        else if (!slug.endsWith(QLatin1Char('-'))) slug += QLatin1Char('-');
    }
    const QByteArray identity = (manufacturer + QLatin1Char('\n') + model + QLatin1Char('\n') + serial).toUtf8();
    const QByteArray digest = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex().left(8);
    return (slug.isEmpty() ? QStringLiteral("Camera") : slug.left(60)) + QLatin1Char('-') + QString::fromLatin1(digest);
}

CameraImportStore::Locations CameraImportStore::Locations::defaults() {
    QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (pictures.isEmpty()) pictures = QDir::home().filePath(QStringLiteral("Pictures"));
    return {QDir(pictures).filePath(QStringLiteral("RawLab Imports")),
            QDir(EditStoreBridge::defaultXdgDataDir()).filePath(QStringLiteral("CameraImports"))};
}

CameraImportStore::CameraImportStore(Locations locations)
    : locations_(std::move(locations)), manifest_(locations_.metadataDir) {}

CameraImportStore::Transfer::Transfer(CameraImportStore& store, CameraImportManifest::Entry entry, int fd)
    : store_(store), entry_(std::move(entry)), fd_(fd) {}

CameraImportStore::Transfer::~Transfer() {
    if (!settled_) {
        CameraImportManifest::Lock lock(store_.manifest_);
        (void)::unlink(native(entry_.partialPath).constData());
        if (!lock.error()) {
            (void)store_.manifest_.abandoned(entry_.id, error_ ? error_.detail : QStringLiteral("not completed"));
        }
    }
    ::close(fd_);
}

void CameraImportStore::Transfer::write(const char* data, size_t size) {
    if (error_) return;
    if (entry_.sha256.isEmpty()) digest_.addData(QByteArrayView(data, static_cast<qsizetype>(size)));
    while (size > 0) {
        const ssize_t n = ::write(fd_, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            error_ = cameraStorageError(n < 0 ? errno : ENOSPC, entry_.partialPath);
            return;
        }
        data += n;
        size -= static_cast<size_t>(n);
        received_ += static_cast<quint64>(n);
    }
}

CameraError CameraImportStore::Transfer::commit(ImportedOriginal* original) {
    if (error_) return error_;
    if (received_ == 0 || (entry_.size > 0 && received_ != entry_.size)) {
        error_ = {CameraErrorCode::TransferIncomplete,
                  QStringLiteral("%1: received %2 of %3 bytes").arg(entry_.cameraName).arg(received_).arg(entry_.size), {}};
        return error_;
    }
    if (entry_.modifiedEpochSec > 0) {
        const timespec stamp{static_cast<time_t>(entry_.modifiedEpochSec), 0};
        const std::array<timespec, 2> times{stamp, stamp};
        (void)::futimens(fd_, times.data());
    }
    if (::fsync(fd_) != 0) return error_ = cameraStorageError(errno, entry_.partialPath);
    const QString sha256 = entry_.sha256.isEmpty() ? QString::fromLatin1(digest_.result().toHex()) : entry_.sha256;
    QString onDisk;
    if (CameraError error = hashFile(fd_, entry_.partialPath, &onDisk)) return error_ = error;
    if (onDisk != sha256) {
        return error_ = {CameraErrorCode::TransferIncomplete,
                         QStringLiteral("%1: checksum mismatch after write").arg(entry_.partialPath), {}};
    }

    CameraImportManifest::Lock lock(store_.manifest_);
    if (lock.error()) return error_ = lock.error();
    for (const QString& id : store_.manifest_.committedWithDigest(entry_.sourceId, sha256)) {
        const CameraImportManifest::Entry existing = store_.manifest_.entries().value(id);
        if (!fileMatches(existing.path, received_, sha256)) continue;
        (void)::unlink(native(entry_.partialPath).constData());
        (void)store_.manifest_.abandoned(entry_.id, QStringLiteral("duplicate of ") + id);
        settled_ = true;
        *original = store_.originalFor(id, true);
        return {};
    }
    error_ = store_.publish(entry_, sha256, received_, original);
    settled_ = !error_;
    return error_;
}

ImportedOriginal CameraImportStore::originalFor(const QString& id, bool reused) const {
    const CameraImportManifest::Entry entry = manifest_.entries().value(id);
    return {entry.id, entry.sourceId, entry.path, entry.cameraName, entry.sha256, entry.size,
            entry.fromCameraMemory, reused};
}

CameraError CameraImportStore::publish(
    const CameraImportManifest::Entry& entry, const QString& sha256, quint64 size, ImportedOriginal* original) {
    // 根目录取自半成品的位置而不是当前设置：用户改过导入目录后，旧目录里的半成品仍能就地收尾。
    const QString root = QFileInfo(QFileInfo(entry.partialPath).absolutePath()).absolutePath();
    const QString directory = QDir(root).filePath(entry.sourceId);
    if (CameraError error = ensureDirectory(directory)) return error;
    const QString name = storedFileName(entry);
    for (int attempt = 1;; ++attempt) {
        const QString path = numberedPath(directory, name, attempt);
        if (pathExists(path)) continue;
        // 先记下目标路径再改名，崩溃在两步之间时 recover() 才知道该去哪里找。
        if (CameraError error = manifest_.prepared(entry.id, path, sha256, size)) return error;
        if (renameWithoutOverwrite(entry.partialPath, path)) break;
        if (errno != EEXIST) return cameraStorageError(errno, path);
    }
    syncDirectory(directory);
    // 原件此刻已经安全落盘；这条记录写不进去时由下一次 recover() 补上。
    (void)manifest_.committed(entry.id);
    *original = originalFor(entry.id, false);
    return {};
}

std::unique_ptr<CameraImportStore::Transfer> CameraImportStore::begin(
    const QString& sourceId, const CapturedPhoto& photo, CameraError* error) {
    CameraImportManifest::Entry entry;
    entry.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.sourceId = sourceId;
    if (const auto* card = std::get_if<CardPhoto>(&photo)) {
        entry.cameraName = card->name;
        entry.cameraFolder = card->folder;
        entry.size = card->size;
        entry.modifiedEpochSec = card->modifiedEpochSec;
    } else {
        const auto& capture = std::get<MemoryCapture>(photo);
        entry.cameraName = capture.name;
        entry.cameraFolder = capture.folder;
        entry.size = capture.size;
        entry.sha256 = capture.sha256;
        entry.fromCameraMemory = true;
    }
    const QString partialDir = partialDirIn(QDir(locations_.originalsRoot).absolutePath());
    entry.partialPath = QDir(partialDir).filePath(entry.id + QStringLiteral(".partial"));

    if ((*error = ensureDirectory(partialDir))) return nullptr;
    struct statvfs space {};
    if (::statvfs(native(partialDir).constData(), &space) == 0) {
        const quint64 available = static_cast<quint64>(space.f_bavail) * space.f_frsize;
        if (available < entry.size) {
            *error = {CameraErrorCode::StorageFull,
                      QStringLiteral("%1: %2 bytes needed, %3 available").arg(partialDir).arg(entry.size).arg(available), {}};
            return nullptr;
        }
    }

    CameraImportManifest::Lock lock(manifest_);
    if ((*error = lock.error())) return nullptr;
    // 先登记再建文件：崩溃在两步之间时留下的是一条能收尾的记录，而不是没人认得的文件。
    if ((*error = manifest_.begin(entry))) return nullptr;
    // 接收期间一直持有半成品的文件锁。进程崩溃时内核会释放它，
    // recover() 凭能否拿到锁区分“残留”和“别的进程正在写”。
    const int fd = ::open(native(entry.partialPath).constData(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0 || ::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        *error = cameraStorageError(errno, entry.partialPath);
        if (fd >= 0) {
            (void)::unlink(native(entry.partialPath).constData());
            ::close(fd);
        }
        (void)manifest_.abandoned(entry.id, error->detail);
        return nullptr;
    }
    return std::unique_ptr<Transfer>(new Transfer(*this, std::move(entry), fd));
}

std::optional<ImportedOriginal> CameraImportStore::findImported(
    const QString& sourceId, const CardPhoto& photo, const CardReader& readCard) {
    std::array<uint64_t, 3> offsets{};
    int32_t eligible = 0;
    if (sony2fuji_sony_import_sample_offsets(photo.size, offsets.data(), &eligible) != SONY2FUJI_STATUS_OK ||
        eligible == 0) {
        return std::nullopt;
    }
    std::vector<CameraImportManifest::Entry> candidates;
    {
        // 只在查清单时持锁，读相机可能很慢，不能让其他进程跟着等。
        CameraImportManifest::Lock lock(manifest_);
        if (lock.error()) return std::nullopt;
        for (const QString& id : manifest_.committedFromCard(sourceId, photo)) {
            candidates.push_back(manifest_.entries().value(id));
        }
    }
    for (const CameraImportManifest::Entry& entry : candidates) {
        qint64 modified = 0;
        if (!isRegularFileOfSize(entry.path, photo.size, &modified)) continue;
        // 落盘时把修改时间设成了相机时间，一致就说明之后没人改写过，不必重算整个文件的摘要。
        if (modified != photo.modifiedEpochSec && !fileMatches(entry.path, entry.size, entry.sha256)) continue;
        QFile local(entry.path);
        if (!local.open(QIODevice::ReadOnly)) continue;
        std::vector<char> remote(photo.size - offsets[2]);
        bool same = true;
        for (const uint64_t offset : offsets) {
            if (!readCard(offset, remote.data(), remote.size())) return std::nullopt;
            same = same && local.seek(static_cast<qint64>(offset)) &&
                local.read(static_cast<qint64>(remote.size())) == QByteArrayView(remote.data(), static_cast<qsizetype>(remote.size()));
        }
        if (same) return originalFor(entry.id, true);
    }
    return std::nullopt;
}

void CameraImportStore::markImported(const QString& sourceId, std::vector<CardPhoto>* photos) {
    CameraImportManifest::Lock lock(manifest_);
    if (lock.error()) return;
    for (CardPhoto& photo : *photos) {
        for (const QString& id : manifest_.committedFromCard(sourceId, photo)) {
            const CameraImportManifest::Entry entry = manifest_.entries().value(id);
            photo.imported = photo.imported || isRegularFileOfSize(entry.path, entry.size);
        }
    }
}

CameraError CameraImportStore::recover(CameraRecoveryReport* report) {
    CameraImportManifest::Lock lock(manifest_);
    if (lock.error()) return lock.error();
    std::vector<CameraImportManifest::Entry> unfinished;
    for (const CameraImportManifest::Entry& entry : manifest_.entries()) {
        if (entry.stage == Stage::Downloading || entry.stage == Stage::Prepared) unfinished.push_back(entry);
    }
    report->unreadableRecords = manifest_.unreadableRecords();
    CameraError firstError;
    for (const CameraImportManifest::Entry& entry : unfinished) {
        const CameraError error = recoverEntry(entry, report);
        if (error && !firstError) firstError = error;
    }
    return firstError;
}

CameraError CameraImportStore::recoverEntry(
    const CameraImportManifest::Entry& entry, CameraRecoveryReport* report) {
    const QByteArray partial = native(entry.partialPath);
    // 原件目录所在的磁盘没挂载时什么也判断不了，留到下次。
    if (!QFileInfo(QFileInfo(entry.partialPath).absolutePath()).isDir()) return {};

    struct PartialFile {
        int fd = -1;
        ~PartialFile() {
            if (fd >= 0) ::close(fd);
        }
    } file;
    // 只读打开在 NFS 上拿不到独占锁。
    file.fd = ::open(partial.constData(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (file.fd < 0 && errno != ENOENT) return cameraStorageError(errno, entry.partialPath);
    if (file.fd >= 0 && ::flock(file.fd, LOCK_EX | LOCK_NB) != 0) {
        // 别的进程正在写。SMB 上这种情况返回的是 EACCES（flock(2)）。
        const bool lockedElsewhere = errno == EWOULDBLOCK || errno == EACCES;
        return lockedElsewhere ? CameraError{} : cameraStorageError(errno, entry.partialPath);
    }

    if (entry.stage == Stage::Prepared && fileMatches(entry.path, entry.size, entry.sha256)) {
        // 已经改名成功，只差最后一条记录。
        if (file.fd >= 0) (void)::unlink(partial.constData());
        if (CameraError error = manifest_.committed(entry.id)) return error;
        report->recovered.push_back(originalFor(entry.id, false));
        return {};
    }
    if (file.fd < 0) return manifest_.abandoned(entry.id, QStringLiteral("partial file is gone"));

    struct stat st {};
    if (::fstat(file.fd, &st) != 0) return cameraStorageError(errno, entry.partialPath);
    const quint64 size = static_cast<quint64>(st.st_size);
    // 大小对不代表内容对：断电后没落盘的部分读出来是零。没有登记过摘要的（卡里没收完的照片）不抢救，重新下载。
    QString sha256;
    if (size > 0 && size == entry.size && !entry.sha256.isEmpty()) {
        if (::fsync(file.fd) != 0) return cameraStorageError(errno, entry.partialPath);
        if (CameraError error = hashFile(file.fd, entry.partialPath, &sha256)) return error;
    }
    if (!sha256.isEmpty() && sha256 == entry.sha256) {
        ImportedOriginal original;
        if (CameraError error = publish(entry, sha256, size, &original)) return error;
        report->recovered.push_back(original);
        return {};
    }
    if (entry.fromCameraMemory && size > 0) {
        if (CameraError error = manifest_.damaged(entry.id, QStringLiteral("incomplete capture"))) return error;
        report->damaged.push_back(entry.partialPath);
        return {};
    }
    if (::unlink(partial.constData()) != 0) return cameraStorageError(errno, entry.partialPath);
    ++report->discarded;
    return manifest_.abandoned(entry.id, QStringLiteral("interrupted"));
}

}  // namespace rawlab
