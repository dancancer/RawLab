#pragma STDC FP_CONTRACT OFF
#include "domain/effects/photo_local_masks_brush_cache.h"

#include "base/cpu_executor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <list>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace sony2fuji {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr size_t kMaxCacheEntries = 96u;
constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

inline uint32_t floatBits(float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

inline uint64_t splitMix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31u);
}

// 双独立 64 位哈希（FNV-1a + SplitMix 混合）组成 128 位内容摘要。
struct DualHash128 {
    uint64_t h0 = kFnvOffset;
    uint64_t h1 = 0x243F6A8885A308D3ull;

    inline void feedU32(uint32_t v) noexcept {
        h0 ^= static_cast<uint64_t>(v);
        h0 *= kFnvPrime;
        h1 = splitMix64(h1 ^ (static_cast<uint64_t>(v) + 0x9E3779B97F4A7C15ull));
    }
    inline void feedU64(uint64_t v) noexcept {
        feedU32(static_cast<uint32_t>(v & 0xFFFFFFFFull));
        feedU32(static_cast<uint32_t>(v >> 32u));
    }
    inline void feedFloat(float v) noexcept {
        feedU32(floatBits(v));
    }
};

// 严格前缀缓存键：覆盖画布尺寸、ROI 区域（所有进入坐标计算的几何量）以及全部笔触参数与点序列顺序。
struct CpuBrushPrefixKey {
    uint64_t h0 = 0u;
    uint64_t h1 = 0u;
    int width = 0;
    int height = 0;
    uint32_t roiBits[4]{};
    uint32_t strokeCount = 0u;
    uint32_t totalPoints = 0u;

    bool operator==(const CpuBrushPrefixKey& o) const noexcept {
        return h0 == o.h0 && h1 == o.h1 && width == o.width && height == o.height &&
               roiBits[0] == o.roiBits[0] && roiBits[1] == o.roiBits[1] &&
               roiBits[2] == o.roiBits[2] && roiBits[3] == o.roiBits[3] &&
               strokeCount == o.strokeCount && totalPoints == o.totalPoints;
    }
};

struct CpuBrushPrefixKeyHash {
    size_t operator()(const CpuBrushPrefixKey& k) const noexcept {
        return static_cast<size_t>(k.h0 ^ (k.h1 * 0x9E3779B97F4A7C15ull));
    }
};

inline void feedGridKey(DualHash128& h, const BrushGridKey& grid, CpuBrushPrefixKey& out) noexcept {
    out.width = grid.width;
    out.height = grid.height;
    out.roiBits[0] = floatBits(grid.roiOffsetX);
    out.roiBits[1] = floatBits(grid.roiOffsetY);
    out.roiBits[2] = floatBits(grid.roiScaleX);
    out.roiBits[3] = floatBits(grid.roiScaleY);
    h.feedU32(static_cast<uint32_t>(grid.width));
    h.feedU32(static_cast<uint32_t>(grid.height));
    for (uint32_t b : out.roiBits) h.feedU32(b);
    h.feedFloat(grid.fullWorkW);
    h.feedFloat(grid.fullWorkH);
}

inline void feedStrokeKey(DualHash128& h, const BrushStroke& st, uint32_t& totalPoints) noexcept {
    h.feedFloat(st.radius);
    h.feedFloat(st.feather);
    h.feedFloat(st.flow);
    h.feedFloat(st.density);
    h.feedU32((st.erase ? 1u : 0u) | (st.autoMask ? 2u : 0u));
    h.feedU64(static_cast<uint64_t>(st.points.size()));
    totalPoints += static_cast<uint32_t>(st.points.size());
    for (const auto& pt : st.points) {
        h.feedFloat(pt.x);
        h.feedFloat(pt.y);
    }
}

CpuBrushPrefixKey makeStrokePrefixKey(
    const BrushMask& brush,
    size_t count,
    const BrushGridKey& grid
) noexcept {
    CpuBrushPrefixKey key{};
    DualHash128 h;
    feedGridKey(h, grid, key);
    key.strokeCount = static_cast<uint32_t>(count);
    h.feedU32(key.strokeCount);
    for (size_t i = 0; i < count; ++i) {
        feedStrokeKey(h, brush.strokes[i], key.totalPoints);
    }
    key.h0 = h.h0;
    key.h1 = h.h1;
    return key;
}

