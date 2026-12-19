#pragma once
#include <cstdint>
#include <functional>
#include <libraw/libraw.h>
#include <memory>
#include <string>

namespace sony2fuji {

// Canonical DNG SDK rawparams.options bitmask shared across every LibRaw open/unpack path.
inline constexpr unsigned kDngSdkRawOptions =
    LIBRAW_RAWOPTIONS_DNG_STAGE2 |
    LIBRAW_RAWOPTIONS_DNG_STAGE23_IFPRESENT_JPGJXL |
    LIBRAW_RAWOPTIONS_DNG_ALLOWSIZECHANGE;

struct RawDngHostDeleter {
    void operator()(void* host) const noexcept;
};
using RawDngHostPtr = std::unique_ptr<void, RawDngHostDeleter>;

// Returns true when sony2fuji_core was built with Adobe DNG SDK support.
bool isDngSdkEnabled() noexcept;

// Allocates a bounded Adobe DNG SDK host into `host` if empty and DNG SDK is enabled.
// Returns nullptr when DNG SDK support is disabled.
void* ensureRawDngHost(RawDngHostPtr& host);

// Returns true when `raw` identified a DNG whose decoder is LibRaw's JXL placeholder.
bool isJxlDngPlaceholder(LibRaw& raw) noexcept;

// Returns true when a failed native LibRaw unpack() error code is eligible for DNG SDK retry
// (excludes cancellation, I/O errors, and out-of-memory failures).
bool isRetryableDngUnpackError(int librawCode) noexcept;

struct RawOpenOptions {
    bool useCameraMatrix = false;       // if true, sets imgdata.params.use_camera_matrix = 3
    bool setWhiteBalanceFlags = false;  // if true, sets imgdata.params.use_camera_wb / use_auto_wb
    bool cameraWB = false;
    bool autoWB = false;
    bool forceDngSdk = false;           // open directly with LIBRAW_DNG_ALL + kDngSdkRawOptions + host
    bool useSdkMemo = true;             // consult/update bounded thread-safe per-file "needs SDK" cache
    // Optional callback invoked after raw.recycle() and before a retry open_file() call
    // (e.g. to reset MakerNote/EXIF capture buffers and re-attach LibRaw callbacks).
    std::function<void(LibRaw&)> beforeRetry;
};

struct RawOpenResult {
    int code = LIBRAW_SUCCESS;
    bool usedDngSdk = false;
    bool usedMemoizedSdk = false;
};

// Public paths use UTF-8 on every platform, including the Windows C ABI.
// Opens `path` through LibRaw, consulting the per-file "needs DNG SDK" memo and retrying
// LIBRAW_FILE_UNSUPPORTED DNGs with LIBRAW_DNG_ALL + bounded DNG host.
// `dngHost` MUST outlive `raw` (or remain alive until raw.recycle() + raw.set_dng_host(nullptr)).
int openRawFile(
    LibRaw& raw,
    const std::string& path,
    RawDngHostPtr& dngHost,
    const RawOpenOptions& options = {},
    RawOpenResult* outResult = nullptr);

// Bounded thread-safe per-file memoization (keyed by file identity: path + mtime + size + inode/volume).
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

// RAII owner for one-shot LibRaw metadata/thumbnail/focus/probe scopes.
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

} // namespace sony2fuji
