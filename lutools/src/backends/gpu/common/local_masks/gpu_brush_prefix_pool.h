#pragma once

#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_local_masks_brush_cache.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sony2fuji {

// 单次 GPU dispatch 允许的最大 (像素数 × 笔触点数) 工作量上界，确保移动端 GPU 远离看门狗超时。
inline constexpr uint64_t kMaxGpuBrushPixelPointWork = 256ull * 1024ull * 1024ull;
// 单次前缀构建批次允许的最大笔触点数与笔触数。
inline constexpr uint32_t kMaxGpuBrushBatchPoints = 1024u;
inline constexpr uint32_t kMaxGpuBrushBatchStrokes = 32u;

#if defined(__APPLE__) && TARGET_OS_IPHONE
inline constexpr size_t kDefaultGpuBrushPrefixPoolBytes = 48u * 1024u * 1024u;
#elif defined(__ANDROID__)
inline constexpr size_t kDefaultGpuBrushPrefixPoolBytes = 64u * 1024u * 1024u;
#else
inline constexpr size_t kDefaultGpuBrushPrefixPoolBytes = 128u * 1024u * 1024u;
#endif

// 单次前缀构建 dispatch 指令（已按 kMaxGpuBrushPixelPointWork 切片，跨 Metal/GLES/D3D11 共享）。
struct GpuBrushBuildDispatch {
    uint32_t jobIndex = 0u;
    uint32_t pixelOffset = 0u;
    uint32_t pixelCount = 0u;
    uint32_t pointCount = 0u;
};

// 打包后的单画笔组件或合并 Add 段的 GPU 计划。
struct GpuBrushPlannedComponent {
    uint32_t op = 0u;
    uint32_t inverted = 0u;
    float opacityNorm = 1.0f;
    bool hasPrefix = false;
    uint32_t prefixOffsetFloats = 0u;
    int32_t bx0 = 0;
    int32_t by0 = 0;
    int32_t bx1 = 0;
    int32_t by1 = 0;
    bool hasTightBbox = false;
    float tightBbox[4]{1.0f, 1.0f, 0.0f, 0.0f};
    const BrushMask* suffixSource = nullptr;
    size_t suffixPointStartOffset = 0u;
    std::vector<size_t> suffixStrokeIndices;
};

struct GpuBrushLayerPlan {
    std::vector<GpuBrushPlannedComponent> components;
    // 源组件下标 -> 本层计划中对应的画笔项范围 [begin, end)（仅在组件为画笔 run 首元素时非空）。
    std::vector<uint32_t> sourceCompPlanBegin;
    std::vector<uint32_t> sourceCompPlanEnd;
    std::vector<uint8_t> sourceCompSkipped;
    uint32_t directBrushPoints = 0u;
};

struct GpuBrushPrefixFramePlan {
    uint32_t requiredPoolFloats = 0u;
    std::vector<uint32_t> buildDescWords;
    std::vector<GpuBrushBuildDispatch> buildDispatches;
    std::vector<GpuBrushLayerPlan> layers;
    uint64_t prefixCacheKeyHash = 0u;
};

struct GpuBrushPrefixPoolStats {
    uint64_t prefixHits = 0u;
    uint64_t prefixMisses = 0u;
    uint64_t incrementalAppends = 0u;
    uint64_t buildDispatches = 0u;
    uint64_t strokesBuilt = 0u;
    uint64_t directStrokesEmitted = 0u;
    uint64_t fallbacksOverBudget = 0u;
    uint64_t evictions = 0u;
    uint64_t maxDispatchPixelPointWork = 0u;
    size_t allocatedPoolBytes = 0u;
    size_t usedEntryBytes = 0u;
    size_t budgetBytes = 0u;
    size_t entryCount = 0u;
};

struct GpuBrushPrefixKey {
    uint64_t h0 = 0u;
    uint64_t h1 = 0u;
    int width = 0;
    int height = 0;
    uint32_t roiBits[4]{};
    uint32_t strokeCount = 0u;
    uint32_t totalPoints = 0u;
    uint32_t componentCount = 0u;

    bool operator==(const GpuBrushPrefixKey& o) const noexcept {
        return h0 == o.h0 && h1 == o.h1 && width == o.width && height == o.height &&
               roiBits[0] == o.roiBits[0] && roiBits[1] == o.roiBits[1] &&
               roiBits[2] == o.roiBits[2] && roiBits[3] == o.roiBits[3] &&
               strokeCount == o.strokeCount && totalPoints == o.totalPoints &&
               componentCount == o.componentCount;
    }
};

struct GpuBrushPrefixKeyHash {
    size_t operator()(const GpuBrushPrefixKey& k) const noexcept {
        return static_cast<size_t>(k.h0 ^ (k.h1 * 0x9E3779B97F4A7C15ull));
    }
};

