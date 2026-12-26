#include "backends/gpu/common/local_masks/gpu_brush_prefix_pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace sony2fuji {
namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr uint32_t kPoolGrowGranularityFloats = 4u * 1024u * 1024u; // 16 MiB 步进增长

inline uint32_t floatToBits(float v) noexcept {
    uint32_t u = 0u;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

inline uint64_t mix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31u);
}

struct DualHash {
    uint64_t h0 = kFnvOffset;
    uint64_t h1 = 0x243F6A8885A308D3ull;
    inline void feedU32(uint32_t v) noexcept {
        h0 ^= static_cast<uint64_t>(v);
        h0 *= kFnvPrime;
        h1 = mix64(h1 ^ (static_cast<uint64_t>(v) + 0x9E3779B97F4A7C15ull));
    }
    inline void feedF(float v) noexcept { feedU32(floatToBits(v)); }
};

struct StrokeMeta {
    const BrushStroke* stroke = nullptr;
    size_t sourceIndex = 0u;
    float bbox[4]{1.0f, 1.0f, 0.0f, 0.0f};
    int32_t bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool visible = false;
};

StrokeMeta computeStrokeMeta(const BrushStroke& st, size_t idx, const BrushGridKey& grid) noexcept {
    StrokeMeta m{};
    m.stroke = &st;
    m.sourceIndex = idx;
    if (st.points.empty() || grid.width <= 0 || grid.height <= 0) return m;
    const float radius = std::max(st.radius, 1.0e-4f);
    const float rx = radius / std::max(grid.scaleX, 1.0e-6f) + 1.0e-4f;
    const float ry = radius / std::max(grid.scaleY, 1.0e-6f) + 1.0e-4f;
    float minX = st.points[0].x, maxX = minX, minY = st.points[0].y, maxY = minY;
    for (const auto& pt : st.points) {
        minX = std::min(minX, pt.x); maxX = std::max(maxX, pt.x);
        minY = std::min(minY, pt.y); maxY = std::max(maxY, pt.y);
    }
    m.bbox[0] = minX - rx; m.bbox[1] = minY - ry;
    m.bbox[2] = maxX + rx; m.bbox[3] = maxY + ry;
    const float invRoiX = 1.0f / std::max(grid.roiScaleX, 1.0e-6f);
    const float invRoiY = 1.0f / std::max(grid.roiScaleY, 1.0e-6f);
    const float fx0 = ((m.bbox[0] - grid.roiOffsetX) * invRoiX) * static_cast<float>(grid.width) - 0.5f;
    const float fx1 = ((m.bbox[2] - grid.roiOffsetX) * invRoiX) * static_cast<float>(grid.width) - 0.5f;
    const float fy0 = ((m.bbox[1] - grid.roiOffsetY) * invRoiY) * static_cast<float>(grid.height) - 0.5f;
    const float fy1 = ((m.bbox[3] - grid.roiOffsetY) * invRoiY) * static_cast<float>(grid.height) - 0.5f;
    m.bx0 = std::max(0, static_cast<int32_t>(std::floor(fx0)));
    m.bx1 = std::min(grid.width, static_cast<int32_t>(std::ceil(fx1)) + 1);
    m.by0 = std::max(0, static_cast<int32_t>(std::floor(fy0)));
    m.by1 = std::min(grid.height, static_cast<int32_t>(std::ceil(fy1)) + 1);
    m.visible = (m.bx1 > m.bx0 && m.by1 > m.by0);
    return m;
}

bool componentHasAutoMask(const MaskComponent& comp) noexcept {
    for (const auto& st : comp.brush.strokes) {
        if (st.autoMask && !st.points.empty()) return true;
    }
    return false;
}

bool componentHasErase(const MaskComponent& comp) noexcept {
    for (const auto& st : comp.brush.strokes) {
        if (st.erase && !st.points.empty()) return true;
    }
    return false;
}

bool isMergeableAddBrushComp(const MaskComponent& comp) noexcept {
    return comp.enabled && comp.opacity > 0.0f &&
           comp.kind == MaskComponentKind::Brush &&
           comp.op == MaskBooleanOp::Add &&
           !comp.inverted && !componentHasAutoMask(comp);
}

void initKeyGrid(DualHash& h, const BrushGridKey& grid, GpuBrushPrefixKey& k) noexcept {
    k.width = grid.width;
    k.height = grid.height;
    k.roiBits[0] = floatToBits(grid.roiOffsetX);
    k.roiBits[1] = floatToBits(grid.roiOffsetY);
    k.roiBits[2] = floatToBits(grid.roiScaleX);
    k.roiBits[3] = floatToBits(grid.roiScaleY);
    h.feedU32(static_cast<uint32_t>(grid.width));
    h.feedU32(static_cast<uint32_t>(grid.height));
    for (uint32_t b : k.roiBits) h.feedU32(b);
    h.feedF(grid.fullWorkW);
    h.feedF(grid.fullWorkH);
}