inline float strokeSpatialFalloffExact(float dNorm, float inner) noexcept {
    if (dNorm >= 1.0f) return 0.0f;
    if (dNorm <= inner) return 1.0f;
    const float tF = std::clamp((dNorm - inner) / std::max(1.0f - inner, 1.0e-4f), 0.0f, 1.0f);
    return 0.5f * (1.0f + std::cos(kPi * tF));
}

// 单笔无 autoMask 笔触的水平条带光栅化：按段紧致包围盒累积最小平方距离 minD2，
// 每像素仅执行一次 sqrt/cos，与旧实现逐像素遍历全部线段严格逐比特一致（0 ULP）。
void rasterizeStrokeIntoBufferBand(
    const PreparedBrushStroke& ps,
    const BrushGridKey& grid,
    BrushAlphaBuffer& dst,
    int clipY0,
    int clipY1,
    std::vector<float>& scratchMinD2
) {
    if (!ps.hasPixels() || ps.source == nullptr || dst.empty()) return;
    const int x0 = std::max(ps.bx0, dst.bx0);
    const int y0 = std::max(ps.by0, std::max(dst.by0, clipY0));
    const int x1 = std::min(ps.bx1, dst.bx1);
    const int y1 = std::min(ps.by1, std::min(dst.by1, clipY1));
    if (x0 >= x1 || y0 >= y1) return;

    const auto& stroke = *ps.source;
    const size_t ptCount = stroke.points.size();
    const int dstW = dst.width();
    const float fWidth = static_cast<float>(std::max(grid.width, 1));
    const float fHeight = static_cast<float>(std::max(grid.height, 1));
    const float cutoffD2 = ps.radius * ps.radius * 1.0001f;
    const float infD2 = std::numeric_limits<float>::infinity();

    auto compositePixel = [&](float& alphaRef, float minD2) noexcept {
        float strokeMax = 0.0f;
        if (minD2 < cutoffD2) {
            const float dNorm = std::sqrt(minD2) / ps.radius;
            if (dNorm < 1.0f) {
                strokeMax = strokeSpatialFalloffExact(dNorm, ps.inner);
            }
        }
        const float strokeVal = std::min(
            ps.densityNorm,
            std::clamp(strokeMax * ps.flowNorm * ps.densityNorm, 0.0f, 1.0f));
        alphaRef = !ps.erase
            ? (1.0f - (1.0f - alphaRef) * (1.0f - strokeVal))
            : (alphaRef * (1.0f - strokeVal));
    };

    const size_t boxW = static_cast<size_t>(x1 - x0);
    const size_t boxH = static_cast<size_t>(y1 - y0);
    const bool useSegmentBinning = (ptCount > 8u) && (boxW * boxH <= 4u * 1024u * 1024u);

    if (ptCount == 1u) {
        const float ax = stroke.points[0].x * grid.scaleX;
        const float ay = stroke.points[0].y * grid.scaleY;
        for (int y = y0; y < y1; ++y) {
            const float v = evalBrushPixelCoordV(grid, y);
            if (v < ps.minV || v > ps.maxV) continue;
            const float py = v * grid.scaleY;
            const float dy = py - ay;
            const float dy2 = dy * dy;
            float* row = dst.alpha.data() + static_cast<size_t>(y - dst.by0) * static_cast<size_t>(dstW);
            for (int x = x0; x < x1; ++x) {
                const float u = evalBrushPixelCoordU(grid, x);
                if (u < ps.minU || u > ps.maxU) continue;
                const float px = u * grid.scaleX;
                const float dx = px - ax;
                compositePixel(row[x - dst.bx0], dx * dx + dy2);
            }
        }
        return;
    }

    if (useSegmentBinning) {
        const size_t area = boxW * boxH;
        scratchMinD2.assign(area, infD2);
        const float invRoiScaleX = 1.0f / std::max(grid.roiScaleX, 1.0e-6f);
        const float invRoiScaleY = 1.0f / std::max(grid.roiScaleY, 1.0e-6f);
        const float invScaleX = 1.0f / std::max(grid.scaleX, 1.0e-6f);
        const float invScaleY = 1.0f / std::max(grid.scaleY, 1.0e-6f);
        for (const auto& seg : ps.segments) {
            const float u0 = seg.minPx * invScaleX;
            const float u1 = seg.maxPx * invScaleX;
            const float v0 = seg.minPy * invScaleY;
            const float v1 = seg.maxPy * invScaleY;
            const int sx0 = std::max(x0, static_cast<int>(std::floor(((u0 - grid.roiOffsetX) * invRoiScaleX) * fWidth - 0.5f)) - 1);
            const int sx1 = std::min(x1, static_cast<int>(std::ceil(((u1 - grid.roiOffsetX) * invRoiScaleX) * fWidth - 0.5f)) + 2);
            const int sy0 = std::max(y0, static_cast<int>(std::floor(((v0 - grid.roiOffsetY) * invRoiScaleY) * fHeight - 0.5f)) - 1);
            const int sy1 = std::min(y1, static_cast<int>(std::ceil(((v1 - grid.roiOffsetY) * invRoiScaleY) * fHeight - 0.5f)) + 2);
            if (sx0 >= sx1 || sy0 >= sy1) continue;
            for (int y = sy0; y < sy1; ++y) {
                const float py = evalBrushPixelCoordV(grid, y) * grid.scaleY;
                if (py < seg.minPy || py > seg.maxPy) continue;
                float* dRow = scratchMinD2.data() + static_cast<size_t>(y - y0) * boxW;
                for (int x = sx0; x < sx1; ++x) {
                    const float px = evalBrushPixelCoordU(grid, x) * grid.scaleX;
                    if (px < seg.minPx || px > seg.maxPx) continue;
                    const float d2 = evalBrushSegmentDist2Exact(px, py, seg);
                    float& cell = dRow[static_cast<size_t>(x - x0)];
                    if (d2 < cell) cell = d2;
                }
            }
        }
        for (int y = y0; y < y1; ++y) {
            const float v = evalBrushPixelCoordV(grid, y);
            if (v < ps.minV || v > ps.maxV) continue;
            const float* dRow = scratchMinD2.data() + static_cast<size_t>(y - y0) * boxW;
            float* aRow = dst.alpha.data() + static_cast<size_t>(y - dst.by0) * static_cast<size_t>(dstW);
            for (int x = x0; x < x1; ++x) {
                const float u = evalBrushPixelCoordU(grid, x);
                if (u < ps.minU || u > ps.maxU) continue;
                compositePixel(aRow[x - dst.bx0], dRow[static_cast<size_t>(x - x0)]);
            }
        }
        return;
    }

    for (int y = y0; y < y1; ++y) {
        const float v = evalBrushPixelCoordV(grid, y);
        if (v < ps.minV || v > ps.maxV) continue;
        const float py = v * grid.scaleY;
        float* row = dst.alpha.data() + static_cast<size_t>(y - dst.by0) * static_cast<size_t>(dstW);
        for (int x = x0; x < x1; ++x) {
            const float u = evalBrushPixelCoordU(grid, x);
            if (u < ps.minU || u > ps.maxU) continue;
            const float px = u * grid.scaleX;
            float minD2 = infD2;
            for (const auto& seg : ps.segments) {
                if (px < seg.minPx || px > seg.maxPx || py < seg.minPy || py > seg.maxPy) continue;
                const float d2 = evalBrushSegmentDist2Exact(px, py, seg);
                if (d2 < minD2) minD2 = d2;
            }
            compositePixel(row[x - dst.bx0], minD2);
        }
    }
}

