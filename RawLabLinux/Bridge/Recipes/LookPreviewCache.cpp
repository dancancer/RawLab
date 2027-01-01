#include "LookPreviewCache.h"
#include "MasterRecipeHelpers.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace rawlab {
namespace {

float normalizeLookStrength(float value) noexcept {
    if (!std::isfinite(value)) return 1.0f;
    return std::clamp(value, 0.0f, 2.0f);
}

bool floatClose(float a, float b) noexcept {
    return std::abs(a - b) <= 1e-6f;
}

}  // namespace

bool LookPreviewBaselineKey::operator==(const LookPreviewBaselineKey& other) const noexcept {
    return sourceId == other.sourceId &&
           isRaster == other.isRaster &&
           isX3f == other.isX3f &&
           analogAvailable == other.analogAvailable &&
           floatClose(lookStrength, other.lookStrength) &&
           colorPipeline == other.colorPipeline &&
           baselineState.params == other.baselineState.params &&
           baselineState.opticalDiffusion.toJson(false) == other.baselineState.opticalDiffusion.toJson(false) &&
           baselineState.filmEmulsion.toJson(false) == other.baselineState.filmEmulsion.toJson(false);
}

DarkroomState LookPreviewPlan::buildBundledLookBaseline(
    const DarkroomState& base,
    bool isRaster,
    bool isX3f,
    bool analogAvailable,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    DarkroomState out = base;
    out.preservedWrapper = QJsonObject{};
    out.preservedState = QJsonObject{};
    out.preservedSettings = QJsonObject{};
    out.preservedUnknownSlices = QJsonObject{};

    clearMasterRecipeFromState(out, isRaster, asShotWb);
    out.lookKind = QStringLiteral("builtin");
    out.lookId.clear();
    out.recipeOverlay.reset();
    out.params.lookPath.clear();
    out.params.lookStrength = normalizeLookStrength(out.params.lookStrength);
    out.params.rasterInput = isRaster;
    out.params.x3fInput = isX3f;
    out.params.exportColorSpace = colorPipeline.lutoolsExportColorSpace;
    if (!analogAvailable) {
        out.opticalDiffusion = AnalogDiffusionState{};
        out.filmEmulsion = AnalogFilmState{};
    }
    return out;
}

DarkroomState LookPreviewPlan::buildBundledLookPreviewState(
    const DarkroomState& base,
    const BundledLookInfo& look,
    bool isRaster,
    bool isX3f,
    bool analogAvailable,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    DarkroomState out = buildBundledLookBaseline(
        base, isRaster, isX3f, analogAvailable, colorPipeline, asShotWb
    );
    out.lookKind = QStringLiteral("builtin");
    out.lookId = look.id;
    out.params.lookPath = look.lutPath.toStdString();
    return out;
}

DarkroomState LookPreviewPlan::buildMasterRecipeBaseline(
    const DarkroomState& base,
    bool isRaster,
    bool isX3f,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    DarkroomState out = base;
    out.preservedWrapper = QJsonObject{};
    out.preservedState = QJsonObject{};
    out.preservedSettings = QJsonObject{};
    out.preservedUnknownSlices = QJsonObject{};

    // 若当前处于旧版大师配方记录（无匹配 recipeOverlay），与点选 v6 配方一致：
    // 先把曝光/高光/阴影/色调清零，RAW 自定义色温则保留。
    const bool wasLegacyRecipe =
        (out.lookKind == QStringLiteral("recipe")) &&
        !out.lookId.isEmpty() &&
        !out.hasActiveRecipeOverlay();
    if (wasLegacyRecipe) {
        out.params.exposureEv = 0.0f;
        out.params.highlights = 0.0f;
        out.params.shadows = 0.0f;
        if (!isRaster && out.params.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE)) {
            out.params.wbTint = 0.0f;
        } else {
            out.params.wbMode = 0u;
            if (!isRaster && asShotWb.has_value()) {
                out.params.wbTempKelvin = static_cast<float>(std::clamp(asShotWb->first, 2000.0, 50000.0));
                out.params.wbTint = static_cast<float>(std::clamp(asShotWb->second, -150.0, 150.0));
            } else {
                out.params.wbTempKelvin = 6500.0f;
                out.params.wbTint = 0.0f;
            }
        }
    }

    // 抹去会被 applyMasterRecipeToState 覆盖的风格项，保留 5 项基础值、几何、镜头、细节、暗角与局部工具。
    out.lookKind = QStringLiteral("recipe");
    out.lookId.clear();
    out.masterRecipeSettingsVersion = 6;
    out.recipeOverlay.reset();
    out.params.lookPath.clear();
    out.params.lookStrength = 1.0f;
    out.params.contrast = 0.0f;
    out.params.saturation = 0.0f;
    out.params.sCurve = 0.0f;
    out.params.blackPoint = 0.0f;
    out.params.whitePoint = 0.0f;
    out.params.vibrance = 0.0f;
    out.params.hsl = HslState{};
    out.params.colorGrading = ColorGradingState{};
    out.params.toneCurve = ToneCurveState{};
    out.params.effects.resetAtmosphere();
    out.params.effects.resetGrain();
    out.params.effects.resetHalation();
    out.params.effects.resetBloom();
    out.opticalDiffusion = AnalogDiffusionState{};
    out.filmEmulsion = AnalogFilmState{};
    out.params.rasterInput = isRaster;
    out.params.x3fInput = isX3f;
    out.params.exportColorSpace = colorPipeline.lutoolsExportColorSpace;
    return out;
}