void feedStrokeToHash(DualHash& h, const BrushStroke& st, uint32_t& totalPoints) noexcept {
    h.feedF(st.radius); h.feedF(st.feather); h.feedF(st.flow); h.feedF(st.density);
    h.feedU32((st.erase ? 1u : 0u) | (st.autoMask ? 2u : 0u));
    h.feedU32(static_cast<uint32_t>(st.points.size()));
    totalPoints += static_cast<uint32_t>(st.points.size());
    for (const auto& pt : st.points) { h.feedF(pt.x); h.feedF(pt.y); }
}

GpuBrushPrefixKey makeSingleCompPrefixKey(const std::vector<StrokeMeta>& vis, size_t count, const BrushGridKey& grid) noexcept {
    GpuBrushPrefixKey k{};
    DualHash h;
    initKeyGrid(h, grid, k);
    k.componentCount = 1u;
    k.strokeCount = static_cast<uint32_t>(count);
    h.feedU32(1u);
    h.feedU32(k.strokeCount);
    for (size_t i = 0; i < count; ++i) feedStrokeToHash(h, *vis[i].stroke, k.totalPoints);
    k.h0 = h.h0; k.h1 = h.h1;
    return k;
}

GpuBrushPrefixKey makeFoldedRunKey(
    const std::vector<const MaskComponent*>& comps,
    const std::vector<std::vector<StrokeMeta>>& visLists,
    const BrushGridKey& grid
) noexcept {
    GpuBrushPrefixKey k{};
    DualHash h;
    initKeyGrid(h, grid, k);
    k.componentCount = static_cast<uint32_t>(comps.size());
    h.feedU32(0xF01Du);
    h.feedU32(k.componentCount);
    for (size_t ci = 0; ci < comps.size(); ++ci) {
        h.feedF(comps[ci]->opacity);
        h.feedU32(static_cast<uint32_t>(visLists[ci].size()));
        k.strokeCount += static_cast<uint32_t>(visLists[ci].size());
        for (const auto& sm : visLists[ci]) feedStrokeToHash(h, *sm.stroke, k.totalPoints);
    }
    k.h0 = h.h0; k.h1 = h.h1;
    return k;
}

bool computeStrokeMetaUnionBox(
    const std::vector<StrokeMeta>& vis, size_t count,
    int32_t& bx0, int32_t& by0, int32_t& bx1, int32_t& by1,
    bool& hasTight, float tight[4]
) noexcept {
    bool any = false;
    bx0 = 0; by0 = 0; bx1 = 0; by1 = 0; hasTight = false;
    for (size_t i = 0; i < count; ++i) {
        const auto& sm = vis[i];
        if (!sm.visible || sm.stroke->erase) continue;
        if (!any) {
            bx0 = sm.bx0; by0 = sm.by0; bx1 = sm.bx1; by1 = sm.by1;
            std::memcpy(tight, sm.bbox, sizeof(sm.bbox));
            any = true; hasTight = true;
        } else {
            bx0 = std::min(bx0, sm.bx0); by0 = std::min(by0, sm.by0);
            bx1 = std::max(bx1, sm.bx1); by1 = std::max(by1, sm.by1);
            tight[0] = std::min(tight[0], sm.bbox[0]); tight[1] = std::min(tight[1], sm.bbox[1]);
            tight[2] = std::max(tight[2], sm.bbox[2]); tight[3] = std::max(tight[3], sm.bbox[3]);
        }
    }
    return any && (bx1 > bx0) && (by1 > by0);
}

struct BuildBufferAssembler {
    struct JobWords { uint32_t w[16]{}; };
    struct StrokeWords { uint32_t w[16]{}; };
    struct PointWords { uint32_t w[8]{}; };

    std::vector<JobWords> jobs;
    std::vector<StrokeWords> strokes;
    std::vector<PointWords> points;
    std::vector<GpuBrushBuildDispatch> dispatches;
    uint64_t strokesBuilt = 0u;
    uint64_t maxWork = 0u;

    void emitChunkedDispatch(uint32_t jobIndex, uint32_t totalPixels, uint32_t pointCount) {
        if (totalPixels == 0u) return;
        const uint32_t effPts = std::max(1u, pointCount);
        const uint32_t maxPx = static_cast<uint32_t>(std::max<uint64_t>(
            4096ull, std::min<uint64_t>(kMaxGpuBrushPixelPointWork / effPts, 0xFFFFFFFFull)));
        for (uint32_t off = 0u; off < totalPixels; off += maxPx) {
            const uint32_t chunk = std::min(maxPx, totalPixels - off);
            const uint64_t work = static_cast<uint64_t>(chunk) * static_cast<uint64_t>(effPts);
            if (work > maxWork) maxWork = work;
            dispatches.push_back(GpuBrushBuildDispatch{jobIndex, off, chunk, pointCount});
        }
    }

