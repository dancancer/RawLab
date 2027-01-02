#pragma once

#include "LookPreviewCache.h"
#include "../DevelopWorker.h"

#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_set>

namespace rawlab {

class DevelopController;

// 外观与大师配方实时小图控制器：负责可视项优先级、单槽串行调度、主画面让路、
// 失焦/收起/换照暂停与有界 LRU 缓存。
class LookPreviewController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(bool panelVisible READ panelVisible WRITE setPanelVisible NOTIFY stateChanged)
    Q_PROPERTY(bool recipesExpanded READ recipesExpanded WRITE setRecipesExpanded NOTIFY stateChanged)
    Q_PROPERTY(bool bundledExpanded READ bundledExpanded WRITE setBundledExpanded NOTIFY stateChanged)
    Q_PROPERTY(bool windowActive READ windowActive WRITE setWindowActive NOTIFY stateChanged)
    Q_PROPERTY(bool livePreviewsEnabled READ livePreviewsEnabled WRITE setLivePreviewsEnabled NOTIFY livePreviewsEnabledChanged)
    Q_PROPERTY(int refreshDebounceMs READ refreshDebounceMs NOTIFY stateChanged)
    Q_PROPERTY(QString neutralBundledLookId READ neutralBundledLookId CONSTANT)

public:
    explicit LookPreviewController(DevelopController* owner);
    ~LookPreviewController() override;

    bool panelVisible() const noexcept { return panelVisible_; }
    bool recipesExpanded() const noexcept { return recipesExpanded_; }
    bool bundledExpanded() const noexcept { return bundledExpanded_; }
    bool windowActive() const noexcept { return windowActive_; }
    bool livePreviewsEnabled() const noexcept { return livePreviewsEnabled_; }
    int refreshDebounceMs() const noexcept { return debounceMs_; }
    QString neutralBundledLookId() const { return LookPreviewPlan::kNeutralBundledLookId; }

    Q_INVOKABLE void setPanelVisible(bool visible);
    Q_INVOKABLE void setRecipesExpanded(bool expanded);
    Q_INVOKABLE void setBundledExpanded(bool expanded);
    Q_INVOKABLE void setWindowActive(bool active);
    Q_INVOKABLE void setLivePreviewsEnabled(bool enabled);
    Q_INVOKABLE void toggleLivePreviews();
    Q_INVOKABLE void setVisibleMasterRecipeIds(const QStringList& ids);
    Q_INVOKABLE void setVisibleBundledLookIds(const QStringList& ids);
    Q_INVOKABLE void setFilteredBundledLookIds(const QStringList& ids);
    Q_INVOKABLE void pauseBundledPreviewsForFilter();
    Q_INVOKABLE void clearForMemoryPressure();
    Q_INVOKABLE void invalidateBundledLook(const QString& lookId);

    void setDataDir(const QString& dataDir);
    QString settingsPath() const;

    QImage liveImage(LookPreviewDomain domain, const QString& itemId) const;
    bool hasLiveImage(LookPreviewDomain domain, const QString& itemId) const;

    // 供 DevelopController 在生命周期与渲染事件中联动。
    void onPhotoClearedOrSwitched();
    void onMainRenderScheduled(bool interactive);
    void onMainFrameSettled();
    void onBusyWorkStarted();
    void onEditorIdle();
    void onCatalogChanged();
    void onDisplayColorChanged();
    void handleWorkerResult(const LookPreviewResult& result);

    // 供测试与性能基准直接检查队列、上限、调度次数与缓存状态。
    bool isRunning() const noexcept { return activeRequestId_ != 0u; }
    bool isDebounceActive() const noexcept { return debounceTimer_.isActive(); }
    uint64_t renderDispatchCount() const noexcept { return renderDispatchCount_; }
    size_t cachedCount() const noexcept { return cache_.totalCount(); }
    void setMaxCachedEntries(size_t maxEntries);
    void setRefreshDebounceMs(int ms);
    void setNeighborPadding(int padding);
    QStringList pendingMasterRecipeIds() const;
    QStringList pendingBundledLookIds() const;
    void scheduleActivePreviews(bool immediate);

signals:
    void stateChanged();
    void livePreviewsEnabledChanged();
    void previewUpdated(int domain, const QString& itemId);
    void previewsReset();

private:
    QString currentSourceId() const;
    std::optional<std::pair<double, double>> currentAsShotWb() const;
    DisplayColorPipelineConfig currentColorPipeline() const;
    std::optional<LookPreviewBaselineKey> currentKey(LookPreviewDomain domain) const;
    QStringList orderedMasterRecipeIds() const;
    QStringList orderedBundledLookIds() const;
    std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> protectedVisibleItems() const;

    // 统一把“开关关闭”视为面板不可见的同类条件，避免在各处分散判断。
    bool isEffectivePanelVisible() const noexcept { return livePreviewsEnabled_ && panelVisible_ && windowActive_; }
    bool isDomainPanelActive(LookPreviewDomain domain) const noexcept;
    bool hasPendingWork() const;
    int retryDelayMs() const noexcept;
    bool canPump() const;
    void applyLivePreviewsEnabled(bool enabled, bool persist);
    void cancelInFlightWork();
    void syncDomainKeys(bool onlyActive);
    void armRetryIfPending();
    void schedulePump(bool immediate);
    void pumpNext();

    DevelopController* owner_ = nullptr;
    QString dataDir_;
    LookPreviewCache cache_;
    QTimer debounceTimer_;
    int debounceMs_ = LookPreviewPlan::kRefreshDebounceMs;
    int neighborPadding_ = LookPreviewPlan::kDefaultNeighborPadding;

    bool livePreviewsEnabled_ = true;
    bool panelVisible_ = false;
    bool recipesExpanded_ = true;
    bool bundledExpanded_ = true;
    bool windowActive_ = true;

    QSet<QString> visibleMasterRecipeIds_;
    QSet<QString> visibleBundledLookIds_;
    QStringList filteredBundledCatalogIds_;
    bool hasFilteredBundledCatalog_ = false;
    bool bundledFilterPaused_ = false;
    QString activeItemId_;

    uint64_t nextRequestId_ = 0u;
    uint64_t activeRequestId_ = 0u;
    uint64_t cancelEpoch_ = 0u;
    uint64_t renderDispatchCount_ = 0u;
    bool activeHasMaster_ = false;
    std::optional<LookPreviewBaselineKey> activeJobKey_;
    uint64_t activeJobGeneration_ = 0u;
};

}  // namespace rawlab
