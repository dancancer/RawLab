#pragma once

#include "sony2fuji_c.h"
#include "sony2fuji_photo_identity.h"
#include "sony2fuji_store_backup.h"

#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace rawlab {

// 整个进程对同一个数据目录共用一个常驻 sony2fuji_store 句柄：
// 首次建立时只做一次旧数据迁移；退出、换目录或测试删临时目录时可明确释放。
// 核心内部自己加锁，调用方绝不能在外部再套 ioMutex_ 包住 resolve / backfill_step / backup_if_due。
class SharedEditStore : public std::enable_shared_from_this<SharedEditStore> {
public:
    using SelfWriteObserver = std::function<void(uint64_t seqBefore, uint64_t seqAfter, bool isUserWrite)>;

    ~SharedEditStore();

    SharedEditStore(const SharedEditStore&) = delete;
    SharedEditStore& operator=(const SharedEditStore&) = delete;

    // 按规范化后的数据目录取得常驻句柄；数据库打不开时返回空指针（不缓存失败句柄）。
    static std::shared_ptr<SharedEditStore> acquire(const QString& dataDir, QString* errorOut = nullptr);

    // 换目录、退出应用或测试清理临时目录时主动从池中摘除并停掉后台任务。
    static void releaseForDataDir(const QString& dataDir);
    static void releaseAll();

    static QString normalizeDataDir(const QString& dataDir);

    // 本会话内勾选“其余照片也这样处理”后的决断，按规范化数据目录隔离；缩略图、导出、同步共用。
    static std::optional<bool> sessionContentChangedDecision(const QString& dataDir);
    static void setSessionContentChangedDecision(const QString& dataDir, std::optional<bool> adoptPrevious);

    const QString& dataDir() const noexcept { return dataDir_; }
    sony2fuji_store* rawHandle() const noexcept { return store_; }
    bool isOpen() const noexcept { return store_ != nullptr; }

    // 读取编辑域通知序号；失败时返回 std::nullopt。
    std::optional<uint64_t> editsNotifySequence() const;
    QString lastErrorOr(const QString& fallback) const;

    // 登记或取消“本进程写入”观察者（供 ExternalStoreWatcher、补算与每日备份使用）。
    // 约定：回调在持有 observersMutex_ 时同步调用，回调内只允许做轻量登记或投递任务，禁止增删观察者；
    // 因此 removeSelfWriteObserver 返回后，保证不再有任何已移除的回调仍在执行。
    uint64_t addSelfWriteObserver(SelfWriteObserver observer);
    void removeSelfWriteObserver(uint64_t observerId);

    // 通知所有观察者本进程刚刚推进了编辑库序号。
    // isUserWrite 为真表示用户/代理/同步/快照等真正写库；为假表示 resolve 自动接回或刷新身份。
    void notifySelfWrite(uint64_t seqBefore, uint64_t seqAfter, bool isUserWrite);

    // 通知该数据目录关联的后台补算与备份任务立刻停止并等待正在进行的调用结束。
    void stopBackgroundWork();

private:
    explicit SharedEditStore(QString normalizedDataDir, sony2fuji_store* store);

    QString dataDir_;
    sony2fuji_store* store_ = nullptr;

    mutable std::mutex observersMutex_;
    uint64_t nextObserverId_ = 1u;
    std::unordered_map<uint64_t, SelfWriteObserver> observers_;
};

}  // namespace rawlab