    void emitInitOrCopy(
        uint32_t dstOff, int32_t dstBx0, int32_t dstBy0, uint32_t dstBw, uint32_t dstBh,
        uint32_t srcOff, int32_t srcBx0, int32_t srcBy0, uint32_t srcBw, uint32_t srcBh
    ) {
        JobWords j{};
        j.w[0] = 0u; j.w[1] = dstOff;
        j.w[2] = static_cast<uint32_t>(dstBx0); j.w[3] = static_cast<uint32_t>(dstBy0);
        j.w[4] = dstBw; j.w[5] = dstBh;
        j.w[6] = srcOff; j.w[7] = static_cast<uint32_t>(srcBx0); j.w[8] = static_cast<uint32_t>(srcBy0);
        j.w[9] = srcBw; j.w[10] = srcBh;
        j.w[11] = static_cast<uint32_t>(dstBx0); j.w[12] = static_cast<uint32_t>(dstBy0); j.w[13] = dstBw;
        const uint32_t idx = static_cast<uint32_t>(jobs.size());
        jobs.push_back(j);
        emitChunkedDispatch(idx, dstBw * dstBh, 1u);
    }

    void emitFoldAdd(
        uint32_t dstOff, int32_t dstBx0, int32_t dstBy0, uint32_t dstBw, uint32_t dstBh,
        uint32_t srcOff, int32_t srcBx0, int32_t srcBy0, uint32_t srcBw, uint32_t srcBh, float opacityNorm
    ) {
        const int32_t ix0 = std::max(dstBx0, srcBx0), iy0 = std::max(dstBy0, srcBy0);
        const int32_t ix1 = std::min(dstBx0 + static_cast<int32_t>(dstBw), srcBx0 + static_cast<int32_t>(srcBw));
        const int32_t iy1 = std::min(dstBy0 + static_cast<int32_t>(dstBh), srcBy0 + static_cast<int32_t>(srcBh));
        if (ix0 >= ix1 || iy0 >= iy1) return;
        JobWords j{};
        j.w[0] = 2u; j.w[1] = dstOff;
        j.w[2] = static_cast<uint32_t>(dstBx0); j.w[3] = static_cast<uint32_t>(dstBy0);
        j.w[4] = dstBw; j.w[5] = dstBh;
        j.w[6] = srcOff; j.w[7] = static_cast<uint32_t>(srcBx0); j.w[8] = static_cast<uint32_t>(srcBy0);
        j.w[9] = srcBw; j.w[10] = srcBh;
        j.w[11] = static_cast<uint32_t>(ix0); j.w[12] = static_cast<uint32_t>(iy0);
        j.w[13] = static_cast<uint32_t>(ix1 - ix0); j.w[14] = floatToBits(opacityNorm);
        const uint32_t idx = static_cast<uint32_t>(jobs.size());
        jobs.push_back(j);
        emitChunkedDispatch(idx, static_cast<uint32_t>(ix1 - ix0) * static_cast<uint32_t>(iy1 - iy0), 1u);
    }

    void emitStrokeBatches(
        const std::vector<StrokeMeta>& vis, size_t beginIdx, size_t endIdx,
        uint32_t dstOff, int32_t dstBx0, int32_t dstBy0, uint32_t dstBw, uint32_t dstBh
    ) {
        const int32_t dstBx1 = dstBx0 + static_cast<int32_t>(dstBw);
        const int32_t dstBy1 = dstBy0 + static_cast<int32_t>(dstBh);
        size_t cur = beginIdx;
        while (cur < endIdx) {
            const uint32_t strokeStart = static_cast<uint32_t>(strokes.size());
            uint32_t batchStrokes = 0u, batchPoints = 0u;
            int32_t bBx0 = dstBx1, bBy0 = dstBy1, bBx1 = dstBx0, bBy1 = dstBy0;
            while (cur < endIdx) {
                const auto& sm = vis[cur];
                const uint32_t pts = static_cast<uint32_t>(sm.stroke->points.size());
                if (batchStrokes > 0u &&
                    (batchStrokes >= kMaxGpuBrushBatchStrokes || batchPoints + pts > kMaxGpuBrushBatchPoints)) {
                    break;
                }
                const int32_t cx0 = std::max(dstBx0, sm.bx0), cy0 = std::max(dstBy0, sm.by0);
                const int32_t cx1 = std::min(dstBx1, sm.bx1), cy1 = std::min(dstBy1, sm.by1);
                if (cx0 < cx1 && cy0 < cy1) {
                    bBx0 = std::min(bBx0, cx0); bBy0 = std::min(bBy0, cy0);
                    bBx1 = std::max(bBx1, cx1); bBy1 = std::max(bBy1, cy1);
                    StrokeWords sw{};
                    const auto& st = *sm.stroke;
                    const float inner = 1.0f - std::clamp(st.feather * 0.01f, 0.0f, 1.0f);
                    sw.w[0] = floatToBits(1.0f / std::max(st.radius, 1.0e-5f));
                    sw.w[1] = floatToBits(inner);
                    sw.w[2] = floatToBits(std::clamp(st.flow * 0.01f, 0.0f, 1.0f));
                    sw.w[3] = floatToBits(std::clamp(st.density * 0.01f, 0.0f, 1.0f));
                    sw.w[4] = st.erase ? 1u : 0u;
                    sw.w[6] = static_cast<uint32_t>(points.size());
                    sw.w[7] = pts;
                    sw.w[8] = floatToBits(sm.bbox[0]); sw.w[9] = floatToBits(sm.bbox[1]);
                    sw.w[10] = floatToBits(sm.bbox[2]); sw.w[11] = floatToBits(sm.bbox[3]);
                    sw.w[12] = floatToBits(1.0f / std::max(1.0f - inner, 1.0e-4f));
                    strokes.push_back(sw);
                    for (const auto& pt : st.points) {
                        PointWords pw{};
                        pw.w[0] = floatToBits(pt.x); pw.w[1] = floatToBits(pt.y);
                        points.push_back(pw);
                    }
                    ++batchStrokes; batchPoints += pts; ++strokesBuilt;
                }
                ++cur;
            }
            if (batchStrokes == 0u || bBx0 >= bBx1 || bBy0 >= bBy1) continue;
            JobWords j{};
            j.w[0] = 1u; j.w[1] = dstOff;
            j.w[2] = static_cast<uint32_t>(dstBx0); j.w[3] = static_cast<uint32_t>(dstBy0);
            j.w[4] = dstBw; j.w[5] = dstBh;
            j.w[11] = static_cast<uint32_t>(bBx0); j.w[12] = static_cast<uint32_t>(bBy0);
            j.w[13] = static_cast<uint32_t>(bBx1 - bBx0);
            j.w[14] = strokeStart; j.w[15] = batchStrokes;
            const uint32_t idx = static_cast<uint32_t>(jobs.size());
            jobs.push_back(j);
            emitChunkedDispatch(idx, static_cast<uint32_t>(bBx1 - bBx0) * static_cast<uint32_t>(bBy1 - bBy0), batchPoints);
        }
    }

