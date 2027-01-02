#include "LookPreviewController.h"

#include "../DevelopController.h"
#include "../Loupe/LoupeController.h"
#include "../AiDenoise/AiDenoiseController.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace rawlab {
namespace {

constexpr QLatin1StringView kLivePreviewsKey("live_previews");

// 读取本机习惯文件：不存在时得到空对象，软链接或内容损坏时返回 false。
bool loadSettingsObject(const QString& path, QJsonObject& out) {
    out = {};
    const QFileInfo info(path);
    if (info.isSymLink()) return false;
    if (!info.exists()) return true;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return false;
    out = doc.object();
    return true;
}

bool saveSettingsObject(const QString& path, const QJsonObject& obj) {
    const QFileInfo info(path);
    if (info.isSymLink()) return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

}  // namespace

LookPreviewController::LookPreviewController(DevelopController* owner)
    : QObject(owner), owner_(owner) {
    debounceTimer_.setSingleShot(true);
    debounceTimer_.setInterval(debounceMs_);
    connect(&debounceTimer_, &QTimer::timeout, this, [this] {
        pumpNext();
    });

    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            setWindowActive(st == Qt::ApplicationActive);
        });
    }
}

LookPreviewController::~LookPreviewController() {
    debounceTimer_.stop();
    cancelInFlightWork();
}

void LookPreviewController::setPanelVisible(bool visible) {
    if (panelVisible_ == visible) {
        if (visible) scheduleActivePreviews(true);
        return;
    }
    panelVisible_ = visible;
    emit stateChanged();
    if (visible) {
        scheduleActivePreviews(true);
    } else {
        debounceTimer_.stop();
        cancelInFlightWork();
        cache_.cancelInFlight();
    }
}

void LookPreviewController::setRecipesExpanded(bool expanded) {
    if (recipesExpanded_ == expanded) return;
    recipesExpanded_ = expanded;
    emit stateChanged();
    if (expanded) {
        if (panelVisible_) scheduleActivePreviews(true);
    } else {
        visibleMasterRecipeIds_.clear();
        cache_.cancelInFlight(LookPreviewDomain::MasterRecipe);
        if (activeRequestId_ != 0u && activeHasMaster_) {
            cancelInFlightWork();
        }
        if (bundledExpanded_ && hasPendingWork()) {
            schedulePump(true);
        } else if (!hasPendingWork()) {
            debounceTimer_.stop();
        }
    }
}

void LookPreviewController::setBundledExpanded(bool expanded) {
    if (bundledExpanded_ == expanded) return;
    bundledExpanded_ = expanded;
    emit stateChanged();
    if (expanded) {
        if (panelVisible_) scheduleActivePreviews(true);
    } else {
        visibleBundledLookIds_.clear();
        cache_.cancelInFlight(LookPreviewDomain::BundledLook);
        if (activeRequestId_ != 0u && !activeHasMaster_) {
            cancelInFlightWork();
        }
        if (recipesExpanded_ && hasPendingWork()) {
            schedulePump(true);
        } else if (!hasPendingWork()) {
            debounceTimer_.stop();
        }
    }
}

void LookPreviewController::setWindowActive(bool active) {
    if (windowActive_ == active) return;
    windowActive_ = active;
    emit stateChanged();
    if (active) {
        if (isEffectivePanelVisible()) scheduleActivePreviews(true);
    } else {
        debounceTimer_.stop();
        cancelInFlightWork();
        cache_.cancelInFlight();
    }
}

void LookPreviewController::setDataDir(const QString& dataDir) {
    dataDir_ = dataDir;
    QJsonObject settings;
    const bool loaded = !dataDir_.isEmpty() && loadSettingsObject(settingsPath(), settings);
    const QJsonValue val = loaded ? settings.value(kLivePreviewsKey) : QJsonValue();
    // 没存过、文件损坏或字段类型不对时一律默认打开。
    const bool enabled = val.isBool() ? val.toBool() : true;
    applyLivePreviewsEnabled(enabled, false);
}

