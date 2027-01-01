#include "SharedEditStore.h"
#include "EditStoreServices.h"
#include "../EditStoreBridge.h"

#include <QDir>

#include <string>
#include <unordered_map>
#include <vector>

namespace rawlab {
namespace {

struct StorePoolState {
    std::mutex mutex;
    std::unordered_map<std::string, std::weak_ptr<SharedEditStore>> handles;
    std::unordered_map<std::string, bool> sessionContentDecisions;
};

StorePoolState& poolState() {
    static StorePoolState state;
    return state;
}

}  // namespace

QString SharedEditStore::normalizeDataDir(const QString& dataDir) {
    const QString trimmed = dataDir.trimmed();
    if (trimmed.isEmpty()) {
        return QDir::cleanPath(EditStoreBridge::defaultXdgDataDir());
    }
    return QDir::cleanPath(QDir(trimmed).absolutePath());
}

SharedEditStore::SharedEditStore(QString normalizedDataDir, sony2fuji_store* store)
    : dataDir_(std::move(normalizedDataDir)), store_(store) {}

SharedEditStore::~SharedEditStore() {
    stopBackgroundWork();
    if (store_ != nullptr) {
        sony2fuji_store_close(store_);
        store_ = nullptr;
    }
}

std::shared_ptr<SharedEditStore> SharedEditStore::acquire(const QString& dataDir, QString* errorOut) {
    const QString normalized = normalizeDataDir(dataDir);
    const std::string key = normalized.toStdString();

    auto& pool = poolState();
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        auto it = pool.handles.find(key);
        if (it != pool.handles.end()) {
            if (auto existing = it->second.lock()) {
                return existing;
            }
            pool.handles.erase(it);
        }
    }

    QDir().mkpath(QDir(normalized).filePath(QStringLiteral("Edits")));
    sony2fuji_store* raw = nullptr;
    const QByteArray dirUtf8 = normalized.toUtf8();
    const sony2fuji_status openSt = sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &raw);
    if (openSt != SONY2FUJI_STATUS_OK || raw == nullptr) {
        if (errorOut != nullptr) {
            const char* msg = sony2fuji_store_last_error(nullptr);
            *errorOut = (msg != nullptr && *msg != '\0')
                ? QString::fromUtf8(msg)
                : QStringLiteral("Failed to open edit store");
        }
        return {};
    }

    // 旧数据迁移只在句柄第一次建立时执行一次。
    sony2fuji_blob migBlob{};
    (void)sony2fuji_store_migrate_legacy(raw, &migBlob);
    sony2fuji_release_blob(&migBlob);

    std::shared_ptr<SharedEditStore> created(new SharedEditStore(normalized, raw));
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        auto it = pool.handles.find(key);
        if (it != pool.handles.end()) {
            if (auto existing = it->second.lock()) {
                // 并发首次打开：让晚到的实例析构关闭多余句柄，保持全进程单句柄。
                return existing;
            }
        }
        pool.handles[key] = created;
    }
    return created;
}

void SharedEditStore::releaseForDataDir(const QString& dataDir) {
    const QString normalized = normalizeDataDir(dataDir);
    const std::string key = normalized.toStdString();
    std::shared_ptr<SharedEditStore> target;
    {
        auto& pool = poolState();
        std::lock_guard<std::mutex> lock(pool.mutex);
        auto it = pool.handles.find(key);
        if (it != pool.handles.end()) {
            target = it->second.lock();
            pool.handles.erase(it);
        }
    }
    if (target) {
        target->stopBackgroundWork();
    }
}

void SharedEditStore::releaseAll() {
    std::vector<std::shared_ptr<SharedEditStore>> active;
    {
        auto& pool = poolState();
        std::lock_guard<std::mutex> lock(pool.mutex);
        active.reserve(pool.handles.size());
        for (auto& kv : pool.handles) {
            if (auto ptr = kv.second.lock()) {
                active.push_back(std::move(ptr));
            }
        }
        pool.handles.clear();
    }
    for (auto& store : active) {
        store->stopBackgroundWork();
    }
}

std::optional<bool> SharedEditStore::sessionContentChangedDecision(const QString& dataDir) {
    const std::string key = normalizeDataDir(dataDir).toStdString();
    auto& pool = poolState();
    std::lock_guard<std::mutex> lock(pool.mutex);
    auto it = pool.sessionContentDecisions.find(key);
    if (it == pool.sessionContentDecisions.end()) {
        return std::nullopt;
    }
    return it->second;
}

void SharedEditStore::setSessionContentChangedDecision(const QString& dataDir, std::optional<bool> adoptPrevious) {
    const std::string key = normalizeDataDir(dataDir).toStdString();
    auto& pool = poolState();
    std::lock_guard<std::mutex> lock(pool.mutex);
    if (adoptPrevious.has_value()) {
        pool.sessionContentDecisions[key] = *adoptPrevious;
    } else {
        pool.sessionContentDecisions.erase(key);
    }
}

std::optional<uint64_t> SharedEditStore::editsNotifySequence() const {
    if (store_ == nullptr) {
        return std::nullopt;
    }
    uint64_t seq = 0u;
    if (sony2fuji_store_notify_sequence(store_, 0u, &seq) == SONY2FUJI_STATUS_OK) {
        return seq;
    }
    return std::nullopt;
}

QString SharedEditStore::lastErrorOr(const QString& fallback) const {
    const char* msg = sony2fuji_store_last_error(store_);
    if (msg != nullptr && *msg != '\0') {
        return QString::fromUtf8(msg);
    }
    return fallback;
}

uint64_t SharedEditStore::addSelfWriteObserver(SelfWriteObserver observer) {
    if (!observer) {
        return 0u;
    }
    std::lock_guard<std::mutex> lock(observersMutex_);
    const uint64_t id = nextObserverId_++;
    observers_.emplace(id, std::move(observer));
    return id;
}

void SharedEditStore::removeSelfWriteObserver(uint64_t observerId) {
    if (observerId == 0u) {
        return;
    }
    std::lock_guard<std::mutex> lock(observersMutex_);
    observers_.erase(observerId);
}

void SharedEditStore::notifySelfWrite(uint64_t seqBefore, uint64_t seqAfter, bool isUserWrite) {
    std::vector<SelfWriteObserver> snapshot;
    {
        std::lock_guard<std::mutex> lock(observersMutex_);
        snapshot.reserve(observers_.size());
        for (const auto& kv : observers_) {
            snapshot.push_back(kv.second);
        }
    }
    for (const auto& fn : snapshot) {
        if (fn) {
            fn(seqBefore, seqAfter, isUserWrite);
        }
    }
    if (isUserWrite) {
        EditStoreBackfillService::shared().notifyStoreDidWrite(this);
    }
}

void SharedEditStore::stopBackgroundWork() {
    EditStoreBackfillService::shared().stopForStore(this);
}

}  // namespace rawlab