    std::vector<uint32_t> finalizeWords(const BrushGridKey& grid) const {
        if (jobs.empty()) return {};
        const uint32_t jobsOff = 16u;
        const uint32_t strokesOff = jobsOff + static_cast<uint32_t>(jobs.size()) * 16u;
        const uint32_t pointsOff = strokesOff + static_cast<uint32_t>(strokes.size()) * 16u;
        const uint32_t totalWords = pointsOff + static_cast<uint32_t>(points.size()) * 8u;
        std::vector<uint32_t> words(totalWords, 0u);
        words[0] = static_cast<uint32_t>(grid.width); words[1] = static_cast<uint32_t>(grid.height);
        words[4] = floatToBits(grid.roiOffsetX); words[5] = floatToBits(grid.roiOffsetY);
        words[6] = floatToBits(grid.roiScaleX); words[7] = floatToBits(grid.roiScaleY);
        words[8] = static_cast<uint32_t>(jobs.size());
        words[9] = jobsOff; words[10] = strokesOff; words[11] = pointsOff;
        words[12] = floatToBits(grid.scaleX); words[13] = floatToBits(grid.scaleY);
        for (size_t i = 0; i < jobs.size(); ++i) std::memcpy(words.data() + jobsOff + i * 16u, jobs[i].w, 64u);
        for (size_t i = 0; i < strokes.size(); ++i) std::memcpy(words.data() + strokesOff + i * 16u, strokes[i].w, 64u);
        for (size_t i = 0; i < points.size(); ++i) std::memcpy(words.data() + pointsOff + i * 8u, points[i].w, 32u);
        return words;
    }
};

std::mutex gLastGpuStatsMutex;
GpuBrushPrefixPoolStats gLastGpuStats{};

} // namespace

GpuBrushPrefixPool::GpuBrushPrefixPool(size_t budgetBytes) noexcept { setBudgetBytes(budgetBytes); }

void GpuBrushPrefixPool::setBudgetBytes(size_t budgetBytes) noexcept {
    maxBudgetFloats_ = budgetBytes / sizeof(float);
    if (allocatedFloats_ > maxBudgetFloats_) clear();
}

void GpuBrushPrefixPool::clear() noexcept {
    entries_.clear();
    freeSpans_.clear();
    allocatedFloats_ = 0u;
    seenFullKeys_.clear();
    unconfirmedFrameId_ = 0u;
}

void GpuBrushPrefixPool::discardUnconfirmedFrame() noexcept {
    if (unconfirmedFrameId_ == 0u) return;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.builtFrameId != unconfirmedFrameId_) { ++it; continue; }
        const uint32_t off = it->second.offsetFloats, cap = it->second.capacityFloats;
        it = entries_.erase(it);
        freeFloats(off, cap);
    }
    seenFullKeys_.clear(); // 否则重试会直接要求整段前缀，接不上仍有效的上一段，退化成冷建
    unconfirmedFrameId_ = 0u;
}

