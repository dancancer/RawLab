#pragma once
#include "backends/ai/dualdn_cache.h"
#include "backends/ai/dualdn_runtime.h"

namespace sony2fuji::ai {
class NotReady : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
class Unsupported : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
enum class Phase { Loading = 1, Raw = 2, RGB = 3, Saving = 4 };
enum class Mode : uint8_t { Fast = 0, Quality = 1 };
using JobProgress = std::function<bool(Phase, size_t, size_t)>;

struct PrepareReport {
    bool rawCacheHit = false, rgbCacheHit = false;
    RuntimeReport raw, rgb;
    std::string route, routeReason;
    NoiseParameters noise;
};
struct PreparedDenoise {
    RAWBayerOverride bayer;
    Tensor scene;
    bool isSceneRGB() const { return !scene.values.empty(); }
};

// 与渲染 session 一样由一个工作线程持有。跨 session 只共享原子完成的磁盘缓存。
class AISession {
public:
    explicit AISession(std::function<std::string(Backend)> runtimeVersion = {})
        : runtimeVersion_(std::move(runtimeVersion)) {}
    ~AISession();
    AISession(const AISession&) = delete;
    AISession& operator=(const AISession&) = delete;
    bool enabled = false;
    std::string lastError, lastBackend;
    void configure(std::string modelDirectory, std::string cacheDirectory, Backend backend);
    void setMode(Mode mode);
    Mode mode() const noexcept { return mode_; }
    void setDevice(std::string deviceID);
    void beginOperation(const char* operation);
    const char* diagnosticsJSON() const;
    void recordFailure(int status, const std::string& error) noexcept { diagnostics_.failure(status,error); }
    std::string renderKey(const std::string& path, const RAWProcessOptions& options, const std::string& sourceIdentity = {});
    const PreparedDenoise& result(const std::string& path, const RAWProcessOptions& options, const RAWBayerSource* metadata, const std::string& sourceIdentity = {});
    PreparedDenoise takeResult(const std::string& path, const RAWProcessOptions& options, const RAWBayerSource* metadata, const std::string& sourceIdentity = {});
    void releaseResult() noexcept;
    size_t residentBytes() const noexcept;
    static size_t totalResidentBytes() noexcept;
    PrepareReport prepare(const std::string& path, const RAWProcessOptions& options, const JobProgress& progress);
    std::string hdrBayerKey(const std::string& path, bool legacySonyCrop, const std::string& sourceIdentity = {});
    void prepareHDRBayer(const std::string& path, const std::string& sourceIdentity,
                         const RAWBayerSource& source, bool legacySonyCrop, const JobProgress& progress);
    RAWBayerOverride loadHDRBayer(const std::string& key, const RAWBayerSource& metadata);
private:
    void syncResidentBytes() noexcept;
    PreparedDenoise loadPreparedResult(const std::string& path, const RAWProcessOptions& options,
                                       const RAWBayerSource* metadata, const std::string& sourceIdentity,
                                       std::string& resolvedKey);
    void ensurePackage();
    std::string runtimeVersion(bool refreshDevice = false);
    std::string packageStamp() const;
    std::string modelDirectory_, cacheDirectory_, stamp_, runtimeDigest_, runtimeIdentity_, loadedKey_;
    std::function<std::string(Backend)> runtimeVersion_;
    std::string deviceID_;
    std::optional<DirectMLAdapter> selectedDevice_;
    AIDiagnostics diagnostics_;
    mutable std::string diagnosticsJSON_;
    Backend backend_ = Backend::Auto;
    Mode mode_ = Mode::Fast;
    std::optional<ModelPackage> package_;
    PreparedDenoise loaded_;
    size_t trackedResidentBytes_ = 0;
};
} // namespace sony2fuji::ai