void copyAlphaBufferRegion(const BrushAlphaBuffer& src, BrushAlphaBuffer& dst) noexcept {
    if (src.empty() || dst.empty()) return;
    const int x0 = std::max(src.bx0, dst.bx0);
    const int y0 = std::max(src.by0, dst.by0);
    const int x1 = std::min(src.bx1, dst.bx1);
    const int y1 = std::min(src.by1, dst.by1);
    if (x0 >= x1 || y0 >= y1) return;
    const int srcW = src.width();
    const int dstW = dst.width();
    const size_t rowElems = static_cast<size_t>(x1 - x0);
    for (int y = y0; y < y1; ++y) {
        const float* s = src.alpha.data() + static_cast<size_t>(y - src.by0) * static_cast<size_t>(srcW) +
                         static_cast<size_t>(x0 - src.bx0);
        float* d = dst.alpha.data() + static_cast<size_t>(y - dst.by0) * static_cast<size_t>(dstW) +
                   static_cast<size_t>(x0 - dst.bx0);
        std::memcpy(d, s, rowElems * sizeof(float));
    }
}

// 线程安全的有界 LRU 前缀缓存：互斥锁保护索引与淘汰，返回的 shared_ptr<const BrushAlphaBuffer> 不可变，
// 预览、蒙版叠加、分块与导出线程可完全并发只读访问。
class CpuBrushPrefixLru {
public:
    std::shared_ptr<const BrushAlphaBuffer> find(const CpuBrushPrefixKey& key) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = map_.find(key);
        if (it == map_.end()) return nullptr;
        lru_.splice(lru_.begin(), lru_, it->second);
        ++stats_.prefixHits;
        return it->second->buf;
    }

    void insert(const CpuBrushPrefixKey& key, std::shared_ptr<const BrushAlphaBuffer> buf) {
        if (!buf) return;
        const size_t bytes = buf->memoryBytes();
        std::lock_guard<std::mutex> lock(mu_);
        if (budgetBytes_ == 0u || bytes > budgetBytes_) return;
        auto it = map_.find(key);
        if (it != map_.end()) {
            totalBytes_ -= it->second->bytes;
            it->second->buf = std::move(buf);
            it->second->bytes = bytes;
            totalBytes_ += bytes;
            lru_.splice(lru_.begin(), lru_, it->second);
        } else {
            lru_.push_front(Entry{key, std::move(buf), bytes});
            map_[key] = lru_.begin();
            totalBytes_ += bytes;
        }
        evictLocked();
    }

    bool observeFullKeyAndShouldPromote(const CpuBrushPrefixKey& fullKey) {
        std::lock_guard<std::mutex> lock(mu_);
        if (seenFullKeys_.count(fullKey) != 0u) return true;
        if (seenFullKeys_.size() >= 64u) seenFullKeys_.clear();
        seenFullKeys_.insert(fullKey);
        return false;
    }

    void noteMiss() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.prefixMisses;
    }
    void noteIncremental() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.incrementalUpdates;
    }
    void noteRasterized(uint64_t count) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        stats_.strokesRasterized += count;
    }
    void noteExportBypass() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        ++stats_.exportBypasses;
    }

    void clear() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        map_.clear();
        lru_.clear();
        totalBytes_ = 0u;
        seenFullKeys_.clear();
    }

    void setBudget(size_t bytes) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        budgetBytes_ = bytes;
        evictLocked();
    }

    size_t budgetBytes() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return budgetBytes_;
    }

    LocalMaskBrushCacheStats stats() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        LocalMaskBrushCacheStats out = stats_;
        out.cachedBytes = totalBytes_;
        out.cachedEntries = lru_.size();
        out.budgetBytes = budgetBytes_;
        return out;
    }

    void resetStats() noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        stats_ = {};
    }