GpuBrushPrefixPool::Entry* GpuBrushPrefixPool::findEntry(const GpuBrushPrefixKey& key) noexcept {
    auto it = entries_.find(key);
    if (it == entries_.end()) return nullptr;
    it->second.lruTick = ++lruClock_;
    return &it->second;
}

void GpuBrushPrefixPool::freeFloats(uint32_t offsetFloats, uint32_t countFloats) noexcept {
    if (countFloats == 0u || offsetFloats == kInvalidOffset) return;
    freeSpans_.push_back(Span{offsetFloats, countFloats});
    std::sort(freeSpans_.begin(), freeSpans_.end(), [](const Span& a, const Span& b) { return a.offset < b.offset; });
    size_t write = 0u;
    for (size_t i = 0u; i < freeSpans_.size(); ++i) {
        if (write > 0u && freeSpans_[write - 1u].offset + freeSpans_[write - 1u].count == freeSpans_[i].offset) {
            freeSpans_[write - 1u].count += freeSpans_[i].count;
        } else {
            freeSpans_[write++] = freeSpans_[i];
        }
    }
    freeSpans_.resize(write);
}

bool GpuBrushPrefixPool::evictOneUnpinned(uint32_t currentFrameId) noexcept {
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->second.pinnedFrameId == currentFrameId) continue;
        if (victim == entries_.end() || it->second.lruTick < victim->second.lruTick) victim = it;
    }
    if (victim == entries_.end()) return false;
    const uint32_t off = victim->second.offsetFloats, cap = victim->second.capacityFloats;
    entries_.erase(victim);
    freeFloats(off, cap);
    ++stats_.evictions;
    return true;
}

uint32_t GpuBrushPrefixPool::allocateFloats(uint32_t countFloats, uint32_t currentFrameId) noexcept {
    if (countFloats == 0u) return 0u;
    if (static_cast<size_t>(countFloats) > maxBudgetFloats_) return kInvalidOffset;
    auto tryFreeList = [&]() -> uint32_t {
        for (size_t i = 0u; i < freeSpans_.size(); ++i) {
            if (freeSpans_[i].count >= countFloats) {
                const uint32_t off = freeSpans_[i].offset;
                if (freeSpans_[i].count == countFloats) freeSpans_.erase(freeSpans_.begin() + static_cast<ptrdiff_t>(i));
                else { freeSpans_[i].offset += countFloats; freeSpans_[i].count -= countFloats; }
                return off;
            }
        }
        return kInvalidOffset;
    };
    if (const uint32_t off = tryFreeList(); off != kInvalidOffset) return off;
    const uint64_t availGrow = (maxBudgetFloats_ > allocatedFloats_) ? (maxBudgetFloats_ - allocatedFloats_) : 0ull;
    if (availGrow >= countFloats) {
        const uint32_t growStep = static_cast<uint32_t>(
            std::min<uint64_t>(availGrow, std::max<uint64_t>(countFloats, kPoolGrowGranularityFloats)));
        const uint32_t oldAlloc = allocatedFloats_;
        allocatedFloats_ += growStep;
        freeFloats(oldAlloc, growStep);
        if (const uint32_t off = tryFreeList(); off != kInvalidOffset) return off;
    }
    while (evictOneUnpinned(currentFrameId)) {
        if (const uint32_t off = tryFreeList(); off != kInvalidOffset) return off;
    }
    return kInvalidOffset;
}

