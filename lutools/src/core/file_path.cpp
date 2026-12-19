#include "file_path.h"
#include "cpu_executor.h"
#include "preview_exposure.h"
#include "tiff_ifd.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <list>
#include <mutex>
#include <new>
#include <unordered_map>

#ifdef SONY2FUJI_ENABLE_DNGSDK
#include <dng_exceptions.h>
#include <dng_host.h>
#endif

namespace sony2fuji {
namespace {

#ifdef SONY2FUJI_ENABLE_DNGSDK
class BoundedDngHost final : public dng_host {
public:
    uint32 PerformAreaTaskThreads() override {
        return static_cast<uint32>(CpuExecutor::subBudget());
    }
};
#endif

constexpr size_t kMaxDngSdkMemoEntries = 256;

struct DngSdkMemoCache {
    std::mutex mutex;
    std::list<std::string> lru;
    std::unordered_map<std::string, std::list<std::string>::iterator> index;

    bool contains(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = index.find(key);
        if (it == index.end()) return false;
        lru.splice(lru.begin(), lru, it->second);
        return true;
    }

    void insert(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = index.find(key);
        if (it != index.end()) {
            lru.splice(lru.begin(), lru, it->second);
            return;
        }
        lru.push_front(key);
        index.emplace(lru.front(), lru.begin());
        while (lru.size() > kMaxDngSdkMemoEntries) {
            index.erase(lru.back());
            lru.pop_back();
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex);
        index.clear();
        lru.clear();
    }
};

DngSdkMemoCache& dngSdkMemoCache() {
    static DngSdkMemoCache cache;
    return cache;
}

struct AtomicRawOpenDiagnostics {
    std::atomic<uint64_t> totalOpens{0};
    std::atomic<uint64_t> librawOpenCalls{0};
    std::atomic<uint64_t> dngSdkOpenRetries{0};
    std::atomic<uint64_t> dngSdkMemoHits{0};
    std::atomic<uint64_t> dngSdkUnpackRetries{0};
};

AtomicRawOpenDiagnostics& atomicDiagnostics() {
    static AtomicRawOpenDiagnostics diag;
    return diag;
}

bool sniffDngVersionTag(const std::string& path) {
    if (path.empty()) return false;
    try {
        std::error_code ec;
        const auto fsPath = std::filesystem::u8path(path);
        const auto fileSize = std::filesystem::file_size(fsPath, ec);
        if (ec || fileSize < 8) return false;
        std::ifstream input(fsPath, std::ios::binary);
        if (!input) return false;
        tiff::Reader reader(input, static_cast<size_t>(std::min<uintmax_t>(
            fileSize, static_cast<uintmax_t>(std::numeric_limits<size_t>::max()))));
        uint64_t ifd0Offset = 0;
        if (!reader.header(ifd0Offset, true)) return false;
        tiff::Directory ifd0{};
        if (!reader.directory(ifd0Offset, ifd0)) return false;
        bool hasDngVersion = false;
        reader.entries(ifd0, [&](const tiff::Entry& entry) {
            if (entry.tag == 50706u && entry.type == 1u && entry.count64 == 4u) {
                hasDngVersion = true;
                return false;
            }
            return true;
        });
        return hasDngVersion;
    } catch (...) {
        return false;
    }
}

int openRawPathDirect(LibRaw& raw, const std::string& path) {
    atomicDiagnostics().librawOpenCalls.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
    return raw.open_file(std::filesystem::u8path(path).c_str());
#else
    return raw.open_file(path.c_str());
#endif
}

int applyOpenParameters(LibRaw& raw, RawDngHostPtr& dngHost, const RawOpenOptions& options, bool useSdk) {
    raw.imgdata.process_warnings &= ~LIBRAW_WARN_DNG_STAGE3_APPLIED;
#ifdef SONY2FUJI_ENABLE_DNGSDK
    if (useSdk) {
        raw.imgdata.rawparams.use_dngsdk = LIBRAW_DNG_ALL;
        raw.imgdata.rawparams.options |= kDngSdkRawOptions;
        try {
            raw.set_dng_host(ensureRawDngHost(dngHost));
        } catch (const std::bad_alloc&) {
            return LIBRAW_UNSUFFICIENT_MEMORY;
        } catch (const dng_exception& ex) {
            return ex.ErrorCode() == dng_error_memory
                ? LIBRAW_UNSUFFICIENT_MEMORY
                : LIBRAW_UNSPECIFIED_ERROR;
        }
    } else {
        // recycle() does not clear rawparams; clear SDK flags so non-SDK files stay on LibRaw's native path.
        raw.imgdata.rawparams.options &= ~kDngSdkRawOptions;
        raw.imgdata.rawparams.use_dngsdk = LIBRAW_DNG_DEFAULT;
        raw.set_dng_host(nullptr);
    }
#else
    (void)dngHost;
    (void)useSdk;
#endif
    if (options.useCameraMatrix) {
        raw.imgdata.params.use_camera_matrix = 3;
    }
    if (options.setWhiteBalanceFlags) {
        raw.imgdata.params.use_camera_wb = options.cameraWB ? 1 : 0;
        raw.imgdata.params.use_auto_wb = options.autoWB ? 1 : 0;
    }
    return LIBRAW_SUCCESS;
}

} // namespace

void RawDngHostDeleter::operator()(void* host) const noexcept {
#ifdef SONY2FUJI_ENABLE_DNGSDK
    delete static_cast<dng_host*>(host);
#else
    (void)host;
#endif
}

bool isDngSdkEnabled() noexcept {
#ifdef SONY2FUJI_ENABLE_DNGSDK
    return true;
#else
    return false;
#endif
}

void* ensureRawDngHost(RawDngHostPtr& host) {
#ifdef SONY2FUJI_ENABLE_DNGSDK
    try {
        if (!host) {
            host.reset(new BoundedDngHost());
        }
        return host.get();
    } catch (const dng_exception& ex) {
        if (ex.ErrorCode() == dng_error_memory) {
            throw std::bad_alloc();
        }
        throw;
    }
#else
    (void)host;
    return nullptr;
#endif
}

bool isJxlDngPlaceholder(LibRaw& raw) noexcept {
    const char* decoder = raw.unpack_function_name();
    return decoder != nullptr && std::strcmp(decoder, "jxl_dng_load_raw_placeholder()") == 0;
}

bool isRetryableDngUnpackError(int librawCode) noexcept {
    return librawCode != LIBRAW_SUCCESS &&
        librawCode != LIBRAW_CANCELLED_BY_CALLBACK &&
        librawCode != LIBRAW_IO_ERROR &&
        librawCode != LIBRAW_UNSUFFICIENT_MEMORY &&
        librawCode != LIBRAW_MEMPOOL_OVERFLOW;
}

bool fileRememberedNeedsDngSdk(const std::string& path) {
    if (!isDngSdkEnabled() || path.empty()) return false;
    std::string key;
    if (!buildFileIdentityKey(path.c_str(), key)) return false;
    return dngSdkMemoCache().contains(key);
}

void rememberFileNeedsDngSdk(const std::string& path) {
    if (!isDngSdkEnabled() || path.empty()) return;
    std::string key;
    if (!buildFileIdentityKey(path.c_str(), key)) return;
    dngSdkMemoCache().insert(key);
}

void clearDngSdkMemoForTesting() {
    dngSdkMemoCache().clear();
}

RawOpenDiagnostics rawOpenDiagnostics() noexcept {
    const auto& diag = atomicDiagnostics();
    return RawOpenDiagnostics{
        diag.totalOpens.load(std::memory_order_relaxed),
        diag.librawOpenCalls.load(std::memory_order_relaxed),
        diag.dngSdkOpenRetries.load(std::memory_order_relaxed),
        diag.dngSdkMemoHits.load(std::memory_order_relaxed),
        diag.dngSdkUnpackRetries.load(std::memory_order_relaxed),
    };
}

void recordDngSdkUnpackRetry() noexcept {
    atomicDiagnostics().dngSdkUnpackRetries.fetch_add(1, std::memory_order_relaxed);
}

int openRawFile(
    LibRaw& raw,
    const std::string& path,
    RawDngHostPtr& dngHost,
    const RawOpenOptions& options,
    RawOpenResult* outResult) {
    atomicDiagnostics().totalOpens.fetch_add(1, std::memory_order_relaxed);

    RawOpenResult result{};
    const bool sdkAvailable = isDngSdkEnabled();
    const bool memoHit = sdkAvailable && !options.forceDngSdk && options.useSdkMemo &&
        fileRememberedNeedsDngSdk(path);
    const bool startWithSdk = sdkAvailable && (options.forceDngSdk || memoHit);

    if (memoHit) {
        atomicDiagnostics().dngSdkMemoHits.fetch_add(1, std::memory_order_relaxed);
    }

    const int paramCode = applyOpenParameters(raw, dngHost, options, startWithSdk);
    if (paramCode != LIBRAW_SUCCESS) {
        result.code = paramCode;
        result.usedDngSdk = startWithSdk;
        result.usedMemoizedSdk = memoHit;
        if (outResult) *outResult = result;
        return result.code;
    }

    int code = openRawPathDirect(raw, path);
    result.code = code;
    result.usedDngSdk = startWithSdk;
    result.usedMemoizedSdk = memoHit;

    if (sdkAvailable && !startWithSdk &&
        code == LIBRAW_FILE_UNSUPPORTED &&
        (raw.imgdata.idata.dng_version != 0 || sniffDngVersionTag(path))) {
        atomicDiagnostics().dngSdkOpenRetries.fetch_add(1, std::memory_order_relaxed);
        raw.recycle();
        if (options.beforeRetry) {
            options.beforeRetry(raw);
        }
        const int retryParamCode = applyOpenParameters(raw, dngHost, options, /*useSdk=*/true);
        if (retryParamCode != LIBRAW_SUCCESS) {
            result.code = retryParamCode;
            result.usedDngSdk = true;
            if (outResult) *outResult = result;
            return result.code;
        }
        code = openRawPathDirect(raw, path);
        result.code = code;
        result.usedDngSdk = true;
        if (code == LIBRAW_SUCCESS && options.useSdkMemo) {
            rememberFileNeedsDngSdk(path);
        }
    }

    if (outResult) *outResult = result;
    return code;
}

} // namespace sony2fuji