// 纯 C++ GPU 驻留画笔前缀显存池与调度规划器（零 GPU API 依赖，Metal / GLES / D3D11 共用）。
class GpuBrushPrefixPool {
public:
    explicit GpuBrushPrefixPool(size_t budgetBytes = kDefaultGpuBrushPrefixPoolBytes) noexcept;

    void setBudgetBytes(size_t budgetBytes) noexcept;
    size_t budgetBytes() const noexcept { return maxBudgetFloats_ * sizeof(float); }
    size_t allocatedBytes() const noexcept { return allocatedFloats_ * sizeof(float); }

    // 切照片或内存吃紧时彻底清空全部 GPU 前缀槽位与自由链表。
    void clear() noexcept;

    // 规划本帧所有激活层的画笔前缀引用、增量/冷态 GPU 构建指令及有界 dispatch 切片。
    // allowCache == false 用于全尺寸分带导出（不向驻留池写入任何前缀，仍保持有界 dispatch）。
    GpuBrushPrefixFramePlan planFrame(
        const LocalMaskStackOptions& options,
        int width,
        int height,
        const float roiRect[4],
        bool allowCache
    );

    // 本帧的构建指令已随整帧成功提交。未确认的帧（取消、报错、异常）新建的槽位没有可靠内容，
    // 由失败路径或下一次 planFrame 丢弃；更早帧的前缀保留，下一帧仍可增量续建。
    void confirmFrame() noexcept { unconfirmedFrameId_ = 0u; }
    void discardUnconfirmedFrame() noexcept;

    GpuBrushPrefixPoolStats stats() const noexcept;
    void resetStats() noexcept;

private:
    struct Span {
        uint32_t offset = 0u;
        uint32_t count = 0u;
    };

    struct Entry {
        GpuBrushPrefixKey key{};
        uint32_t offsetFloats = 0u;
        uint32_t capacityFloats = 0u;
        int32_t bx0 = 0;
        int32_t by0 = 0;
        int32_t bx1 = 0;
        int32_t by1 = 0;
        bool hasTightBbox = false;
        float tightBbox[4]{1.0f, 1.0f, 0.0f, 0.0f};
        uint64_t lruTick = 0u;
        uint32_t pinnedFrameId = 0u;
        uint32_t builtFrameId = 0u;
    };

    static constexpr uint32_t kInvalidOffset = std::numeric_limits<uint32_t>::max();

    Entry* findEntry(const GpuBrushPrefixKey& key) noexcept;
    uint32_t allocateFloats(uint32_t countFloats, uint32_t currentFrameId) noexcept;
    void freeFloats(uint32_t offsetFloats, uint32_t countFloats) noexcept;
    bool evictOneUnpinned(uint32_t currentFrameId) noexcept;

    void planSingleBrushComponent(
        const MaskComponent& comp,
        size_t compPtOffset,
        bool isTrailingActive,
        const BrushGridKey& grid,
        bool allowCache,
        uint32_t curFrame,
        void* asmPtr,
        void* planHashPtr,
        GpuBrushLayerPlan& lp
    );

    bool planFoldedAddRun(
        const std::vector<const MaskComponent*>& doneComps,
        const BrushGridKey& grid,
        uint32_t curFrame,
        void* asmPtr,
        void* planHashPtr,
        GpuBrushLayerPlan& lp
    );

    size_t maxBudgetFloats_ = 0u;
    uint32_t allocatedFloats_ = 0u;
    uint64_t lruClock_ = 0u;
    uint32_t frameId_ = 0u;
    uint32_t unconfirmedFrameId_ = 0u;
    std::vector<Span> freeSpans_;
    std::unordered_map<GpuBrushPrefixKey, Entry, GpuBrushPrefixKeyHash> entries_;
    std::unordered_set<GpuBrushPrefixKey, GpuBrushPrefixKeyHash> seenFullKeys_;
    GpuBrushPrefixPoolStats stats_{};
};

// 计算 localMasksExecute 单次像素块上限（防止大笔触未命中或分带导出触发 GPU 看门狗）。
inline uint32_t gpuLocalMaskMaxPixelsPerDispatch(uint32_t directBrushPoints) noexcept {
    if (directBrushPoints <= 16u) return std::numeric_limits<uint32_t>::max();
    const uint64_t cap = kMaxGpuBrushPixelPointWork / static_cast<uint64_t>(directBrushPoints);
    return static_cast<uint32_t>(std::max<uint64_t>(4096ull, std::min<uint64_t>(cap, 0xFFFFFFFFull)));
}

// 进程级最近一次 GPU 规划统计（供测试验证有界 dispatch 与零冗余重建）。
GpuBrushPrefixPoolStats getLastGpuBrushPrefixStats() noexcept;
void resetLastGpuBrushPrefixStats() noexcept;

} // namespace sony2fuji
