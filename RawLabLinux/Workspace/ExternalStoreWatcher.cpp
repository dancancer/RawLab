#include "ExternalStoreWatcher.h"

#include "Bridge/EditStoreBridge.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <sys/stat.h>

namespace rawlab {
namespace {

void statFileStamp(const QString& path, qint64& outMtimeNs, qint64& outSize, quint64* outInode = nullptr) {
    outMtimeNs = 0;
    outSize = 0;
    if (outInode != nullptr) *outInode = 0u;
    struct stat st{};
    const QByteArray utf8 = path.toUtf8();
    if (::stat(utf8.constData(), &st) != 0) {
        return;
    }
    outSize = static_cast<qint64>(st.st_size);
    if (outInode != nullptr) *outInode = static_cast<quint64>(st.st_ino);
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
           presetsNotifySize != other.presetsNotifySize ||
           presetsJsonSha256 != other.presetsJsonSha256;
}

ExternalStoreWatcher::ExternalStoreWatcher(QObject* parent)
    : QObject(parent)
    , dataDir_(EditStoreBridge::defaultXdgDataDir()) {
    debounceTimer_.setSingleShot(true);
    debounceTimer_.setInterval(60);
    connect(&debounceTimer_, &QTimer::timeout, this, &ExternalStoreWatcher::evaluateChanges);

    // 轻量只读轮询兜底捕获遗漏的 inotify 事件或新建 Edits/ 目录，不在界面线程读写 SQLite。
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
    {
        std::lock_guard<std::mutex> lock(selfWriteMutex_);
        selfEditsTransitions_.clear();
    }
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
        {
            std::lock_guard<std::mutex> lock(selfWriteMutex_);
            selfEditsTransitions_.clear();
        }
        lastObserved_ = captureCurrentStamp();
        hasObserved_ = true;
        refreshWatchPaths();
        pollTimer_.start();
    } else {
        debounceTimer_.stop();
        pollTimer_.stop();
    }
}

QByteArray ExternalStoreWatcher::hashIfChanged(const QString& path) const {
    HashedFile now{};
    // 先取文件标识再读内容：读的途中被改写时，下一次检查会看到新标识并重新计算。
    statFileStamp(path, now.mtimeNs, now.size, &now.inode);
    const auto it = hashedFiles_.constFind(path);
    if (it != hashedFiles_.constEnd() && now.inode != 0u && it->mtimeNs == now.mtimeNs &&
        it->size == now.size && it->inode == now.inode) {
        return it->sha256;
    }
    now.sha256 = hashSmallFile(path);
    hashedFiles_.insert(path, now);
    return now.sha256;
}

StoreStamp ExternalStoreWatcher::captureCurrentStamp() const {
    StoreStamp stamp{};
    if (dataDir_.isEmpty()) {
        return stamp;
    }
    const QDir root(dataDir_);
    const QString editsNotify = root.filePath(QStringLiteral("Edits/.edits.notify"));
    const QString editsJson = root.filePath(QStringLiteral("Edits/edits.json"));
    const QString presetsNotify = root.filePath(QStringLiteral("Presets/.presets.notify"));
    const QString presetsJson = root.filePath(QStringLiteral("Presets/presets.json"));

    statFileStamp(editsNotify, stamp.editsNotifyMtimeNs, stamp.editsNotifySize);
    stamp.editsNotifySeq = EditStoreBridge::readNotifyFileSequence(editsNotify);
    stamp.editsJsonSha256 = hashIfChanged(editsJson);

    statFileStamp(presetsNotify, stamp.presetsNotifyMtimeNs, stamp.presetsNotifySize);
    stamp.presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotify);
    stamp.presetsJsonSha256 = hashIfChanged(presetsJson);
    return stamp;
}

void ExternalStoreWatcher::noteSelfEditsWrite(uint64_t seqBefore, uint64_t seqAfter) {
    if (seqAfter <= seqBefore) {
        return;
    }
    std::lock_guard<std::mutex> lock(selfWriteMutex_);
    if (selfEditsTransitions_.size() >= 256u) {
        selfEditsTransitions_.erase(selfEditsTransitions_.begin(), selfEditsTransitions_.begin() + 64);
    }
    selfEditsTransitions_.emplace_back(seqBefore, seqAfter);
}

