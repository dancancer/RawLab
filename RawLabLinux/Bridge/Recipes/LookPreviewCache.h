#pragma once

#include "../CatalogModels.h"
#include "../../Viewport/LinuxColorMonitor.h"

#include <QImage>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rawlab {

// 实时小图所属分组：大师配方与内置外观共用同一套调度、取消与有界缓存。
enum class LookPreviewDomain : int {
    MasterRecipe = 0,
    BundledLook = 1
};

struct LookPreviewItemId {
    LookPreviewDomain domain = LookPreviewDomain::BundledLook;
    QString itemId;

    bool operator==(const LookPreviewItemId& other) const noexcept {
        return domain == other.domain && itemId == other.itemId;
    }
};

struct LookPreviewItemIdHash {
    size_t operator()(const LookPreviewItemId& item) const noexcept {
        const size_t h1 = std::hash<int>{}(static_cast<int>(item.domain));
        const size_t h2 = static_cast<size_t>(qHash(item.itemId));
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

// 决定一组实时小图像素的基线键：同一张照片里只换选中外观时不变化，命中缓存免重算；
// 改曝光、白平衡、裁切、局部调整、外观强度（内置外观）或色彩配置时变化。
struct LookPreviewBaselineKey {
    QString sourceId;
    bool isRaster = false;
    bool isX3f = false;
    bool analogAvailable = false;
    // SdrDevelopParams::operator== 在 lookPath 为空时会把 lookStrength 归为 1.0，因此这里单独比较强度。
    float lookStrength = 1.0f;
    DisplayColorPipelineConfig colorPipeline{};
    DarkroomState baselineState{};

    bool operator==(const LookPreviewBaselineKey& other) const noexcept;
    bool operator!=(const LookPreviewBaselineKey& other) const noexcept { return !(*this == other); }
};

struct PrioritizedPreviewWindow {
    QStringList visible;
    QStringList nearby;
};

struct LookPreviewPlan {
    static constexpr uint32_t kThumbnailLongEdge = 192u;
    static constexpr int kRefreshDebounceMs = 200;
    static constexpr int kDefaultNeighborPadding = 6;
    static constexpr size_t kDefaultMaxCachedEntries = 48u;
    static inline const QString kNeutralBundledLookId = QStringLiteral("__neutral__");

    // 按“点选内置外观后”的规则构建归一化基线状态（保留裁切、白平衡、曝光、蒙版、外观强度等用户调整，去掉当前外观和大师配方）。
    static DarkroomState buildBundledLookBaseline(
        const DarkroomState& base,
        bool isRaster,
        bool isX3f,
        bool analogAvailable,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    // 基于当前照片状态构建指定内置外观的小图渲染参数，与点选该外观后一致。
    static DarkroomState buildBundledLookPreviewState(
        const DarkroomState& base,
        const BundledLookInfo& look,
        bool isRaster,
        bool isX3f,
        bool analogAvailable,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    // 按“点选大师配方后”的规则构建归一化基线状态（保留会继承的 5 项基础值、几何、镜头、细节、暗角、局部蒙版与污点修复，清掉配方风格项）。
    static DarkroomState buildMasterRecipeBaseline(
        const DarkroomState& base,
        bool isRaster,
        bool isX3f,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    // 基于当前照片状态构建指定大师配方的小图渲染参数，复用点选时的 applyMasterRecipeToState 规则。
    static DarkroomState buildMasterRecipePreviewState(
        const DarkroomState& base,
        const MasterRecipeInfo& recipe,
        bool isRaster,
        bool isX3f,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    static std::optional<LookPreviewBaselineKey> makeBundledLookKey(
        const QString& sourceId,
        const DarkroomState& base,
        bool isRaster,
        bool isX3f,
        bool analogAvailable,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    static std::optional<LookPreviewBaselineKey> makeMasterRecipeKey(
        const QString& sourceId,
        const DarkroomState& base,
        bool isRaster,
        bool isX3f,
        bool analogAvailable,
        const DisplayColorPipelineConfig& colorPipeline,
        std::optional<std::pair<double, double>> asShotWb
    );

    // 按可视项优先、其次紧邻可视区前后若干项排序；远离可视区的项不进入队列。
    static PrioritizedPreviewWindow prioritizedWindow(
        const QStringList& orderedIds,
        const QSet<QString>& visibleIds,
        int neighborPadding = kDefaultNeighborPadding
    );
};

// 大师配方与内置外观共用的有界 LRU 小图缓存与待算状态跟踪器。
// 同照片改参数时保留旧图并标为待更新，算好逐张替换；换照片、内存吃紧或失败时立即清掉。
class LookPreviewCache {
public:
    explicit LookPreviewCache(size_t maxEntries = LookPreviewPlan::kDefaultMaxCachedEntries);

    size_t maxEntries() const noexcept { return maxEntries_; }
    void setMaxEntries(size_t maxEntries);

    size_t totalCount() const noexcept { return entries_.size(); }
    size_t domainCount(LookPreviewDomain domain) const noexcept;

    const std::optional<LookPreviewBaselineKey>& key(LookPreviewDomain domain) const noexcept;
    uint64_t generation(LookPreviewDomain domain) const noexcept;

    QImage imageFor(LookPreviewDomain domain, const QString& itemId, const QString& currentSourceId) const;
    bool hasImage(LookPreviewDomain domain, const QString& itemId) const;
    bool isStale(LookPreviewDomain domain, const QString& itemId) const;
    bool hasFailed(LookPreviewDomain domain, const QString& itemId) const;

    void clear();
    void cancelInFlight(std::optional<LookPreviewDomain> domain = std::nullopt);

    // 同步基线键：同一张照片仅改参数时保留旧图并标为待更新，换照片或清空时立即清掉该组旧图。
    // outClearedImages 为 true 表示至少有已有旧图被直接清掉（需要立刻通知界面退回占位）。
    bool syncKey(
        LookPreviewDomain domain,
        const std::optional<LookPreviewBaselineKey>& nextKey,
        bool* outClearedImages = nullptr
    );

    // 外观被删除、替换或目录重载失效时，立即清除受影响条目的缓存。
    bool invalidateItems(LookPreviewDomain domain, const QSet<QString>& itemIds);
    // 仅保留仍在有效目录里的条目，清除已移除或不可用条目的缓存与失败记录。
    bool retainValidItems(LookPreviewDomain domain, const QSet<QString>& validIds);

    // 将当前可见项标为最近使用，降低被 LRU 提前淘汰的概率。
    void touchVisible(const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& items);

    bool accept(
        LookPreviewDomain domain,
        const QString& itemId,
        const QImage& image,
        uint64_t generation,
        const LookPreviewBaselineKey& key,
        const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible = {}
    );

    bool markFailed(
        LookPreviewDomain domain,
        const QString& itemId,
        uint64_t generation,
        const LookPreviewBaselineKey& key,
        bool* outRemovedExisting = nullptr
    );

    std::optional<LookPreviewItemId> nextPendingItem(
        bool masterPanelActive,
        const QStringList& orderedMasterIds,
        const QSet<QString>& visibleMasterIds,
        bool bundledPanelActive,
        const QStringList& orderedBundledIds,
        const QSet<QString>& visibleBundledIds,
        int neighborPadding = LookPreviewPlan::kDefaultNeighborPadding
    ) const;

    QStringList pendingIds(
        LookPreviewDomain domain,
        bool panelActive,
        const QStringList& orderedIds,
        const QSet<QString>& visibleIds,
        int neighborPadding = LookPreviewPlan::kDefaultNeighborPadding
    ) const;

private:
    struct Entry {
        QImage image;
        uint64_t lastUsed = 0u;
        bool stale = false;
    };

    struct DomainState {
        std::optional<LookPreviewBaselineKey> key;
        uint64_t generation = 0u;
        QSet<QString> failedIds;
    };

    DomainState& domainState(LookPreviewDomain domain) noexcept;
    const DomainState& domainState(LookPreviewDomain domain) const noexcept;
    bool needsRender(const LookPreviewItemId& item) const;
    void insertEntry(
        const LookPreviewItemId& item,
        const QImage& image,
        const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible
    );
    void evictIfNeeded(
        const LookPreviewItemId* keepItem,
        const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible
    );

    size_t maxEntries_ = LookPreviewPlan::kDefaultMaxCachedEntries;
    DomainState masterState_{};
    DomainState bundledState_{};
    std::unordered_map<LookPreviewItemId, Entry, LookPreviewItemIdHash> entries_;
    uint64_t clock_ = 0u;
};

}  // namespace rawlab