void GpuBrushPrefixPool::planSingleBrushComponent(
    const MaskComponent& comp, size_t compPtOffset, bool isTrailingActive, const BrushGridKey& grid,
    bool allowCache, uint32_t curFrame, void* asmPtr, void* planHashPtr, GpuBrushLayerPlan& lp
) {
    auto& asmBuf = *static_cast<BuildBufferAssembler*>(asmPtr);
    auto& planKeyHash = *static_cast<DualHash*>(planHashPtr);
    const auto& strokes = comp.brush.strokes;
    std::vector<StrokeMeta> vis;
    vis.reserve(strokes.size());
    for (size_t si = 0; si < strokes.size(); ++si) {
        const auto sm = computeStrokeMeta(strokes[si], si, grid);
        if (sm.visible) vis.push_back(sm);
    }
    GpuBrushPlannedComponent pc{};
    pc.op = static_cast<uint32_t>(comp.op);
    pc.inverted = comp.inverted ? 1u : 0u;
    pc.opacityNorm = std::clamp(comp.opacity * 0.01f, 0.0f, 1.0f);
    pc.suffixSource = &comp.brush;
    pc.suffixPointStartOffset = compPtOffset;
    if (vis.empty()) { lp.components.push_back(std::move(pc)); return; }

    auto attachEntry = [&](const Entry& e) {
        pc.hasPrefix = true; pc.prefixOffsetFloats = e.offsetFloats;
        pc.bx0 = e.bx0; pc.by0 = e.by0; pc.bx1 = e.bx1; pc.by1 = e.by1;
        pc.hasTightBbox = e.hasTightBbox;
        std::memcpy(pc.tightBbox, e.tightBbox, sizeof(pc.tightBbox));
        planKeyHash.feedU32(e.offsetFloats);
        planKeyHash.feedU32(static_cast<uint32_t>(e.key.h0));
    };

    const bool canCacheComp = allowCache && !componentHasAutoMask(comp) && maxBudgetFloats_ > 0u &&
        (vis.size() >= 2u || vis[0].stroke->points.size() > 64u);
    size_t prefixLen = 0u;
    if (canCacheComp) {
        const GpuBrushPrefixKey fullKey = makeSingleCompPrefixKey(vis, vis.size(), grid);
        if (Entry* hit = findEntry(fullKey)) {
            hit->pinnedFrameId = curFrame; ++stats_.prefixHits; attachEntry(*hit);
            lp.components.push_back(std::move(pc)); return;
        }
        const bool seenBefore = (seenFullKeys_.count(fullKey) != 0u);
        const bool promoteFull = !isTrailingActive || seenBefore;
        if (isTrailingActive && !seenBefore) {
            if (seenFullKeys_.size() >= 64u) seenFullKeys_.clear();
            seenFullKeys_.insert(fullKey);
        }
        prefixLen = (promoteFull || vis.size() == 1u) ? vis.size() : (vis.size() - 1u);
        const GpuBrushPrefixKey preKey = (prefixLen == vis.size()) ? fullKey : makeSingleCompPrefixKey(vis, prefixLen, grid);
        if (Entry* hit = findEntry(preKey)) {
            hit->pinnedFrameId = curFrame; ++stats_.prefixHits; attachEntry(*hit);
        } else {
            int32_t uBx0 = 0, uBy0 = 0, uBx1 = 0, uBy1 = 0;
            bool hasTight = false; float tight[4]{1.0f, 1.0f, 0.0f, 0.0f};
            if (computeStrokeMetaUnionBox(vis, prefixLen, uBx0, uBy0, uBx1, uBy1, hasTight, tight)) {
                const uint32_t bw = static_cast<uint32_t>(uBx1 - uBx0), bh = static_cast<uint32_t>(uBy1 - uBy0);
                const uint32_t needFloats = bw * bh;
                const Entry* seed = nullptr;
                size_t buildStart = 0u;
                if (prefixLen >= 2u) {
                    if (Entry* prev = findEntry(makeSingleCompPrefixKey(vis, prefixLen - 1u, grid))) {
                        prev->pinnedFrameId = curFrame; seed = prev; buildStart = prefixLen - 1u;
                    }
                }
                const uint32_t dstOff = allocateFloats(needFloats, curFrame);
                if (dstOff != kInvalidOffset) {
                    if (seed) {
                        ++stats_.incrementalAppends;
                        asmBuf.emitInitOrCopy(dstOff, uBx0, uBy0, bw, bh, seed->offsetFloats, seed->bx0, seed->by0,
                            static_cast<uint32_t>(seed->bx1 - seed->bx0), static_cast<uint32_t>(seed->by1 - seed->by0));
                    } else {
                        ++stats_.prefixMisses;
                        asmBuf.emitInitOrCopy(dstOff, uBx0, uBy0, bw, bh, 0u, 0, 0, 0u, 0u);
                    }
                    asmBuf.emitStrokeBatches(vis, buildStart, prefixLen, dstOff, uBx0, uBy0, bw, bh);
                    Entry e{preKey, dstOff, needFloats, uBx0, uBy0, uBx1, uBy1, hasTight, {}, ++lruClock_, curFrame, curFrame};
                    std::memcpy(e.tightBbox, tight, sizeof(tight));
                    entries_[preKey] = e;
                    attachEntry(e);
                } else {
                    ++stats_.fallbacksOverBudget;
                    prefixLen = 0u;
                }
            }
        }
    }
    for (size_t i = prefixLen; i < vis.size(); ++i) {
        pc.suffixStrokeIndices.push_back(vis[i].sourceIndex);
        lp.directBrushPoints += static_cast<uint32_t>(vis[i].stroke->points.size());
        ++stats_.directStrokesEmitted;
    }
    lp.components.push_back(std::move(pc));
}