bool ExternalStoreWatcher::consumeCoveredSelfEditsJump(uint64_t fromSeq, uint64_t toSeq) {
    if (toSeq <= fromSeq) {
        return false;
    }
    std::lock_guard<std::mutex> lock(selfWriteMutex_);
    if (selfEditsTransitions_.empty()) {
        return false;
    }
    uint64_t cursor = fromSeq;
    // 序号从 0 到 1 往往是首次建库初始化，允许从 0 跨到 1 衔接后续自写区间。
    if (cursor == 0u) {
        bool hasStartAtZero = false;
        bool hasStartAtOne = false;
        for (const auto& tr : selfEditsTransitions_) {
            if (tr.first == 0u) hasStartAtZero = true;
            if (tr.first == 1u) hasStartAtOne = true;
        }
        if (!hasStartAtZero && hasStartAtOne) {
            cursor = 1u;
        }
    }
    bool progressed = true;
    while (cursor < toSeq && progressed) {
        progressed = false;
        uint64_t bestNext = cursor;
        for (const auto& tr : selfEditsTransitions_) {
            if (tr.first == cursor && tr.second > bestNext && tr.second <= toSeq) {
                bestNext = tr.second;
            }
        }
        if (bestNext > cursor) {
            cursor = bestNext;
            progressed = true;
        }
    }
    const bool covered = (cursor == toSeq);
    selfEditsTransitions_.erase(
        std::remove_if(
            selfEditsTransitions_.begin(),
            selfEditsTransitions_.end(),
            [toSeq](const std::pair<uint64_t, uint64_t>& tr) { return tr.second <= toSeq; }
        ),
        selfEditsTransitions_.end()
    );
    return covered;
}

void ExternalStoreWatcher::recordSelfPresetWriteStamp(
    uint64_t selfPresetsSeq,
    const QByteArray& selfPresetsJsonSha256,
    uint64_t expectedMaxStep
) {
    refreshWatchPaths();
    const StoreStamp current = captureCurrentStamp();
    if (!hasObserved_) {
        lastObserved_ = current;
        hasObserved_ = true;
        return;
    }
    // 序号从 0 到 1 总是创建数据库本身。还没见过数据库时多放行一格，否则首次保存会被当成外部修改。
    const uint64_t creationStep = lastObserved_.presetsNotifySeq == 0u ? 1u : 0u;
    const uint64_t step = (expectedMaxStep > 0u ? expectedMaxStep : 1u) + creationStep;
    const bool seqUninterrupted =
        (current.presetsNotifySeq == selfPresetsSeq) &&
        (selfPresetsSeq <= lastObserved_.presetsNotifySeq + step);
    const bool jsonUninterrupted =
        selfPresetsJsonSha256.isEmpty() || current.presetsJsonSha256 == selfPresetsJsonSha256;
    if (seqUninterrupted && jsonUninterrupted) {
        lastObserved_.presetsNotifySeq = current.presetsNotifySeq;
        lastObserved_.presetsNotifyMtimeNs = current.presetsNotifyMtimeNs;
        lastObserved_.presetsNotifySize = current.presetsNotifySize;
        lastObserved_.presetsJsonSha256 = current.presetsJsonSha256;
    } else {
        scheduleDebouncedCheck();
    }
}

void ExternalStoreWatcher::recordSelfWriteStamp(
    uint64_t selfEditsSeq,
    uint64_t expectedMaxStep
) {
    refreshWatchPaths();
    const StoreStamp current = captureCurrentStamp();
    if (!hasObserved_) {
        lastObserved_ = current;
        hasObserved_ = true;
        return;
    }
    // 序号从 0 到 1 可能是首次建库本身，还没见过库时多放行一格。
    const uint64_t creationStep = lastObserved_.editsNotifySeq == 0u ? 1u : 0u;
    const uint64_t step = (expectedMaxStep > 0u ? expectedMaxStep : 1u) + creationStep;
    const bool jsonUnchanged = (current.editsJsonSha256 == lastObserved_.editsJsonSha256);
    const bool seqCovered =
        (current.editsNotifySeq == selfEditsSeq) &&
        (selfEditsSeq <= lastObserved_.editsNotifySeq + step ||
         consumeCoveredSelfEditsJump(lastObserved_.editsNotifySeq, selfEditsSeq));
    if (seqCovered && jsonUnchanged) {
        lastObserved_.editsNotifySeq = current.editsNotifySeq;
        lastObserved_.editsNotifyMtimeNs = current.editsNotifyMtimeNs;
        lastObserved_.editsNotifySize = current.editsNotifySize;
        lastObserved_.editsJsonSha256 = current.editsJsonSha256;
        std::lock_guard<std::mutex> lock(selfWriteMutex_);
        selfEditsTransitions_.erase(
            std::remove_if(
                selfEditsTransitions_.begin(),
                selfEditsTransitions_.end(),
                [selfEditsSeq](const std::pair<uint64_t, uint64_t>& tr) { return tr.second <= selfEditsSeq; }
            ),
            selfEditsTransitions_.end()
        );
    } else {
        scheduleDebouncedCheck();
    }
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
        root.filePath(QStringLiteral("Presets/presets.json")),
        root.filePath(QStringLiteral("Presets/presets.db-wal")),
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
    bool editsChanged = current.editsDifferFrom(lastObserved_);
    if (editsChanged && current.editsJsonSha256 == lastObserved_.editsJsonSha256) {
        if (current.editsNotifySeq > lastObserved_.editsNotifySeq &&
            consumeCoveredSelfEditsJump(lastObserved_.editsNotifySeq, current.editsNotifySeq)) {
            editsChanged = false;
        }
    }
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