QString LookPreviewController::settingsPath() const {
    return dataDir_.isEmpty() ? QString() : QDir(dataDir_).filePath(QStringLiteral("Looks/settings.json"));
}

void LookPreviewController::setLivePreviewsEnabled(bool enabled) {
    applyLivePreviewsEnabled(enabled, true);
}

void LookPreviewController::toggleLivePreviews() {
    setLivePreviewsEnabled(!livePreviewsEnabled_);
}

void LookPreviewController::applyLivePreviewsEnabled(bool enabled, bool persist) {
    if (persist && !dataDir_.isEmpty()) {
        QJsonObject settings;
        (void)loadSettingsObject(settingsPath(), settings);
        settings.insert(QStringLiteral("version"), 1);
        settings.insert(kLivePreviewsKey, enabled);
        if (QDir(dataDir_).mkpath(QStringLiteral("Looks"))) {
            (void)saveSettingsObject(settingsPath(), settings);
        }
    }
    if (livePreviewsEnabled_ == enabled) return;
    livePreviewsEnabled_ = enabled;
    emit livePreviewsEnabledChanged();
    emit stateChanged();
    if (!livePreviewsEnabled_) {
        clearForMemoryPressure();
    } else {
        scheduleActivePreviews(true);
    }
}

void LookPreviewController::setVisibleMasterRecipeIds(const QStringList& ids) {
    QSet<QString> next;
    for (const QString& id : ids) {
        if (!id.isEmpty()) next.insert(id);
    }
    if (next == visibleMasterRecipeIds_) return;
    visibleMasterRecipeIds_ = std::move(next);
    if (!visibleMasterRecipeIds_.isEmpty()) {
        std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> touched;
        for (const QString& id : visibleMasterRecipeIds_) {
            touched.insert(LookPreviewItemId{LookPreviewDomain::MasterRecipe, id});
        }
        cache_.touchVisible(touched);
        if (isDomainPanelActive(LookPreviewDomain::MasterRecipe)) {
            scheduleActivePreviews(true);
        }
    } else if (!hasPendingWork()) {
        debounceTimer_.stop();
    }
}

void LookPreviewController::setVisibleBundledLookIds(const QStringList& ids) {
    const bool wasPaused = bundledFilterPaused_;
    bundledFilterPaused_ = false;
    QSet<QString> next;
    for (const QString& id : ids) {
        if (!id.isEmpty()) next.insert(id);
    }
    if (next == visibleBundledLookIds_ && !wasPaused) return;
    visibleBundledLookIds_ = std::move(next);
    if (!visibleBundledLookIds_.isEmpty()) {
        std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> touched;
        for (const QString& id : visibleBundledLookIds_) {
            touched.insert(LookPreviewItemId{LookPreviewDomain::BundledLook, id});
        }
        cache_.touchVisible(touched);
        if (isDomainPanelActive(LookPreviewDomain::BundledLook)) {
            scheduleActivePreviews(true);
        }
    } else if (!hasPendingWork()) {
        debounceTimer_.stop();
    }
}

void LookPreviewController::setFilteredBundledLookIds(const QStringList& ids) {
    hasFilteredBundledCatalog_ = true;
    if (filteredBundledCatalogIds_ == ids) return;
    filteredBundledCatalogIds_ = ids;
    // 筛选后把不再在当前列表里的在途内置外观任务立即取消，避免白算隐藏项。
    if (activeRequestId_ != 0u && !activeHasMaster_ && !activeItemId_.isEmpty() &&
        !filteredBundledCatalogIds_.contains(activeItemId_)) {
        cancelInFlightWork();
    }
}

void LookPreviewController::pauseBundledPreviewsForFilter() {
    bundledFilterPaused_ = true;
    visibleBundledLookIds_.clear();
    if (activeRequestId_ != 0u && !activeHasMaster_) {
        cancelInFlightWork();
    }
    if (!hasPendingWork()) {
        debounceTimer_.stop();
    }
}