DarkroomState LookPreviewPlan::buildMasterRecipePreviewState(
    const DarkroomState& base,
    const MasterRecipeInfo& recipe,
    bool isRaster,
    bool isX3f,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    DarkroomState out = base;
    out.preservedWrapper = QJsonObject{};
    out.preservedState = QJsonObject{};
    out.preservedSettings = QJsonObject{};
    out.preservedUnknownSlices = QJsonObject{};
    applyMasterRecipeToState(out, recipe, isRaster, asShotWb);
    out.params.rasterInput = isRaster;
    out.params.x3fInput = isX3f;
    out.params.exportColorSpace = colorPipeline.lutoolsExportColorSpace;
    return out;
}

std::optional<LookPreviewBaselineKey> LookPreviewPlan::makeBundledLookKey(
    const QString& sourceId,
    const DarkroomState& base,
    bool isRaster,
    bool isX3f,
    bool analogAvailable,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    if (sourceId.isEmpty()) return std::nullopt;
    LookPreviewBaselineKey key{};
    key.sourceId = sourceId;
    key.isRaster = isRaster;
    key.isX3f = isX3f;
    key.analogAvailable = analogAvailable;
    key.baselineState = buildBundledLookBaseline(
        base, isRaster, isX3f, analogAvailable, colorPipeline, asShotWb
    );
    key.lookStrength = key.baselineState.params.lookStrength;
    key.colorPipeline = colorPipeline;
    return key;
}

std::optional<LookPreviewBaselineKey> LookPreviewPlan::makeMasterRecipeKey(
    const QString& sourceId,
    const DarkroomState& base,
    bool isRaster,
    bool isX3f,
    bool analogAvailable,
    const DisplayColorPipelineConfig& colorPipeline,
    std::optional<std::pair<double, double>> asShotWb
) {
    if (sourceId.isEmpty()) return std::nullopt;
    LookPreviewBaselineKey key{};
    key.sourceId = sourceId;
    key.isRaster = isRaster;
    key.isX3f = isX3f;
    key.analogAvailable = analogAvailable;
    key.lookStrength = 1.0f;
    key.baselineState = buildMasterRecipeBaseline(base, isRaster, isX3f, colorPipeline, asShotWb);
    key.colorPipeline = colorPipeline;
    return key;
}

