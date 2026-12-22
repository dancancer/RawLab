#include "ExternalStoreWatcher.h"

#include "Bridge/EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <sys/stat.h>

namespace rawlab {
namespace {

constexpr uint32_t kStoreNotifyDomainEdits = 0u;
constexpr uint32_t kStoreNotifyDomainPresets = 1u;

void statFileStamp(const QString& path, qint64& outMtimeNs, qint64& outSize) {
    outMtimeNs = 0;
    outSize = 0;
    struct stat st{};
    const QByteArray utf8 = path.toUtf8();
    if (::stat(utf8.constData(), &st) != 0) {
        return;
    }
    outSize = static_cast<qint64>(st.st_size);
#if defined(__APPLE__)
    outMtimeNs = static_cast<qint64>(st.st_mtimespec.tv_sec) * 1000000000LL +
                 static_cast<qint64>(st.st_mtimespec.tv_nsec);
#else
    outMtimeNs = static_cast<qint64>(st.st_mtim.tv_sec) * 1000000000LL +
                 static_cast<qint64>(st.st_mtim.tv_nsec);
#endif
}

QByteArray hashSmallFile(const QString& path) {
    const QFileInfo fi(path);
    if (!fi.exists() || fi.isSymLink() || !fi.isFile() || fi.size() > 64 * 1024 * 1024) {
        return {};
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&f);
    return hash.result();
}

QString nearestExistingAncestor(const QString& path) {
    QString cur = QDir::cleanPath(path);
    while (!cur.isEmpty()) {
        if (QFileInfo(cur).isDir()) {
            return cur;
        }
        const QString parent = QFileInfo(cur).absolutePath();
        if (parent == cur) {
            break;
        }
        cur = parent;
    }
    return {};
}

}  // namespace

bool StoreStamp::editsDifferFrom(const StoreStamp& other) const noexcept {
    return editsNotifySeq != other.editsNotifySeq ||
           editsNotifyMtimeNs != other.editsNotifyMtimeNs ||
           editsNotifySize != other.editsNotifySize ||
           editsJsonSha256 != other.editsJsonSha256;
}

bool StoreStamp::presetsDifferFrom(const StoreStamp& other) const noexcept {
    return presetsNotifySeq != other.presetsNotifySeq ||
           presetsNotifyMtimeNs != other.presetsNotifyMtimeNs ||
           presetsNotifySize != other.presetsNotifySize;
}

ExternalStoreWatcher::ExternalStoreWatcher(QObject* parent)
    : QObject(parent)
    , dataDir_(EditStoreBridge::defaultXdgDataDir()) {
    debounceTimer_.setSingleShot(true);
    debounceTimer_.setInterval(60);
    connect(&debounceTimer_, &QTimer::timeout, this, &ExternalStoreWatcher::evaluateChanges);

    // Lightweight fallback timer ensures notifications survive missed inotify inode renames
    // or newly created Edits/ subdirectories on network/virtual filesystems.
    pollTimer_.setSingleShot(false);
    pollTimer_.setInterval(450);
    connect(&pollTimer_, &QTimer::timeout, this, [this] {
        if (!enabled_) return;
        refreshWatchPaths();
        evaluateChanges();
    });

    connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        if (!enabled_) return;
        refreshWatchPaths();
        scheduleDebouncedCheck();
    });
    connect(&watcher_, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        if (!enabled_) return;
        refreshWatchPaths();
        scheduleDebouncedCheck();
    });

    lastObserved_ = captureCurrentStamp();
    hasObserved_ = true;
    refreshWatchPaths();
    pollTimer_.start();
}

ExternalStoreWatcher::~ExternalStoreWatcher() {
    debounceTimer_.stop();
    pollTimer_.stop();
}

void ExternalStoreWatcher::setDataDir(const QString& dataDir) {
    const QString trimmed = dataDir.trimmed();
    const QString next = trimmed.isEmpty()
        ? EditStoreBridge::defaultXdgDataDir()
        : QDir(trimmed).absolutePath();
    if (next == dataDir_ && hasObserved_) {
        refreshWatchPaths();
        return;
    }
    debounceTimer_.stop();
    dataDir_ = next;
    lastObserved_ = captureCurrentStamp();
    hasObserved_ = true;
    refreshWatchPaths();
}

void ExternalStoreWatcher::setEnabled(bool enabled) {
    if (enabled == enabled_) {
        return;
    }
    enabled_ = enabled;
    if (enabled_) {
        lastObserved_ = captureCurrentStamp();
        hasObserved_ = true;
        refreshWatchPaths();
        pollTimer_.start();
    } else {
        debounceTimer_.stop();
        pollTimer_.stop();
    }
}