void LookPreviewController::clearForMemoryPressure() {
    debounceTimer_.stop();
    cancelInFlightWork();
    const bool hadAny = cache_.totalCount() > 0u;
    cache_.clear();
    if (hadAny) {
        emit previewsReset();
    }
}

void LookPreviewController::invalidateBundledLook(const QString& lookId) {
    if (lookId.isEmpty()) return;
    const bool removed = cache_.invalidateItems(LookPreviewDomain::BundledLook, {lookId});
    if (activeRequestId_ != 0u && !activeHasMaster_) {
        cancelInFlightWork();
    }
    if (removed) {
        emit previewUpdated(static_cast<int>(LookPreviewDomain::BundledLook), lookId);
    }
    if (isDomainPanelActive(LookPreviewDomain::BundledLook)) {
        scheduleActivePreviews(true);
    }
}

QImage LookPreviewController::liveImage(LookPreviewDomain domain, const QString& itemId) const {
    return cache_.imageFor(domain, itemId, currentSourceId());
}

bool LookPreviewController::hasLiveImage(LookPreviewDomain domain, const QString& itemId) const {
    return !liveImage(domain, itemId).isNull();
}

void LookPreviewController::onPhotoClearedOrSwitched() {
    debounceTimer_.stop();
    cancelInFlightWork();
    const bool hadAny = cache_.totalCount() > 0u;
    cache_.clear();
    if (hadAny) {
        emit previewsReset();
    }
}

void LookPreviewController::onMainRenderScheduled(bool interactive) {
    debounceTimer_.stop();
    cancelInFlightWork();
    // 同一张照片改参数时只把旧图标记为待更新并继续显示，不闪回图标；
    // 面板关闭或开关关着时直接跳过。
    if (isEffectivePanelVisible()) {
        syncDomainKeys(true);
    }
    (void)interactive;
}

void LookPreviewController::onMainFrameSettled() {
    if (!owner_ || !owner_->hasPhoto()) return;
    if (!isEffectivePanelVisible()) {
        return;
    }
    const bool hadMasterImages = cache_.domainCount(LookPreviewDomain::MasterRecipe) > 0u;
    const bool hadBundledImages = cache_.domainCount(LookPreviewDomain::BundledLook) > 0u;
    syncDomainKeys(true);
    // 刚打开照片且还没有任何缓存图时立即启动，改参数刷新旧图时走 200ms 防抖避免连续调整时频繁重算。
    const bool immediate = !hadMasterImages && !hadBundledImages;
    schedulePump(immediate);
}

void LookPreviewController::onBusyWorkStarted() {
    debounceTimer_.stop();
    cancelInFlightWork();
    // 只要还有待算项且面板可见、开关打开，先挂上重查计时器，忙完后不必依赖每个调用点各自叫醒。
    armRetryIfPending();
}

void LookPreviewController::onEditorIdle() {
    if (!owner_ || !owner_->hasPhoto() || !isEffectivePanelVisible()) return;
    syncDomainKeys(true);
    schedulePump(false);
}

void LookPreviewController::onCatalogChanged() {
    if (!owner_) return;
    // 直接对照有效目录清理已移除或不可用条目的缓存，覆盖屏外已缓存项。
    QSet<QString> availableBundled;
    availableBundled.insert(LookPreviewPlan::kNeutralBundledLookId);
    for (const auto& look : owner_->catalog().bundledLooks()) {
        if (look.available && !look.lutPath.isEmpty()) availableBundled.insert(look.id);
    }
    QSet<QString> availableRecipes;
    for (const auto& r : owner_->catalog().masterRecipes()) {
        if (!r.retired && !r.rawRecipe.isEmpty()) availableRecipes.insert(r.id);
    }

    bool anyRemoved = cache_.retainValidItems(LookPreviewDomain::BundledLook, availableBundled);
    if (cache_.retainValidItems(LookPreviewDomain::MasterRecipe, availableRecipes)) {
        anyRemoved = true;
    }

    if (anyRemoved) {
        emit previewsReset();
    }
    if (isEffectivePanelVisible()) {
        syncDomainKeys(true);
        schedulePump(true);
    }
}