PrioritizedPreviewWindow LookPreviewPlan::prioritizedWindow(
    const QStringList& orderedIds,
    const QSet<QString>& visibleIds,
    int neighborPadding
) {
    PrioritizedPreviewWindow out{};
    if (orderedIds.isEmpty() || visibleIds.isEmpty()) {
        return out;
    }

    std::vector<int> visibleIndices;
    QSet<QString> seen;
    for (int i = 0; i < orderedIds.size(); ++i) {
        const QString& id = orderedIds.at(i);
        if (!id.isEmpty() && visibleIds.contains(id) && !seen.contains(id)) {
            seen.insert(id);
            visibleIndices.push_back(i);
            out.visible.append(id);
        }
    }
    if (visibleIndices.empty()) {
        return out;
    }

    const int pad = std::max(0, neighborPadding);
    const int lower = std::max(0, visibleIndices.front() - pad);
    const int upper = std::min(static_cast<int>(orderedIds.size()) - 1, visibleIndices.back() + pad);

    struct Candidate {
        int distance = 0;
        bool afterVisible = true;
        int index = 0;
        QString id;
    };
    std::vector<Candidate> candidates;
    for (int idx = lower; idx <= upper; ++idx) {
        const QString& id = orderedIds.at(idx);
        if (id.isEmpty() || seen.contains(id)) continue;
        seen.insert(id);

        int minDistance = std::numeric_limits<int>::max();
        bool isAfterNearest = true;
        for (int vIdx : visibleIndices) {
            const int d = std::abs(idx - vIdx);
            if (d < minDistance) {
                minDistance = d;
                isAfterNearest = idx > vIdx;
            }
        }
        candidates.push_back(Candidate{minDistance, isAfterNearest, idx, id});
    }

    // 距离可视区越近越先算；同距离优先算下方即将滚入的项。
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.distance != b.distance) return a.distance < b.distance;
        if (a.afterVisible != b.afterVisible) return a.afterVisible && !b.afterVisible;
        return a.index < b.index;
    });
    for (const Candidate& c : candidates) {
        out.nearby.append(c.id);
    }
    return out;
}

LookPreviewCache::LookPreviewCache(size_t maxEntries)
    : maxEntries_(std::max<size_t>(1u, maxEntries)) {}

void LookPreviewCache::setMaxEntries(size_t maxEntries) {
    maxEntries_ = std::max<size_t>(1u, maxEntries);
    evictIfNeeded(nullptr, {});
}

size_t LookPreviewCache::domainCount(LookPreviewDomain domain) const noexcept {
    size_t count = 0u;
    for (const auto& kv : entries_) {
        if (kv.first.domain == domain) ++count;
    }
    return count;
}

LookPreviewCache::DomainState& LookPreviewCache::domainState(LookPreviewDomain domain) noexcept {
    return (domain == LookPreviewDomain::MasterRecipe) ? masterState_ : bundledState_;
}

const LookPreviewCache::DomainState& LookPreviewCache::domainState(LookPreviewDomain domain) const noexcept {
    return (domain == LookPreviewDomain::MasterRecipe) ? masterState_ : bundledState_;
}

const std::optional<LookPreviewBaselineKey>& LookPreviewCache::key(LookPreviewDomain domain) const noexcept {
    return domainState(domain).key;
}

uint64_t LookPreviewCache::generation(LookPreviewDomain domain) const noexcept {
    return domainState(domain).generation;
}

QImage LookPreviewCache::imageFor(
    LookPreviewDomain domain,
    const QString& itemId,
    const QString& currentSourceId
) const {
    if (currentSourceId.isEmpty() || itemId.isEmpty()) return {};
    const auto& st = domainState(domain);
    if (!st.key.has_value() || st.key->sourceId != currentSourceId) {
        return {};
    }
    const auto it = entries_.find(LookPreviewItemId{domain, itemId});
    return (it != entries_.end()) ? it->second.image : QImage();
}

bool LookPreviewCache::hasImage(LookPreviewDomain domain, const QString& itemId) const {
    return entries_.find(LookPreviewItemId{domain, itemId}) != entries_.end();
}

bool LookPreviewCache::isStale(LookPreviewDomain domain, const QString& itemId) const {
    const auto it = entries_.find(LookPreviewItemId{domain, itemId});
    return it != entries_.end() && it->second.stale;
}

bool LookPreviewCache::hasFailed(LookPreviewDomain domain, const QString& itemId) const {
    return domainState(domain).failedIds.contains(itemId);
}

void LookPreviewCache::clear() {
    ++masterState_.generation;
    ++bundledState_.generation;
    masterState_.key.reset();
    bundledState_.key.reset();
    masterState_.failedIds.clear();
    bundledState_.failedIds.clear();
    entries_.clear();
}

void LookPreviewCache::cancelInFlight(std::optional<LookPreviewDomain> domain) {
    if (!domain.has_value()) {
        ++masterState_.generation;
        ++bundledState_.generation;
    } else {
        ++domainState(*domain).generation;
    }
}