private:
    struct Entry {
        CpuBrushPrefixKey key;
        std::shared_ptr<const BrushAlphaBuffer> buf;
        size_t bytes = 0u;
    };

    void evictLocked() noexcept {
        while (!lru_.empty() && (totalBytes_ > budgetBytes_ || lru_.size() > kMaxCacheEntries)) {
            const auto& back = lru_.back();
            totalBytes_ -= back.bytes;
            map_.erase(back.key);
            lru_.pop_back();
            ++stats_.evictions;
        }
    }

    mutable std::mutex mu_;
    std::list<Entry> lru_;
    std::unordered_map<CpuBrushPrefixKey, std::list<Entry>::iterator, CpuBrushPrefixKeyHash> map_;
    size_t totalBytes_ = 0u;
    size_t budgetBytes_ = kDefaultCpuBrushPrefixCacheBytes;
    std::unordered_set<CpuBrushPrefixKey, CpuBrushPrefixKeyHash> seenFullKeys_;
    LocalMaskBrushCacheStats stats_{};
};

CpuBrushPrefixLru& cpuBrushCache() {
    // 故意不析构：Linux 缩略图等静态对象持有的会话在退出阶段才销毁，~Pipeline 那时仍会清空本缓存。
    static auto* instance = new CpuBrushPrefixLru();
    return *instance;
}

std::atomic<bool> gCpuBrushCacheEnabled{true};