StoreStamp ExternalStoreWatcher::captureCurrentStamp() const {
    StoreStamp stamp{};
    if (dataDir_.isEmpty()) {
        return stamp;
    }
    const QDir root(dataDir_);
    const QString editsNotify = root.filePath(QStringLiteral("Edits/.edits.notify"));
    const QString editsDb = root.filePath(QStringLiteral("Edits/edits.db"));
    const QString editsJson = root.filePath(QStringLiteral("Edits/edits.json"));
    const QString presetsNotify = root.filePath(QStringLiteral("Presets/.presets.notify"));
    const QString presetsDb = root.filePath(QStringLiteral("Presets/presets.db"));

    statFileStamp(editsNotify, stamp.editsNotifyMtimeNs, stamp.editsNotifySize);
    stamp.editsJsonSha256 = hashSmallFile(editsJson);
    statFileStamp(presetsNotify, stamp.presetsNotifyMtimeNs, stamp.presetsNotifySize);

    if (QFileInfo::exists(editsDb) || QFileInfo::exists(presetsDb)) {
        sony2fuji_store* store = nullptr;
        const QByteArray dirUtf8 = dataDir_.toUtf8();
        if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK &&
            store != nullptr) {
            if (QFileInfo::exists(editsDb)) {
                uint64_t seq = 0u;
                if (sony2fuji_store_notify_sequence(store, kStoreNotifyDomainEdits, &seq) == SONY2FUJI_STATUS_OK) {
                    stamp.editsNotifySeq = seq;
                }
            }
            if (QFileInfo::exists(presetsDb)) {
                uint64_t seq = 0u;
                if (sony2fuji_store_notify_sequence(store, kStoreNotifyDomainPresets, &seq) == SONY2FUJI_STATUS_OK) {
                    stamp.presetsNotifySeq = seq;
                }
            }
            sony2fuji_store_close(store);
        }
    }
    return stamp;
}

void ExternalStoreWatcher::recordSelfWriteStamp() {
    lastObserved_ = captureCurrentStamp();
    hasObserved_ = true;
    refreshWatchPaths();
}

void ExternalStoreWatcher::checkNow() {
    debounceTimer_.stop();
    refreshWatchPaths();
    evaluateChanges();
}

void ExternalStoreWatcher::refreshWatchPaths() {
    if (!enabled_ || dataDir_.isEmpty()) {
        return;
    }
    QSet<QString> desired;
    const QDir root(dataDir_);
    const QString editsDir = root.filePath(QStringLiteral("Edits"));
    const QString presetsDir = root.filePath(QStringLiteral("Presets"));

    const QStringList candidates = {
        nearestExistingAncestor(dataDir_),
        nearestExistingAncestor(editsDir),
        nearestExistingAncestor(presetsDir),
        root.filePath(QStringLiteral("Edits/.edits.notify")),
        root.filePath(QStringLiteral("Edits/edits.json")),
        root.filePath(QStringLiteral("Edits/edits.db-wal")),
        root.filePath(QStringLiteral("Presets/.presets.notify")),
    };
    for (const QString& p : candidates) {
        if (!p.isEmpty() && QFileInfo::exists(p)) {
            desired.insert(p);
        }
    }

    const QStringList existingDirs = watcher_.directories();
    const QStringList existingFiles = watcher_.files();
    QSet<QString> current;
    for (const QString& p : existingDirs) current.insert(p);
    for (const QString& p : existingFiles) current.insert(p);

    QStringList toRemove;
    for (const QString& p : current) {
        if (!desired.contains(p)) {
            toRemove.push_back(p);
        }
    }
    if (!toRemove.isEmpty()) {
        watcher_.removePaths(toRemove);
    }

    QStringList toAdd;
    for (const QString& p : desired) {
        if (!current.contains(p)) {
            toAdd.push_back(p);
        }
    }
    if (!toAdd.isEmpty()) {
        watcher_.addPaths(toAdd);
    }
}

void ExternalStoreWatcher::scheduleDebouncedCheck() {
    debounceTimer_.start();
}

void ExternalStoreWatcher::evaluateChanges() {
    if (!enabled_) {
        return;
    }
    const StoreStamp current = captureCurrentStamp();
    if (!hasObserved_) {
        lastObserved_ = current;
        hasObserved_ = true;
        return;
    }
    const bool editsChanged = current.editsDifferFrom(lastObserved_);
    const bool presetsChanged = current.presetsDifferFrom(lastObserved_);
    lastObserved_ = current;

    if (editsChanged) {
        emit externalEditsChanged();
    }
    if (presetsChanged) {
        emit externalPresetsChanged();
    }
}

}  // namespace rawlab