void LookPreviewController::onDisplayColorChanged() {
    if (!isEffectivePanelVisible()) return;
    syncDomainKeys(true);
    schedulePump(false);
}

void LookPreviewController::setMaxCachedEntries(size_t maxEntries) {
    const size_t before = cache_.totalCount();
    cache_.setMaxEntries(maxEntries);
    if (cache_.totalCount() != before) {
        emit previewsReset();
    }
}

void LookPreviewController::setRefreshDebounceMs(int ms) {
    const int next = std::max(0, ms);
    if (debounceMs_ == next) return;
    debounceMs_ = next;
    debounceTimer_.setInterval(debounceMs_);
    emit stateChanged();
}

void LookPreviewController::setNeighborPadding(int padding) {
    neighborPadding_ = std::max(0, padding);
}

QStringList LookPreviewController::pendingMasterRecipeIds() const {
    return cache_.pendingIds(
        LookPreviewDomain::MasterRecipe,
        isDomainPanelActive(LookPreviewDomain::MasterRecipe),
        orderedMasterRecipeIds(),
        visibleMasterRecipeIds_,
        neighborPadding_
    );
}

QStringList LookPreviewController::pendingBundledLookIds() const {
    return cache_.pendingIds(
        LookPreviewDomain::BundledLook,
        isDomainPanelActive(LookPreviewDomain::BundledLook),
        orderedBundledLookIds(),
        visibleBundledLookIds_,
        neighborPadding_
    );
}

void LookPreviewController::scheduleActivePreviews(bool immediate) {
    if (!owner_ || !owner_->hasPhoto()) {
        onPhotoClearedOrSwitched();
        return;
    }
    if (!isEffectivePanelVisible()) {
        debounceTimer_.stop();
        cancelInFlightWork();
        return;
    }
    syncDomainKeys(true);
    schedulePump(immediate);
}

void LookPreviewController::handleWorkerResult(const LookPreviewResult& result) {
    const bool matchesActive = (result.requestId != 0u && result.requestId == activeRequestId_);
    if (matchesActive) {
        activeRequestId_ = 0u;
    }

    const auto domain = static_cast<LookPreviewDomain>(result.domain);
    const QString itemId = QString::fromStdString(result.itemId);
    if (matchesActive && activeJobKey_.has_value()) {
        const LookPreviewBaselineKey expectedKey = *activeJobKey_;
        const uint64_t expectedGen = activeJobGeneration_;
        activeJobKey_.reset();
        activeJobGeneration_ = 0u;

        if (!result.cancelled) {
            if (!result.image.isNull()) {
                if (cache_.accept(domain, itemId, result.image, expectedGen, expectedKey, protectedVisibleItems())) {
                    emit previewUpdated(result.domain, itemId);
                }
            } else {
                bool removedExisting = false;
                if (cache_.markFailed(domain, itemId, expectedGen, expectedKey, &removedExisting) && removedExisting) {
                    emit previewUpdated(result.domain, itemId);
                }
            }
        }
    }

    // 单槽串行：上一张结束后若主画面仍然空闲，立刻继续算下一张。
    pumpNext();
}

