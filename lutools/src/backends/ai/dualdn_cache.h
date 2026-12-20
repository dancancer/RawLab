#pragma once
#include "backends/ai/dualdn_geometry.h"
#include "sony2fuji/raw_processor.h"
#include <functional>
#include <optional>
#include <set>

namespace sony2fuji::ai {
enum class CacheKind { Raw, RGB, SceneRGB };
std::string sourceMetadataKey(const std::string& path);
void forceMetadataFallbackForTests(bool enabled);
std::string rawCacheKeyFromIdentity(const std::string& sourceIdentity, const std::string& modelDigest, int backend,
                                    bool legacySonyCrop = false, const std::string& engineTag = {});
std::string sourceIdentityKey(const std::string& path, void (*checkpoint)() = nullptr);
std::string rawCacheKey(const std::string& path, const std::string& modelDigest, int backend, bool legacySonyCrop = false, const std::string& engineTag = "");
std::string rgbCacheKey(const std::string& rawKey, const RAWProcessOptions& options);
std::string sceneRGBCacheKey(const std::string& rawKey, const RAWProcessOptions& options);

class DenoiseCache {
public:
    explicit DenoiseCache(std::string directory);
    std::optional<Tensor> load(const std::string& key, CacheKind kind, int width, int height,
                               const std::string& dependency = {}, std::string* producer = nullptr,
                               std::string* payloadDigest = nullptr) const;
    bool verify(const std::string& key, CacheKind kind, int width, int height,
                const std::string& dependency = {}, std::string* producer = nullptr,
                std::string* payloadDigest = nullptr) const;
    std::optional<std::vector<RGB>> loadRGBCorrection(const std::string& key, int width, int height,
                                                      const std::string& dependency = {},
                                                      std::string* producer = nullptr,
                                                      std::string* payloadDigest = nullptr) const;
    void store(const std::string& key, CacheKind kind, int width, int height, const float* values, size_t count,
               const std::string& dependency = {}, const std::string& producer = {},
               const std::function<void()>& beforePublish = {},
               std::string* payloadDigest = nullptr) const;
    void prune(uint64_t byteLimit, const std::set<std::string>& protectedKeys) const;
private:
    std::string directory_;
};
}