std::shared_ptr<const BrushAlphaBuffer> buildOrExtendCpuPrefix(
    const BrushMask& brush,
    size_t prefixCount,
    const BrushGridKey& grid,
    const CpuBrushPrefixKey& targetKey,
    const std::vector<PreparedBrushStroke>& prepared
) {
    auto& cache = cpuBrushCache();
    int uBx0 = grid.width, uBy0 = grid.height, uBx1 = 0, uBy1 = 0;
    bool anyPaint = false;
    for (size_t i = 0; i < prefixCount; ++i) {
        const auto& ps = prepared[i];
        if (!ps.hasPixels()) continue;
        if (!ps.erase) {
            if (!anyPaint) {
                uBx0 = ps.bx0; uBy0 = ps.by0; uBx1 = ps.bx1; uBy1 = ps.by1;
                anyPaint = true;
            } else {
                uBx0 = std::min(uBx0, ps.bx0);
                uBy0 = std::min(uBy0, ps.by0);
                uBx1 = std::max(uBx1, ps.bx1);
                uBy1 = std::max(uBy1, ps.by1);
            }
        }
    }
    if (!anyPaint || uBx0 >= uBx1 || uBy0 >= uBy1) {
        auto emptyBuf = std::make_shared<BrushAlphaBuffer>();
        cache.insert(targetKey, emptyBuf);
        return emptyBuf;
    }

    // 检查是否可从 prefix[0..prefixCount-2] 增量追加单笔（仅需光栅化 1 笔，同时保留旧前缀供 Undo 瞬间命中）。
    std::shared_ptr<const BrushAlphaBuffer> seedBuf;
    size_t startIdx = 0u;
    if (prefixCount >= 2u) {
        const CpuBrushPrefixKey prevKey = makeStrokePrefixKey(brush, prefixCount - 1u, grid);
        if (auto prev = cache.find(prevKey)) {
            seedBuf = std::move(prev);
            startIdx = prefixCount - 1u;
            cache.noteIncremental();
        }
    }
    if (!seedBuf) {
        cache.noteMiss();
    }

    const size_t bufW = static_cast<size_t>(uBx1 - uBx0);
    const size_t bufH = static_cast<size_t>(uBy1 - uBy0);
    const size_t bufBytes = bufW * bufH * sizeof(float);
    if (bufBytes > cache.budgetBytes()) {
        return nullptr;
    }

    auto out = std::make_shared<BrushAlphaBuffer>();
    out->bx0 = uBx0;
    out->by0 = uBy0;
    out->bx1 = uBx1;
    out->by1 = uBy1;
    out->alpha.assign(bufW * bufH, 0.0f);
    if (seedBuf && !seedBuf->empty()) {
        copyAlphaBufferRegion(*seedBuf, *out);
    }

    uint64_t rasterized = 0u;
    for (size_t i = startIdx; i < prefixCount; ++i) {
        if (prepared[i].hasPixels()) ++rasterized;
    }
    if (rasterized > 0u) {
        constexpr int kBandRows = 32;
        const size_t bandCount = (bufH + static_cast<size_t>(kBandRows) - 1u) / static_cast<size_t>(kBandRows);
        const bool useParallel = (bandCount >= 2u) && (bufW * bufH >= 16384u);
        auto runBands = [&](size_t bBegin, size_t bEnd) {
            std::vector<float> scratchMinD2;
            for (size_t b = bBegin; b < bEnd; ++b) {
                const int by0 = uBy0 + static_cast<int>(b) * kBandRows;
                const int by1 = std::min(uBy1, by0 + kBandRows);
                for (size_t i = startIdx; i < prefixCount; ++i) {
                    const auto& ps = prepared[i];
                    if (ps.by1 <= by0 || ps.by0 >= by1 || !ps.hasPixels()) continue;
                    rasterizeStrokeIntoBufferBand(ps, grid, *out, by0, by1, scratchMinD2);
                }
            }
        };
        if (useParallel) {
            CpuExecutor::parallelForRanges(bandCount, 1u, [&](size_t bBegin, size_t bEnd) {
                runBands(bBegin, bEnd);
            });
        } else {
            runBands(0u, bandCount);
        }
    }
    cache.noteRasterized(rasterized);
    cache.insert(targetKey, out);
    return out;
}

} // namespace

BrushGridKey BrushGridKey::make(int width, int height, const SubRectMap& roiMap) noexcept {
    BrushGridKey g{};
    g.width = width;
    g.height = height;
    if (roiMap.active()) {
        const float fullW = static_cast<float>(roiMap.fullWidth);
        const float fullH = static_cast<float>(roiMap.fullHeight);
        g.roiOffsetX = static_cast<float>(roiMap.sourceX0) / fullW;
        g.roiOffsetY = static_cast<float>(roiMap.sourceY0) / fullH;
        g.roiScaleX = static_cast<float>(roiMap.sourceSpanX) / fullW;
        g.roiScaleY = static_cast<float>(roiMap.sourceSpanY) / fullH;
        g.fullWorkW = static_cast<float>(width) / std::max(g.roiScaleX, 1.0e-6f);
        g.fullWorkH = static_cast<float>(height) / std::max(g.roiScaleY, 1.0e-6f);
    } else {
        g.roiOffsetX = 0.0f;
        g.roiOffsetY = 0.0f;
        g.roiScaleX = 1.0f;
        g.roiScaleY = 1.0f;
        g.fullWorkW = static_cast<float>(std::max(width, 1));
        g.fullWorkH = static_cast<float>(std::max(height, 1));
    }
    const float refDim = std::max(g.fullWorkW, g.fullWorkH);
    g.scaleX = g.fullWorkW / std::max(refDim, 1.0f);
    g.scaleY = g.fullWorkH / std::max(refDim, 1.0f);
    return g;
}