void LookPreviewController::pumpNext() {
    if (!owner_ || !owner_->worker_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        debounceTimer_.stop();
        return;
    }
    if (!isEffectivePanelVisible() || (!recipesExpanded_ && !bundledExpanded_)) {
        debounceTimer_.stop();
        return;
    }
    if (activeRequestId_ != 0u) return;

    if (!canPump()) {
        // 暂时不能算但还有待算项时，沿用现有计时器稍后再看一眼；算完或无待算项则停下计时器。
        armRetryIfPending();
        return;
    }

    syncDomainKeys(true);

    const bool masterActive = isDomainPanelActive(LookPreviewDomain::MasterRecipe);
    const bool bundledActive = isDomainPanelActive(LookPreviewDomain::BundledLook);
    if (!masterActive && !bundledActive) {
        debounceTimer_.stop();
        return;
    }

    const std::optional<LookPreviewItemId> next = cache_.nextPendingItem(
        masterActive,
        orderedMasterRecipeIds(),
        visibleMasterRecipeIds_,
        bundledActive,
        orderedBundledLookIds(),
        visibleBundledLookIds_,
        neighborPadding_
    );
    if (!next.has_value()) {
        debounceTimer_.stop();
        return;
    }

    const auto domain = next->domain;
    const auto keyOpt = cache_.key(domain);
    const auto curKey = currentKey(domain);
    if (!keyOpt.has_value() || !curKey.has_value() || *keyOpt != *curKey) {
        return;
    }

    const uint64_t generation = cache_.generation(domain);
    const DisplayColorPipelineConfig colorCfg = currentColorPipeline();
    const auto asShotWb = currentAsShotWb();

    LookPreviewJob job{};
    job.requestId = ++nextRequestId_;
    job.photoEpoch = owner_->photoEpoch_;
    job.cancelEpoch = cancelEpoch_;
    job.domain = static_cast<int>(domain);
    job.itemId = next->itemId.toStdString();
    job.photoPath = owner_->currentPath_.toStdString();
    job.colorPipeline = colorCfg;
    job.longEdge = LookPreviewPlan::kThumbnailLongEdge;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    job.ai = owner_->ai_ ? owner_->ai_->sessionConfig() : AiSessionConfig{};

    if (domain == LookPreviewDomain::MasterRecipe) {
        const MasterRecipeInfo* recipe = owner_->catalog_.findMasterRecipe(next->itemId);
        if (recipe == nullptr || recipe->retired || recipe->rawRecipe.isEmpty()) {
            bool removed = false;
            if (cache_.markFailed(domain, next->itemId, generation, *keyOpt, &removed) && removed) {
                emit previewUpdated(static_cast<int>(domain), next->itemId);
            }
            pumpNext();
            return;
        }
        const DarkroomState previewState = LookPreviewPlan::buildMasterRecipePreviewState(
            owner_->state_, *recipe, owner_->isRasterPhoto_, owner_->isX3fPhoto_, colorCfg, asShotWb
        );
        job.params = previewState.params;
        job.editStateJson = buildSessionEditStateJson(
            previewState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr
        );
    } else if (next->itemId == LookPreviewPlan::kNeutralBundledLookId) {
        // “中性”格子复用内置外观基线（去掉外观与配方，保留照片当前曝光/白平衡/裁切/蒙版等调整）。
        const DarkroomState previewState = LookPreviewPlan::buildBundledLookBaseline(
            owner_->state_,
            owner_->isRasterPhoto_,
            owner_->isX3fPhoto_,
            owner_->catalog_.analogAvailable(),
            colorCfg,
            asShotWb
        );
        job.params = previewState.params;
        if (previewState.requiresJsonCommit()) {
            job.editStateJson = buildSessionEditStateJson(
                previewState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr
            );
        }
    } else {
        const BundledLookInfo* look = owner_->catalog_.findBundledLook(next->itemId);
        if (look == nullptr || !look->available || look->lutPath.isEmpty() || !QFileInfo::exists(look->lutPath)) {
            bool removed = false;
            if (cache_.markFailed(domain, next->itemId, generation, *keyOpt, &removed) && removed) {
                emit previewUpdated(static_cast<int>(domain), next->itemId);
            }
            pumpNext();
            return;
        }
        const DarkroomState previewState = LookPreviewPlan::buildBundledLookPreviewState(
            owner_->state_,
            *look,
            owner_->isRasterPhoto_,
            owner_->isX3fPhoto_,
            owner_->catalog_.analogAvailable(),
            colorCfg,
            asShotWb
        );
        job.params = previewState.params;
        if (previewState.requiresJsonCommit()) {
            job.editStateJson = buildSessionEditStateJson(
                previewState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr
            );
        }
    }

    activeRequestId_ = job.requestId;
    activeHasMaster_ = (domain == LookPreviewDomain::MasterRecipe);
    activeItemId_ = next->itemId;
    activeJobKey_ = *keyOpt;
    activeJobGeneration_ = generation;
    ++renderDispatchCount_;
    owner_->worker_->enqueueLookPreview(std::move(job));
}

