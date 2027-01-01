#pragma once
#include <cstdint>
#include <functional>
#include <libraw/libraw.h>
#include <memory>
#include <string>

namespace sony2fuji {

inline constexpr unsigned kDngSdkRawOptions =
    LIBRAW_RAWOPTIONS_DNG_STAGE2 |
    LIBRAW_RAWOPTIONS_DNG_STAGE23_IFPRESENT_JPGJXL |
    LIBRAW_RAWOPTIONS_DNG_ALLOWSIZECHANGE;

// 解码器报告的局部坏点在上限内时允许继续打开并留说明，超过上限仍拒绝，挡住不兼容格式解成的满屏噪点。
inline constexpr int kMaxToleratedRawErrorCount = 64;

inline bool exceedsToleratedRawErrorCount(int errorCount) noexcept {
    return errorCount < 0 || errorCount > kMaxToleratedRawErrorCount;
}

struct RawDngHostDeleter {
    void operator()(void* host) const noexcept;
};
using RawDngHostPtr = std::unique_ptr<void, RawDngHostDeleter>;

bool isDngSdkEnabled() noexcept;

void* ensureRawDngHost(RawDngHostPtr& host);

bool isJxlDngPlaceholder(LibRaw& raw) noexcept;

bool isRetryableDngUnpackError(int librawCode) noexcept;

struct RawOpenOptions {
    bool useCameraMatrix = false;
    bool setWhiteBalanceFlags = false;
    bool cameraWB = false;
    bool autoWB = false;
    bool forceDngSdk = false;
    bool useSdkMemo = true;
    std::function<void(LibRaw&)> beforeRetry;
};

struct RawOpenResult {
    int code = LIBRAW_SUCCESS;
    bool usedDngSdk = false;
    bool usedMemoizedSdk = false;
};

// `dngHost` MUST outlive `raw` (or remain alive until raw.recycle() + raw.set_dng_host(nullptr)).
int openRawFile(
    LibRaw& raw,
    const std::string& path,
    RawDngHostPtr& dngHost,
    const RawOpenOptions& options = {},
    RawOpenResult* outResult = nullptr);

bool fileRememberedNeedsDngSdk(const std::string& path);
void rememberFileNeedsDngSdk(const std::string& path);
void clearDngSdkMemoForTesting();

struct RawOpenDiagnostics {
    uint64_t totalOpens = 0;
    uint64_t librawOpenCalls = 0;
    uint64_t dngSdkOpenRetries = 0;
    uint64_t dngSdkMemoHits = 0;
    uint64_t dngSdkUnpackRetries = 0;
};
RawOpenDiagnostics rawOpenDiagnostics() noexcept;
void recordDngSdkUnpackRetry() noexcept;

// Declares `dngHost` BEFORE `raw` and explicitly recycles & detaches `raw` before `dngHost` dies
// because LibRaw's SDK image cleanup uses the attached dng_host.
struct ScopedRaw {
    RawDngHostPtr dngHost;
    std::unique_ptr<LibRaw> raw;

    ScopedRaw() : raw(std::make_unique<LibRaw>()) {}
    ~ScopedRaw() {
        if (raw) {
            raw->recycle();
            raw->set_dng_host(nullptr);
            raw.reset();
        }
    }
    ScopedRaw(const ScopedRaw&) = delete;
    ScopedRaw& operator=(const ScopedRaw&) = delete;
};

}
