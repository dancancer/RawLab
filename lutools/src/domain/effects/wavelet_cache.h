#pragma once
#include "domain/effects/wavelet_denoise.h"
#include <array>
#include <cstdint>

struct sony2fuji_session;

namespace sony2fuji {

struct WaveletCacheDiagnostics {
    uint64_t filterRuns = 0, appliedRuns = 0, outputHits = 0, analysisHits = 0;
    size_t previewBytes = 0;
    bool hasStoredMode = false;
    GpuMode lastStoredMode = GpuMode::Off;
};

class WaveletRenderCache {
public:
    static constexpr size_t defaultPreviewBudget = 128u * 1024 * 1024;
    struct Entry {
        std::string key;
        ImageData image;
        WaveletDenoiseAnalysisCache analysis;
        WaveletDenoiseOptions options;
        GpuMode mode = GpuMode::Off;
        bool cpuExecuted = true;
        uint64_t gpuRevision = 0;
        uint64_t used = 0;
        bool completed = false;
        bool matches(const WaveletDenoiseOptions& value, GpuMode backend) const {
            return completed && options == value && mode == backend;
        }
    };

    explicit WaveletRenderCache(size_t budget = defaultPreviewBudget) : previewBudget(budget) {}
    WaveletCacheDiagnostics diagnostics;

    Entry& select(const std::string& key, bool viewport) {
        Entry* entry = &exact;
        if (viewport) {
            entry = previews[0].used <= previews[1].used ? &previews[0] : &previews[1];
            for (auto& candidate : previews) if (candidate.key == key) { entry = &candidate; break; }
        }
        if (entry->key != key) { *entry = Entry(); entry->key = key; }
        entry->used = ++clock;
        return *entry;
    }

    Entry& selectRoi(const std::string& key) {
        if (roi.key != key) { roi = Entry(); roi.key = key; }
        roi.used = ++clock;
        return roi;
    }

    void clearRoi() noexcept { roi = Entry(); }

    size_t previewBytes() const {
        size_t bytes = roi.image.pixels.size() * sizeof(RGB);
        for (const auto& entry : previews) bytes += entry.image.pixels.size() * sizeof(RGB);
        return bytes;
    }

    void store(Entry& entry, const ImageData& image, const WaveletDenoiseOptions& options, GpuMode mode,
               bool cpuExecuted = true, uint64_t gpuRevision = 0) {
        if (image.pixels.size() * sizeof(RGB) > previewBudget) {
            entry.image = {}; entry.completed = false; entry.gpuRevision = 0;
            return;
        }
        ImageData replacement = image;
        entry.image = std::move(replacement);
        entry.options = options; entry.mode = mode; entry.cpuExecuted = cpuExecuted;
        entry.gpuRevision = gpuRevision; entry.completed = true;
        diagnostics.hasStoredMode = true;
        diagnostics.lastStoredMode = mode;
        while (previewBytes() > previewBudget) {
            Entry* oldest = nullptr;
            auto consider = [&](Entry& candidate) {
                if (&candidate != &entry && !candidate.image.pixels.empty() &&
                    (!oldest || candidate.used < oldest->used)) {
                    oldest = &candidate;
                }
            };
            for (auto& preview : previews) consider(preview);
            consider(roi);
            if (!oldest) break;
            oldest->image = {}; oldest->completed = false; oldest->gpuRevision = 0;
        }
    }

private:
    Entry exact;
    std::array<Entry,2> previews;
    Entry roi;
    size_t previewBudget;
    uint64_t clock = 0;
};

WaveletCacheDiagnostics waveletCacheDiagnostics(const sony2fuji_session* session);

}