bool LookPreviewCache::syncKey(
    LookPreviewDomain domain,
    const std::optional<LookPreviewBaselineKey>& nextKey,
    bool* outClearedImages
) {
    if (outClearedImages != nullptr) *outClearedImages = false;
    auto& st = domainState(domain);
    if (!nextKey.has_value()) {
        bool removed = false;
        const bool hadAny = st.key.has_value() || domainCount(domain) > 0u;
        ++st.generation;
        st.key.reset();
        st.failedIds.clear();
        for (auto it = entries_.begin(); it != entries_.end(); ) {
            if (it->first.domain == domain) {
                it = entries_.erase(it);
                removed = true;
            } else {
                ++it;
            }
        }
        if (outClearedImages != nullptr) *outClearedImages = removed;
        return hadAny;
    }
    if (st.key.has_value() && *st.key == *nextKey) {
        return false;
    }

    const bool sameSource = st.key.has_value() && st.key->sourceId == nextKey->sourceId;
    st.key = nextKey;
    ++st.generation;
    st.failedIds.clear();

    if (sameSource) {
        // 同一张照片改参数时保留旧图不闪烁，只标为待更新，算好一张换一张。
        for (auto& kv : entries_) {
            if (kv.first.domain == domain) {
                kv.second.stale = true;
            }
        }
    } else {
        bool removed = false;
        for (auto it = entries_.begin(); it != entries_.end(); ) {
            if (it->first.domain == domain) {
                it = entries_.erase(it);
                removed = true;
            } else {
                ++it;
            }
        }
        if (outClearedImages != nullptr) *outClearedImages = removed;
    }
    return true;
}

bool LookPreviewCache::invalidateItems(LookPreviewDomain domain, const QSet<QString>& itemIds) {
    if (itemIds.isEmpty()) return false;
    auto& st = domainState(domain);
    ++st.generation;
    bool removedAny = false;
    for (const QString& id : itemIds) {
        st.failedIds.remove(id);
        const auto it = entries_.find(LookPreviewItemId{domain, id});
        if (it != entries_.end()) {
            entries_.erase(it);
            removedAny = true;
        }
    }
    return removedAny;
}

bool LookPreviewCache::retainValidItems(LookPreviewDomain domain, const QSet<QString>& validIds) {
    auto& st = domainState(domain);
    bool removedAny = false;
    for (auto it = entries_.begin(); it != entries_.end(); ) {
        if (it->first.domain == domain && !validIds.contains(it->first.itemId)) {
            it = entries_.erase(it);
            removedAny = true;
        } else {
            ++it;
        }
    }
    for (auto it = st.failedIds.begin(); it != st.failedIds.end(); ) {
        if (!validIds.contains(*it)) {
            it = st.failedIds.erase(it);
        } else {
            ++it;
        }
    }
    if (removedAny) ++st.generation;
    return removedAny;
}

void LookPreviewCache::touchVisible(const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& items) {
    for (const auto& item : items) {
        auto it = entries_.find(item);
        if (it != entries_.end()) {
            it->second.lastUsed = ++clock_;
        }
    }
}

bool LookPreviewCache::accept(
    LookPreviewDomain domain,
    const QString& itemId,
    const QImage& image,
    uint64_t gen,
    const LookPreviewBaselineKey& expectedKey,
    const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible
) {
    auto& st = domainState(domain);
    if (st.generation != gen || !st.key.has_value() || *st.key != expectedKey || image.isNull()) {
        return false;
    }
    st.failedIds.remove(itemId);
    insertEntry(LookPreviewItemId{domain, itemId}, image, protectedVisible);
    return true;
}

bool LookPreviewCache::markFailed(
    LookPreviewDomain domain,
    const QString& itemId,
    uint64_t gen,
    const LookPreviewBaselineKey& expectedKey,
    bool* outRemovedExisting
) {
    if (outRemovedExisting != nullptr) *outRemovedExisting = false;
    auto& st = domainState(domain);
    if (st.generation != gen || !st.key.has_value() || *st.key != expectedKey) {
        return false;
    }
    st.failedIds.insert(itemId);
    const auto it = entries_.find(LookPreviewItemId{domain, itemId});
    if (it != entries_.end()) {
        entries_.erase(it);
        if (outRemovedExisting != nullptr) *outRemovedExisting = true;
    }
    return true;
}