BrushGridKey BrushGridKey::makeFromRoiRect(int width, int height, const float roiRect[4]) noexcept {
    BrushGridKey g{};
    g.width = width;
    g.height = height;
    g.roiOffsetX = roiRect ? roiRect[0] : 0.0f;
    g.roiOffsetY = roiRect ? roiRect[1] : 0.0f;
    g.roiScaleX = (roiRect && roiRect[2] > 1.0e-6f) ? roiRect[2] : 1.0f;
    g.roiScaleY = (roiRect && roiRect[3] > 1.0e-6f) ? roiRect[3] : 1.0f;
    g.fullWorkW = static_cast<float>(std::max(width, 1)) / g.roiScaleX;
    g.fullWorkH = static_cast<float>(std::max(height, 1)) / g.roiScaleY;
    const float refDim = std::max(g.fullWorkW, g.fullWorkH);
    g.scaleX = g.fullWorkW / std::max(refDim, 1.0f);
    g.scaleY = g.fullWorkH / std::max(refDim, 1.0f);
    return g;
}

PreparedBrushStroke prepareBrushStrokeGeometry(
    const BrushStroke& stroke,
    size_t pointStartOffset,
    const BrushGridKey& grid
) {
    PreparedBrushStroke ps{};
    ps.source = &stroke;
    ps.pointStartOffset = pointStartOffset;
    if (stroke.points.empty() || grid.width <= 0 || grid.height <= 0) return ps;
    ps.radius = std::max(stroke.radius, 1.0e-4f);
    const float featherNorm = std::clamp(stroke.feather * 0.01f, 0.0f, 1.0f);
    ps.inner = 1.0f - featherNorm;
    ps.invSpan = 1.0f / std::max(1.0f - ps.inner, 1.0e-4f);
    ps.flowNorm = std::clamp(stroke.flow * 0.01f, 0.0f, 1.0f);
    ps.densityNorm = std::clamp(stroke.density * 0.01f, 0.0f, 1.0f);
    ps.erase = stroke.erase;
    ps.autoMask = stroke.autoMask;

    const float rx = ps.radius / std::max(grid.scaleX, 1.0e-6f) + 1.0e-4f;
    const float ry = ps.radius / std::max(grid.scaleY, 1.0e-6f) + 1.0e-4f;
    float minX = stroke.points[0].x, maxX = minX;
    float minY = stroke.points[0].y, maxY = minY;
    for (const auto& pt : stroke.points) {
        minX = std::min(minX, pt.x);
        maxX = std::max(maxX, pt.x);
        minY = std::min(minY, pt.y);
        maxY = std::max(maxY, pt.y);
    }
    ps.minU = minX - rx;
    ps.maxU = maxX + rx;
    ps.minV = minY - ry;
    ps.maxV = maxY + ry;

    const float invRoiX = 1.0f / std::max(grid.roiScaleX, 1.0e-6f);
    const float invRoiY = 1.0f / std::max(grid.roiScaleY, 1.0e-6f);
    const float fx0 = ((ps.minU - grid.roiOffsetX) * invRoiX) * static_cast<float>(grid.width) - 0.5f;
    const float fx1 = ((ps.maxU - grid.roiOffsetX) * invRoiX) * static_cast<float>(grid.width) - 0.5f;
    const float fy0 = ((ps.minV - grid.roiOffsetY) * invRoiY) * static_cast<float>(grid.height) - 0.5f;
    const float fy1 = ((ps.maxV - grid.roiOffsetY) * invRoiY) * static_cast<float>(grid.height) - 0.5f;
    ps.bx0 = std::max(0, static_cast<int>(std::floor(fx0)));
    ps.bx1 = std::min(grid.width, static_cast<int>(std::ceil(fx1)) + 1);
    ps.by0 = std::max(0, static_cast<int>(std::floor(fy0)));
    ps.by1 = std::min(grid.height, static_cast<int>(std::ceil(fy1)) + 1);

    if (ps.hasPixels() && stroke.points.size() >= 2u) {
        const float pad = ps.radius + 1.0e-4f;
        ps.segments.reserve(stroke.points.size() - 1u);
        for (size_t i = 0; i + 1u < stroke.points.size(); ++i) {
            PreparedBrushSegment seg{};
            seg.ax = stroke.points[i].x * grid.scaleX;
            seg.ay = stroke.points[i].y * grid.scaleY;
            const float bx = stroke.points[i + 1u].x * grid.scaleX;
            const float by = stroke.points[i + 1u].y * grid.scaleY;
            seg.abx = bx - seg.ax;
            seg.aby = by - seg.ay;
            seg.ab2 = seg.abx * seg.abx + seg.aby * seg.aby;
            seg.minPx = std::min(seg.ax, bx) - pad;
            seg.maxPx = std::max(seg.ax, bx) + pad;
            seg.minPy = std::min(seg.ay, by) - pad;
            seg.maxPy = std::max(seg.ay, by) + pad;
            ps.segments.push_back(seg);
        }
    }
    return ps;
}