QString LookPreviewController::currentSourceId() const {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) return {};
    return QStringLiteral("%1#%2").arg(owner_->currentPath_).arg(owner_->photoEpoch_);
}

std::optional<std::pair<double, double>> LookPreviewController::currentAsShotWb() const {
    if (!owner_ || owner_->isRasterPhoto_ || !owner_->hasAsShotWb_) return std::nullopt;
    return std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
}

DisplayColorPipelineConfig LookPreviewController::currentColorPipeline() const {
    return (owner_ && owner_->loupe_) ? owner_->loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
}

std::optional<LookPreviewBaselineKey> LookPreviewController::currentKey(LookPreviewDomain domain) const {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) return std::nullopt;
    const QString srcId = currentSourceId();
    const DisplayColorPipelineConfig colorCfg = currentColorPipeline();
    const auto wb = currentAsShotWb();
    if (domain == LookPreviewDomain::MasterRecipe) {
        return LookPreviewPlan::makeMasterRecipeKey(
            srcId,
            owner_->state_,
            owner_->isRasterPhoto_,
            owner_->isX3fPhoto_,
            owner_->catalog_.analogAvailable(),
            colorCfg,
            wb
        );
    }
    return LookPreviewPlan::makeBundledLookKey(
        srcId,
        owner_->state_,
        owner_->isRasterPhoto_,
        owner_->isX3fPhoto_,
        owner_->catalog_.analogAvailable(),
        colorCfg,
        wb
    );
}

QStringList LookPreviewController::orderedMasterRecipeIds() const {
    QStringList ids;
    if (!owner_) return ids;
    for (const auto& r : owner_->catalog_.masterRecipes()) {
        if (!r.retired) ids.append(r.id);
    }
    return ids;
}

QStringList LookPreviewController::orderedBundledLookIds() const {
    if (hasFilteredBundledCatalog_) {
        return filteredBundledCatalogIds_;
    }
    QStringList ids;
    if (!owner_) return ids;
    ids.append(LookPreviewPlan::kNeutralBundledLookId);
    for (const auto& look : owner_->catalog_.bundledLooks()) {
        ids.append(look.id);
    }
    return ids;
}

std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> LookPreviewController::protectedVisibleItems() const {
    std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash> out;
    if (isDomainPanelActive(LookPreviewDomain::MasterRecipe)) {
        for (const QString& id : visibleMasterRecipeIds_) {
            out.insert(LookPreviewItemId{LookPreviewDomain::MasterRecipe, id});
        }
    }
    if (isDomainPanelActive(LookPreviewDomain::BundledLook)) {
        for (const QString& id : visibleBundledLookIds_) {
            out.insert(LookPreviewItemId{LookPreviewDomain::BundledLook, id});
        }
    }
    return out;
}

bool LookPreviewController::isDomainPanelActive(LookPreviewDomain domain) const noexcept {
    if (!isEffectivePanelVisible()) return false;
    if (domain == LookPreviewDomain::BundledLook) {
        return bundledExpanded_ && !bundledFilterPaused_;
    }
    return recipesExpanded_;
}

bool LookPreviewController::hasPendingWork() const {
    if (!owner_ || !owner_->worker_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) return false;
    if (!isEffectivePanelVisible()) return false;
    const bool masterActive = isDomainPanelActive(LookPreviewDomain::MasterRecipe);
    const bool bundledActive = isDomainPanelActive(LookPreviewDomain::BundledLook);
    if (!masterActive && !bundledActive) return false;
    return cache_.nextPendingItem(
        masterActive,
        orderedMasterRecipeIds(),
        visibleMasterRecipeIds_,
        bundledActive,
        orderedBundledLookIds(),
        visibleBundledLookIds_,
        neighborPadding_
    ).has_value();
}