std::optional<LookPreviewItemId> LookPreviewCache::nextPendingItem(
    bool masterPanelActive,
    const QStringList& orderedMasterIds,
    const QSet<QString>& visibleMasterIds,
    bool bundledPanelActive,
    const QStringList& orderedBundledIds,
    const QSet<QString>& visibleBundledIds,
    int neighborPadding
) const {
    const PrioritizedPreviewWindow masterWin =
        (masterPanelActive && masterState_.key.has_value())
            ? LookPreviewPlan::prioritizedWindow(orderedMasterIds, visibleMasterIds, neighborPadding)
            : PrioritizedPreviewWindow{};
    const PrioritizedPreviewWindow bundledWin =
        (bundledPanelActive && bundledState_.key.has_value())
            ? LookPreviewPlan::prioritizedWindow(orderedBundledIds, visibleBundledIds, neighborPadding)
            : PrioritizedPreviewWindow{};

    // 第一梯队：两处列表里当前看得见的项优先出图。
    for (const QString& id : masterWin.visible) {
        const LookPreviewItemId item{LookPreviewDomain::MasterRecipe, id};
        if (needsRender(item)) return item;
    }
    for (const QString& id : bundledWin.visible) {
        const LookPreviewItemId item{LookPreviewDomain::BundledLook, id};
        if (needsRender(item)) return item;
    }

    // 第二梯队：紧邻可视区前后若干项。
    for (const QString& id : masterWin.nearby) {
        const LookPreviewItemId item{LookPreviewDomain::MasterRecipe, id};
        if (needsRender(item)) return item;
    }
    for (const QString& id : bundledWin.nearby) {
        const LookPreviewItemId item{LookPreviewDomain::BundledLook, id};
        if (needsRender(item)) return item;
    }
    return std::nullopt;
}

QStringList LookPreviewCache::pendingIds(
    LookPreviewDomain domain,
    bool panelActive,
    const QStringList& orderedIds,
    const QSet<QString>& visibleIds,
    int neighborPadding
) const {
    QStringList out;
    if (!panelActive || !domainState(domain).key.has_value()) {
        return out;
    }
    const PrioritizedPreviewWindow win = LookPreviewPlan::prioritizedWindow(orderedIds, visibleIds, neighborPadding);
    for (const QString& id : win.visible) {
        if (needsRender(LookPreviewItemId{domain, id})) out.append(id);
    }
    for (const QString& id : win.nearby) {
        if (needsRender(LookPreviewItemId{domain, id})) out.append(id);
    }
    return out;
}

bool LookPreviewCache::needsRender(const LookPreviewItemId& item) const {
    if (hasFailed(item.domain, item.itemId)) return false;
    const auto it = entries_.find(item);
    return it == entries_.end() || it->second.stale;
}

void LookPreviewCache::insertEntry(
    const LookPreviewItemId& item,
    const QImage& image,
    const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible
) {
    entries_[item] = Entry{image, ++clock_, false};
    evictIfNeeded(&item, protectedVisible);
}

void LookPreviewCache::evictIfNeeded(
    const LookPreviewItemId* keepItem,
    const std::unordered_set<LookPreviewItemId, LookPreviewItemIdHash>& protectedVisible
) {
    while (entries_.size() > maxEntries_) {
        auto pickOldest = [&](bool skipProtected) -> std::optional<LookPreviewItemId> {
            uint64_t bestClock = std::numeric_limits<uint64_t>::max();
            std::optional<LookPreviewItemId> victim;
            for (const auto& kv : entries_) {
                if (keepItem != nullptr && kv.first == *keepItem) continue;
                if (skipProtected && protectedVisible.find(kv.first) != protectedVisible.end()) continue;
                if (kv.second.lastUsed < bestClock) {
                    bestClock = kv.second.lastUsed;
                    victim = kv.first;
                }
            }
            return victim;
        };
        std::optional<LookPreviewItemId> victim = pickOldest(true);
        if (!victim.has_value()) victim = pickOldest(false);
        if (!victim.has_value()) break;
        entries_.erase(*victim);
    }
}

}  // namespace rawlab