bool layerReadsPixelColorCpu(const LocalMaskLayer& layer) noexcept {
    for (const auto& comp : layer.components) {
        if (!comp.enabled || comp.opacity <= 0.0f) continue;
        if (comp.kind == MaskComponentKind::LuminanceRange ||
            comp.kind == MaskComponentKind::ColorRange ||
            comp.kind == MaskComponentKind::LowSatProtect) {
            return true;
        }
        if (comp.kind == MaskComponentKind::Brush) {
            for (const auto& st : comp.brush.strokes) {
                if (st.autoMask && !st.points.empty()) return true;
            }
        }
    }
    return false;
}

std::vector<ResolvedCpuBrushComponent> prepareLayerBrushesCpu(
    const LocalMaskLayer& layer,
    const BrushGridKey& grid,
    size_t layerPointOffset
) {
    size_t lastBrushIdx = layer.components.size();
    for (size_t i = 0; i < layer.components.size(); ++i) {
        const auto& comp = layer.components[i];
        if (comp.enabled && comp.opacity > 0.0f && comp.kind == MaskComponentKind::Brush) {
            lastBrushIdx = i;
        }
    }
    std::vector<ResolvedCpuBrushComponent> resolved;
    size_t ptCursor = layerPointOffset;
    for (size_t i = 0; i < layer.components.size(); ++i) {
        const auto& comp = layer.components[i];
        if (!comp.enabled || comp.opacity <= 0.0f || comp.kind != MaskComponentKind::Brush) continue;
        resolved.push_back(resolveCpuBrushComponent(comp.brush, grid, ptCursor, i == lastBrushIdx));
        ptCursor += comp.brush.totalPoints();
    }
    return resolved;
}