bool GpuBrushPrefixPool::planFoldedAddRun(
    const std::vector<const MaskComponent*>& doneComps, const BrushGridKey& grid,
    uint32_t curFrame, void* asmPtr, void* planHashPtr, GpuBrushLayerPlan& lp
) {
    auto& asmBuf = *static_cast<BuildBufferAssembler*>(asmPtr);
    auto& planKeyHash = *static_cast<DualHash*>(planHashPtr);
    const size_t completedCount = doneComps.size();
    std::vector<std::vector<StrokeMeta>> visLists(completedCount);
    int32_t uBx0 = grid.width, uBy0 = grid.height, uBx1 = 0, uBy1 = 0;
    bool anyPaint = false;
    float tight[4]{1.0f, 1.0f, 0.0f, 0.0f};
    for (size_t k = 0u; k < completedCount; ++k) {
        const auto& stList = doneComps[k]->brush.strokes;
        visLists[k].reserve(stList.size());
        for (size_t si = 0u; si < stList.size(); ++si) {
            const auto sm = computeStrokeMeta(stList[si], si, grid);
            if (!sm.visible) continue;
            visLists[k].push_back(sm);
            if (!sm.stroke->erase) {
                if (!anyPaint) {
                    uBx0 = sm.bx0; uBy0 = sm.by0; uBx1 = sm.bx1; uBy1 = sm.by1;
                    std::memcpy(tight, sm.bbox, sizeof(sm.bbox)); anyPaint = true;
                } else {
                    uBx0 = std::min(uBx0, sm.bx0); uBy0 = std::min(uBy0, sm.by0);
                    uBx1 = std::max(uBx1, sm.bx1); uBy1 = std::max(uBy1, sm.by1);
                    tight[0] = std::min(tight[0], sm.bbox[0]); tight[1] = std::min(tight[1], sm.bbox[1]);
                    tight[2] = std::max(tight[2], sm.bbox[2]); tight[3] = std::max(tight[3], sm.bbox[3]);
                }
            }
        }
    }
    if (!anyPaint || uBx1 <= uBx0 || uBy1 <= uBy0) return true;

    const GpuBrushPrefixKey runKey = makeFoldedRunKey(doneComps, visLists, grid);
    auto pushFoldedEntry = [&](const Entry& e) {
        GpuBrushPlannedComponent pc{};
        pc.op = static_cast<uint32_t>(MaskBooleanOp::Add);
        pc.hasPrefix = true; pc.prefixOffsetFloats = e.offsetFloats;
        pc.bx0 = e.bx0; pc.by0 = e.by0; pc.bx1 = e.bx1; pc.by1 = e.by1;
        pc.hasTightBbox = e.hasTightBbox;
        std::memcpy(pc.tightBbox, e.tightBbox, sizeof(pc.tightBbox));
        lp.components.push_back(std::move(pc));
        planKeyHash.feedU32(e.offsetFloats);
        planKeyHash.feedU32(static_cast<uint32_t>(e.key.h0));
    };
    if (Entry* hit = findEntry(runKey)) {
        hit->pinnedFrameId = curFrame; ++stats_.prefixHits; pushFoldedEntry(*hit); return true;
    }

    const uint32_t bw = static_cast<uint32_t>(uBx1 - uBx0), bh = static_cast<uint32_t>(uBy1 - uBy0);
    const uint32_t needFloats = bw * bh;
    const uint32_t dstOff = allocateFloats(needFloats, curFrame);
    if (dstOff == kInvalidOffset) { ++stats_.fallbacksOverBudget; return false; }
    ++stats_.prefixMisses;
    asmBuf.emitInitOrCopy(dstOff, uBx0, uBy0, bw, bh, 0u, 0, 0, 0u, 0u);
    for (size_t k = 0u; k < completedCount; ++k) {
        if (visLists[k].empty()) continue;
        if ((doneComps[k]->opacity >= 99.999f) && !componentHasErase(*doneComps[k])) {
            asmBuf.emitStrokeBatches(visLists[k], 0u, visLists[k].size(), dstOff, uBx0, uBy0, bw, bh);
            continue;
        }
        int32_t cBx0 = 0, cBy0 = 0, cBx1 = 0, cBy1 = 0; bool cHasTight = false; float cTight[4]{};
        if (!computeStrokeMetaUnionBox(visLists[k], visLists[k].size(), cBx0, cBy0, cBx1, cBy1, cHasTight, cTight)) continue;
        const uint32_t cbw = static_cast<uint32_t>(cBx1 - cBx0), cbh = static_cast<uint32_t>(cBy1 - cBy0);
        const uint32_t scratchOff = allocateFloats(cbw * cbh, curFrame);
        if (scratchOff == kInvalidOffset) { freeFloats(dstOff, needFloats); ++stats_.fallbacksOverBudget; return false; }
        asmBuf.emitInitOrCopy(scratchOff, cBx0, cBy0, cbw, cbh, 0u, 0, 0, 0u, 0u);
        asmBuf.emitStrokeBatches(visLists[k], 0u, visLists[k].size(), scratchOff, cBx0, cBy0, cbw, cbh);
        asmBuf.emitFoldAdd(dstOff, uBx0, uBy0, bw, bh, scratchOff, cBx0, cBy0, cbw, cbh,
                           std::clamp(doneComps[k]->opacity * 0.01f, 0.0f, 1.0f));
        freeFloats(scratchOff, cbw * cbh);
    }
    Entry e{runKey, dstOff, needFloats, uBx0, uBy0, uBx1, uBy1, true, {}, ++lruClock_, curFrame, curFrame};
    std::memcpy(e.tightBbox, tight, sizeof(tight));
    entries_[runKey] = e;
    pushFoldedEntry(e);
    return true;
}