int LookPreviewController::retryDelayMs() const noexcept {
    // 平时沿用现有的 200ms 计时器；若测试将防抖设为 0，保留 20ms 保底避免忙时紧循环空转。
    return (debounceMs_ > 0) ? debounceMs_ : 20;
}

bool LookPreviewController::canPump() const {
    if (!owner_ || !owner_->worker_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) return false;
    if (activeRequestId_ != 0u) return false;
    if (!isEffectivePanelVisible()) return false;
    if (!recipesExpanded_ && !bundledExpanded_) return false;
    // 主画面渲染、拖滑杆、放大查看（局部高清加载）、单张/批量导出、裁切、蒙版预览或 AI 阻塞时始终让路。
    if (owner_->busy_ || owner_->settleTimer_.isActive() || owner_->history_.gestureActive()) return false;
    if (owner_->settledEpoch_ == 0u || owner_->settledEpoch_ != owner_->paramEpoch_) return false;
    if (owner_->exporting_ || owner_->cropToolActive_ || owner_->straightenInteracting_) return false;
    if (owner_->workflow_ && owner_->workflow_->batchExportRunning()) return false;
    if (owner_->detailRoiTimer_.isActive()) return false;
    if (owner_->captureSharpeningMaskPreviewActive_ || owner_->sharpenMaskPreviewActive_) return false;
    if (owner_->ai_ && ((owner_->ai_->requested() && owner_->ai_->working()) || owner_->ai_->previewBlocked())) return false;
    if (owner_->worker_->hasUrgentOrOverlayWork()) return false;
    return true;
}

void LookPreviewController::armRetryIfPending() {
    if (activeRequestId_ != 0u) return;
    if (!owner_ || !owner_->hasPhoto_ || owner_->settledEpoch_ == 0u || owner_->settledEpoch_ != owner_->paramEpoch_) {
        debounceTimer_.stop();
        return;
    }
    if (hasPendingWork()) {
        if (!debounceTimer_.isActive()) {
            debounceTimer_.start(retryDelayMs());
        }
    } else {
        debounceTimer_.stop();
    }
}

void LookPreviewController::cancelInFlightWork() {
    ++cancelEpoch_;
    activeRequestId_ = 0u;
    activeItemId_.clear();
    activeJobKey_.reset();
    activeJobGeneration_ = 0u;
    if (owner_ && owner_->worker_) {
        owner_->worker_->cancelLookPreview(cancelEpoch_);
    }
}

void LookPreviewController::syncDomainKeys(bool onlyActive) {
    bool resetNeeded = false;
    auto syncOne = [&](LookPreviewDomain domain) {
        if (onlyActive && !isDomainPanelActive(domain)) return;
        bool cleared = false;
        const bool changed = cache_.syncKey(domain, currentKey(domain), &cleared);
        if (changed && activeRequestId_ != 0u &&
            activeHasMaster_ == (domain == LookPreviewDomain::MasterRecipe)) {
            cancelInFlightWork();
        }
        if (cleared) resetNeeded = true;
    };
    syncOne(LookPreviewDomain::MasterRecipe);
    syncOne(LookPreviewDomain::BundledLook);
    if (resetNeeded) {
        emit previewsReset();
    }
}

void LookPreviewController::schedulePump(bool immediate) {
    debounceTimer_.stop();
    if (activeRequestId_ != 0u || !owner_ || !owner_->hasPhoto_) return;
    if (owner_->settledEpoch_ == 0u || owner_->settledEpoch_ != owner_->paramEpoch_) return;
    if (!hasPendingWork()) return;
    if (immediate || debounceMs_ <= 0) {
        pumpNext();
    } else {
        debounceTimer_.start(debounceMs_);
    }
}

}  // namespace rawlab