ResolvedCpuBrushComponent resolveCpuBrushComponent(
    const BrushMask& brush,
    const BrushGridKey& grid,
    size_t pointStartOffset,
    bool isTrailingComponent
) {
    ResolvedCpuBrushComponent out{};
    const size_t n = brush.strokes.size();
    if (n == 0u || grid.width <= 0 || grid.height <= 0) return out;

    // 仅扫描一次 autoMask 标记与点偏移，命中缓存时绝不为已缓存前缀笔触分配 PreparedBrushStroke。
    size_t nonAutoPrefixMax = 0u;
    bool prefixStillNonAuto = true;
    std::vector<size_t> strokePtOffsets;
    strokePtOffsets.reserve(n);
    size_t ptCursor = pointStartOffset;
    for (size_t i = 0; i < n; ++i) {
        strokePtOffsets.push_back(ptCursor);
        const auto& st = brush.strokes[i];
        ptCursor += st.points.size();
        if (prefixStillNonAuto && !st.autoMask) {
            nonAutoPrefixMax = i + 1u;
        } else {
            prefixStillNonAuto = false;
        }
    }

    auto appendSuffix = [&](size_t fromIdx) {
        for (size_t i = fromIdx; i < n; ++i) {
            PreparedBrushStroke ps = prepareBrushStrokeGeometry(brush.strokes[i], strokePtOffsets[i], grid);
            if (!ps.hasPixels()) continue;
            if (!out.hasSuffix) {
                out.suffixBx0 = ps.bx0;
                out.suffixBy0 = ps.by0;
                out.suffixBx1 = ps.bx1;
                out.suffixBy1 = ps.by1;
                out.hasSuffix = true;
            } else {
                out.suffixBx0 = std::min(out.suffixBx0, ps.bx0);
                out.suffixBy0 = std::min(out.suffixBy0, ps.by0);
                out.suffixBx1 = std::max(out.suffixBx1, ps.bx1);
                out.suffixBy1 = std::max(out.suffixBy1, ps.by1);
            }
            out.suffix.push_back(std::move(ps));
        }
    };

    auto preparePrefixRange = [&](size_t count) {
        std::vector<PreparedBrushStroke> prepared;
        prepared.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            prepared.push_back(prepareBrushStrokeGeometry(brush.strokes[i], strokePtOffsets[i], grid));
        }
        return prepared;
    };

    const size_t totalGridPixels = static_cast<size_t>(grid.width) * static_cast<size_t>(grid.height);
    if (!gCpuBrushCacheEnabled.load(std::memory_order_relaxed) || nonAutoPrefixMax == 0u) {
        appendSuffix(0u);
        return out;
    }
    // 全尺寸导出（如 33MP/45MP）绝不驻留巨型浮点前缀缓冲：跳过缓存，直接以预计算紧致包围盒后缀求值。
    if (totalGridPixels > kCpuBrushPrefixMaxCachePixels) {
        cpuBrushCache().noteExportBypass();
        appendSuffix(0u);
        return out;
    }

    auto& cache = cpuBrushCache();
    // 1) 优先查完整非 autoMask 前缀命中（静止组件、非末层、调参拖动与 Undo 场景）。
    if (nonAutoPrefixMax >= 2u || (nonAutoPrefixMax == 1u && brush.strokes[0].points.size() > 24u)) {
        const CpuBrushPrefixKey fullKey = makeStrokePrefixKey(brush, nonAutoPrefixMax, grid);
        if (auto hit = cache.find(fullKey)) {
            out.prefix = std::move(hit);
            appendSuffix(nonAutoPrefixMax);
            return out;
        }
        // 非末画笔组件（已完成组件）或连续两次相同完整键（笔触已停稳）：直接提升为完整缓存，后续零后缀开销。
        if (nonAutoPrefixMax == n && (!isTrailingComponent || cache.observeFullKeyAndShouldPromote(fullKey))) {
            const auto prepared = preparePrefixRange(nonAutoPrefixMax);
            if (auto built = buildOrExtendCpuPrefix(brush, nonAutoPrefixMax, grid, fullKey, prepared)) {
                out.prefix = std::move(built);
                return out;
            }
        }
    }

    // 2) 绘制增长场景：缓存前 N-1 笔，仅保留最后 1 笔作为后缀实时求值。
    const size_t targetPrefix = (nonAutoPrefixMax == n && n >= 2u) ? (n - 1u) : nonAutoPrefixMax;
    if (targetPrefix >= 1u && (targetPrefix >= 2u || brush.strokes[0].points.size() > 24u)) {
        const CpuBrushPrefixKey preKey = makeStrokePrefixKey(brush, targetPrefix, grid);
        if (auto hit = cache.find(preKey)) {
            out.prefix = std::move(hit);
            appendSuffix(targetPrefix);
            return out;
        }
        const auto prepared = preparePrefixRange(targetPrefix);
        if (auto built = buildOrExtendCpuPrefix(brush, targetPrefix, grid, preKey, prepared)) {
            out.prefix = std::move(built);
            appendSuffix(targetPrefix);
            return out;
        }
    }

    appendSuffix(0u);
    return out;
}

void clearLocalMaskBrushPrefixCache() noexcept {
    cpuBrushCache().clear();
}

LocalMaskBrushCacheStats getLocalMaskBrushCacheStats() noexcept {
    return cpuBrushCache().stats();
}

void resetLocalMaskBrushCacheStats() noexcept {
    cpuBrushCache().resetStats();
}

void setLocalMaskBrushCacheEnabledForTesting(bool enabled) noexcept {
    gCpuBrushCacheEnabled.store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        cpuBrushCache().clear();
    }
}

void setLocalMaskBrushCacheBudgetForTesting(size_t budgetBytes) noexcept {
    cpuBrushCache().setBudget(budgetBytes);
}

} // namespace sony2fuji