GpuBrushPrefixFramePlan GpuBrushPrefixPool::planFrame(
    const LocalMaskStackOptions& options, int width, int height, const float roiRect[4], bool allowCache
) {
    discardUnconfirmedFrame();
    GpuBrushPrefixFramePlan plan{};
    if (width <= 0 || height <= 0 || !options.valid() || !options.active()) return plan;
    const BrushGridKey grid = BrushGridKey::makeFromRoiRect(width, height, roiRect);
    const uint32_t curFrame = ++frameId_;
    unconfirmedFrameId_ = curFrame;
    BuildBufferAssembler asmBuf;
    DualHash planKeyHash;

    size_t anchorCursor = 0u;
    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        GpuBrushLayerPlan lp{};
        lp.sourceCompPlanBegin.assign(layer.components.size(), 0u);
        lp.sourceCompPlanEnd.assign(layer.components.size(), 0u);
        lp.sourceCompSkipped.assign(layer.components.size(), 0u);

        for (size_t ci = 0u; ci < layer.components.size(); ++ci) {
            const auto& comp = layer.components[ci];
            if (!comp.enabled || comp.opacity <= 0.0f || comp.kind != MaskComponentKind::Brush) continue;
            const size_t firstCompIdx = ci;
            std::vector<const MaskComponent*> runComps{&comp};
            std::vector<size_t> runPtOffsets{anchorCursor};
            std::vector<size_t> runIndices{ci};
            anchorCursor += comp.brush.totalPoints();
            if (allowCache && isMergeableAddBrushComp(comp)) {
                while (ci + 1u < layer.components.size()) {
                    const auto& nxt = layer.components[ci + 1u];
                    if (!nxt.enabled || nxt.opacity <= 0.0f) { ++ci; continue; }
                    if (!isMergeableAddBrushComp(nxt)) break;
                    ++ci;
                    runComps.push_back(&nxt);
                    runPtOffsets.push_back(anchorCursor);
                    runIndices.push_back(ci);
                    anchorCursor += nxt.brush.totalPoints();
                }
            }
            for (size_t ri = 1u; ri < runIndices.size(); ++ri) lp.sourceCompSkipped[runIndices[ri]] = 1u;
            lp.sourceCompPlanBegin[firstCompIdx] = static_cast<uint32_t>(lp.components.size());

            bool foldedOk = false;
            if (runComps.size() >= 2u && allowCache && maxBudgetFloats_ > 0u) {
                std::vector<const MaskComponent*> doneComps(runComps.begin(), runComps.end() - 1);
                foldedOk = planFoldedAddRun(doneComps, grid, curFrame, &asmBuf, &planKeyHash, lp);
            }
            if (foldedOk) {
                planSingleBrushComponent(*runComps.back(), runPtOffsets.back(), true, grid, allowCache, curFrame, &asmBuf, &planKeyHash, lp);
            } else {
                for (size_t k = 0u; k < runComps.size(); ++k) {
                    planSingleBrushComponent(*runComps[k], runPtOffsets[k], k + 1u == runComps.size(), grid, allowCache, curFrame, &asmBuf, &planKeyHash, lp);
                }
            }
            lp.sourceCompPlanEnd[firstCompIdx] = static_cast<uint32_t>(lp.components.size());
        }
        plan.layers.push_back(std::move(lp));
    }

    plan.requiredPoolFloats = allocatedFloats_;
    plan.buildDescWords = asmBuf.finalizeWords(grid);
    plan.buildDispatches = std::move(asmBuf.dispatches);
    plan.prefixCacheKeyHash = planKeyHash.h0 ^ (planKeyHash.h1 << 1u);
    stats_.buildDispatches += plan.buildDispatches.size();
    stats_.strokesBuilt += asmBuf.strokesBuilt;
    if (asmBuf.maxWork > stats_.maxDispatchPixelPointWork) stats_.maxDispatchPixelPointWork = asmBuf.maxWork;
    {
        std::lock_guard<std::mutex> lock(gLastGpuStatsMutex);
        gLastGpuStats = stats();
    }
    return plan;
}

GpuBrushPrefixPoolStats GpuBrushPrefixPool::stats() const noexcept {
    GpuBrushPrefixPoolStats s = stats_;
    s.allocatedPoolBytes = static_cast<size_t>(allocatedFloats_) * sizeof(float);
    s.budgetBytes = maxBudgetFloats_ * sizeof(float);
    s.entryCount = entries_.size();
    size_t used = 0u;
    for (const auto& kv : entries_) used += static_cast<size_t>(kv.second.capacityFloats) * sizeof(float);
    s.usedEntryBytes = used;
    return s;
}

void GpuBrushPrefixPool::resetStats() noexcept { stats_ = {}; }

GpuBrushPrefixPoolStats getLastGpuBrushPrefixStats() noexcept {
    std::lock_guard<std::mutex> lock(gLastGpuStatsMutex);
    return gLastGpuStats;
}

void resetLastGpuBrushPrefixStats() noexcept {
    std::lock_guard<std::mutex> lock(gLastGpuStatsMutex);
    gLastGpuStats = {};
}

} // namespace sony2fuji
