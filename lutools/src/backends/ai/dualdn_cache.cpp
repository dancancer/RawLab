#include "backends/ai/dualdn_cache.h"
#include "sony2fuji/pixel_limits.h"
#include "sony2fuji/processing_version.h"
#include "backends/ai/cache_reader.h"
#include "backends/ai/model_package.h"
#include "backends/ai/noise_profile.h"
#include "backends/ai/scene_rgb_adapter.h"
#include "base/atomic_output_transaction.h"
#include "base/sha256.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include "backends/ai/windows_file_changes.h"
#else
#include <sys/stat.h>
#include <time.h>
#endif

namespace sony2fuji::ai {
namespace {
using Json = nlohmann::json;
bool validKey(const std::string& key) {
    return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
}
const char* suffix(CacheKind kind) {
    if (kind == CacheKind::Raw) return ".rawcache";
    if (kind == CacheKind::RGB) return ".rgbcache";
    if (kind == CacheKind::SceneRGB) return ".scenecache";
    throw std::invalid_argument("invalid AI cache kind");
}
size_t countFor(CacheKind kind, int width, int height) {
    suffix(kind);
    if (width <= 0 || height <= 0 || uint64_t(width) * height > kMaxSourcePixels)
        throw std::invalid_argument("invalid AI cache dimensions");
    return size_t(width) * height * (kind == CacheKind::Raw ? 1 : 3);
}
std::string digestJson(const Json& value) {
    const auto text = value.dump();
    return sha256Bytes(text.data(), text.size());
}
struct SourceMetadata {
    Json identity;
    Json changed;
    Json sequence;
    bool cacheable = true;
    std::string stamp() const { return digestJson({identity, changed, sequence}); }
};
std::atomic<bool> metadataFallbackForced{false};
#ifdef __linux__
// Linux 内核给 inode 记 ctime 用的是粗粒度时钟（一个节拍，HZ=1000 时为 1 ms），同一节拍内的同尺寸覆写
// 不改变任何元数据，戳记相同就不能说明内容相同。交出戳记前先等时钟走过 ctime，之后的写入必然得到更晚的 ctime。
// 网络文件系统的时间戳可能领先本机时钟，所以最多等 20 ms，超时按原来的方式继续。
void waitUntilClockPasses(const timespec& changed) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    for (timespec now{}; clock_gettime(CLOCK_REALTIME_COARSE, &now) == 0 &&
         std::make_pair(now.tv_sec, now.tv_nsec) <= std::make_pair(changed.tv_sec, changed.tv_nsec) &&
         std::chrono::steady_clock::now() < deadline;)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
#endif
SourceMetadata sourceMetadata(const std::filesystem::path& path, bool model = false) {
    const bool forced = model && metadataFallbackForced.load(std::memory_order_relaxed);
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot identify AI source file");
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    const bool valid = GetFileInformationByHandle(file, &info) != 0 &&
        GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) != 0;
    const auto generation = valid && !forced ? fileChangeGeneration(path, model) : std::nullopt;
    CloseHandle(file);
    if (!valid) throw std::runtime_error("Cannot identify AI source file");
    return {{{"file", path.u8string()}, {"volume", info.dwVolumeSerialNumber},
        {"index", {info.nFileIndexHigh, info.nFileIndexLow}},
        {"created", basic.CreationTime.QuadPart}, {"modified", basic.LastWriteTime.QuadPart},
        {"bytes", (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow}},
        basic.ChangeTime.QuadPart, generation ? Json(*generation) : Json(), generation.has_value()};
#else
    struct stat info{};
    if (::stat(path.c_str(), &info)) throw std::runtime_error("Cannot identify AI source file");
#ifdef __APPLE__
    const auto modified = info.st_mtimespec, changed = info.st_ctimespec;
#else
    const auto modified = info.st_mtim, changed = info.st_ctim;
#ifdef __linux__
    waitUntilClockPasses(changed);
#endif
#endif
    return {{{"file", path.u8string()}, {"device", info.st_dev}, {"index", info.st_ino},
        {"modified", {modified.tv_sec, modified.tv_nsec}}, {"bytes", info.st_size}},
        {changed.tv_sec, changed.tv_nsec}, Json(), !forced};
#endif
}
}

namespace {
struct MetadataFallbackEntry { std::string stamp, key; uint64_t used; };
std::mutex metadataFallbackMutex;
std::map<std::string, MetadataFallbackEntry> metadataFallback;
uint64_t metadataFallbackAccess = 0;
}

void forceMetadataFallbackForTests(bool enabled) {
    metadataFallbackForced.store(enabled, std::memory_order_relaxed);
}

std::string sourceMetadataKey(const std::string& path) {
    const auto file = std::filesystem::canonical(std::filesystem::u8path(path));
    const auto metadata = sourceMetadata(file, true);
    if (metadata.cacheable) return metadata.stamp();
    const auto canonicalPath = file.u8string();
    std::lock_guard<std::mutex> lock(metadataFallbackMutex);
    const auto before = sourceMetadata(file, true);
    const auto stamp = before.stamp();
    const auto found = metadataFallback.find(canonicalPath);
    if (found != metadataFallback.end() && found->second.stamp == stamp) {
        found->second.used = ++metadataFallbackAccess;
        return found->second.key;
    }
    const auto key = digestJson({stamp, sha256File(canonicalPath)});
    const auto after = sourceMetadata(file, true);
    if (after.identity == before.identity && after.changed == before.changed) {
        if (found == metadataFallback.end() && metadataFallback.size() >= 128) {
            const auto oldest = std::min_element(metadataFallback.begin(), metadataFallback.end(),
                [](const auto& left, const auto& right) { return left.second.used < right.second.used; });
            metadataFallback.erase(oldest);
        }
        metadataFallback[canonicalPath] = {stamp, key, ++metadataFallbackAccess};
    }
    return key;
}

std::string sourceIdentityKey(const std::string& path, void (*checkpoint)()) {
    struct Entry { std::string stamp, key; uint64_t used; };
    static std::mutex mutex;
    static std::map<std::string, Entry> cache;
    static uint64_t access = 0;
    const auto file = std::filesystem::canonical(std::filesystem::u8path(path));
    std::lock_guard<std::mutex> lock(mutex);
    const auto metadata = sourceMetadata(file);
    const auto stamp = metadata.stamp();
    const auto found = cache.find(file.u8string());
    if (metadata.cacheable && found != cache.end() && found->second.stamp == stamp) {
        found->second.used = ++access;
        return found->second.key;
    }
    const auto canonicalPath = file.u8string();
    const auto content = checkpoint ? hash::sha256File(canonicalPath, checkpoint) : sha256File(canonicalPath);
    const auto after = sourceMetadata(file);
    if (after.identity != metadata.identity || after.changed != metadata.changed ||
        (metadata.cacheable && (after.sequence != metadata.sequence || !after.cacheable)))
        throw std::runtime_error("AI source changed while computing its identity");
    const auto key = digestJson({metadata.identity, content});
    if (found == cache.end() && cache.size() >= 128) {
        const auto oldest = std::min_element(cache.begin(), cache.end(),
            [](const auto& left, const auto& right) { return left.second.used < right.second.used; });
        cache.erase(oldest);
    }
    cache[file.u8string()] = {stamp, key, ++access};
    return key;
}

std::string rawCacheKeyFromIdentity(const std::string& sourceIdentity, const std::string& modelDigest, int backend,
                                    bool legacySonyCrop, const std::string& engineTag) {
    if (!validKey(modelDigest) || !validKey(sourceIdentity)) throw std::invalid_argument("invalid AI cache digest");
    Json key = {{"source", sourceIdentity},
        {"model", modelDigest}, {"backend", backend}, {"protocol", "rawlab-dualdn-v1"},
        {"decoder", "rawlab-bayer-v3"}, {"noise", noiseProtocol}};
    if (legacySonyCrop) key["legacySonyCrop"] = true;
    if (!engineTag.empty()) {
        key["protocol"] = "rawlab-ai-denoise-v2";
        key["engine"] = engineTag;
    }
    return digestJson(key);
}

std::string rawCacheKey(const std::string& path, const std::string& modelDigest, int backend, bool legacySonyCrop, const std::string& engineTag) {
    return rawCacheKeyFromIdentity(sourceIdentityKey(path), modelDigest, backend, legacySonyCrop, engineTag);
}

std::string rgbCacheKey(const std::string& rawKey, const RAWProcessOptions& options) {
    if (!validKey(rawKey) || options.useAutoWhiteBalance)
        throw std::invalid_argument("invalid AI cache identity or unsupported auto white balance");
    Json key = {{"raw", rawKey}, {"bridge", 2}, {"demosaic", static_cast<int>(options.bayerDemosaic)}};
    if (options.xTransDemosaic != XTransDemosaicMethod::Markesteijn) {
        key["xtrans_demosaic"] = static_cast<int>(options.xTransDemosaic);
    }
    if (options.useTemperatureWhiteBalance) {
        if (!std::isfinite(options.temperature) || !std::isfinite(options.tint)) throw std::invalid_argument("invalid AI white balance");
        key["wb"] = {"temperature", options.temperature, options.tint};
    } else if (options.useCustomWhiteBalance) {
        key["wb"] = Json::array({"custom"});
        for (float value : options.customWhiteBalance) {
            if (!std::isfinite(value) || value < 0) throw std::invalid_argument("invalid AI white balance");
            key["wb"].push_back(value);
        }
    } else key["wb"] = options.useCameraWhiteBalance ? "camera" : "daylight";
    return digestJson(key);
}

std::string sceneRGBCacheKey(const std::string& rawKey, const RAWProcessOptions& options) {
    Json key = {{"source_wb", rgbCacheKey(rawKey,options)}, {"adapter", sceneRGBProtocol}};
    const auto& lens = options.lensCorrection;
    if (lens.active()) key["lens"] = {lens.distortion,lens.tca,lens.autoCrop,lens.vignetting,lens.profileID,
        options.lensDatabase ? options.lensDatabase->cacheIdentity() : "missing"};
    // 场景 RGB 已含文件自带的亮度校正；不用它的版本保持原来的键，旧缓存继续有效。
    if (usesDngGainMap(int64_t(options.processingVersion))) key["dng_gain_map"] = 1;
    return digestJson(key);
}

namespace {
struct CacheMeta {
    int width = 0;
    int height = 0;
    size_t count = 0;
    std::string expectedDigest;
    std::string savedProducer;
};

constexpr size_t kCacheStreamChunkFloats = 65536;

bool readAndValidateHeader(CacheReader& input, const std::string& key, CacheKind kind,
                           int width, int height, bool readDimensions,
                           const std::string& dependency, CacheMeta& meta) {
    if (!input) return false;
    uint32_t length = 0;
    input.read(reinterpret_cast<char*>(&length), sizeof(length));
    if (!input || length == 0 || length > 4096) return false;
    std::string text(length, '\0');
    input.read(text.data(), length);
    if (!input) return false;
    auto header = Json::parse(text);
    if (kind == CacheKind::SceneRGB || header.contains("header_sha256")) {
        const auto expected = header.at("header_sha256").get<std::string>();
        header.erase("header_sha256");
        if (digestJson(header) != expected) return false;
    }
    if (readDimensions) {
        width = header.at("width").get<int>();
        height = header.at("height").get<int>();
    }
    const size_t count = countFor(kind, width, height);
    if (input.size() != 4 + uint64_t(length) + count * 4) return false;
    if (header.at("format") != "rawlab-dualdn-cache-v1" || header.at("key") != key ||
        header.at("width") != width || header.at("height") != height ||
        header.at("channels") != (kind == CacheKind::Raw ? 1 : 3) ||
        header.value("dependency", std::string()) != dependency) return false;
    const auto savedProducer = header.value("producer", std::string());
    if (savedProducer.size() > 128) return false;
    meta.width = width;
    meta.height = height;
    meta.count = count;
    meta.expectedDigest = header.at("sha256").get<std::string>();
    meta.savedProducer = savedProducer;
    return true;
}

void touchCacheEntry(const std::filesystem::path& file) noexcept {
    std::error_code ignored;
    std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ignored);
}
}

DenoiseCache::DenoiseCache(std::string directory) : directory_(std::move(directory)) {
    const uint16_t endian = 1;
    if (*reinterpret_cast<const uint8_t*>(&endian) != 1 || sizeof(float) != 4)
        throw std::runtime_error("AI cache requires little-endian float32");
    if (directory_.empty()) throw std::invalid_argument("AI cache directory is empty");
}

std::optional<Tensor> DenoiseCache::load(const std::string& key, CacheKind kind, int width, int height,
                                       const std::string& dependency, std::string* producer,
                                       std::string* payloadDigest) const {
    if (producer) producer->clear();
    if (payloadDigest) payloadDigest->clear();
    if (!validKey(key) || (!dependency.empty() && !validKey(dependency))) throw std::invalid_argument("invalid AI cache key");
    const bool readDimensions = kind == CacheKind::SceneRGB && width == 0 && height == 0;
    if (!readDimensions) countFor(kind, width, height);
    const auto file = std::filesystem::u8path(directory_) / (key + suffix(kind));
    try {
        CacheReader input(file);
        CacheMeta meta;
        if (!readAndValidateHeader(input, key, kind, width, height, readDimensions, dependency, meta)) return {};
        Tensor result{meta.width, meta.height, kind == CacheKind::Raw ? 1 : 3, std::vector<float>(meta.count)};
        input.read(reinterpret_cast<char*>(result.values.data()), meta.count * sizeof(float));
        const auto digest = sha256Bytes(result.values.data(), meta.count * 4);
        if (!input || digest != meta.expectedDigest) return {};
        validateTensor(result);
        touchCacheEntry(file);
        if (producer) *producer = meta.savedProducer;
        if (payloadDigest) *payloadDigest = digest;
        return result;
    } catch (const std::bad_alloc&) { throw; }
    catch (const std::exception&) { return {}; }
}

bool DenoiseCache::verify(const std::string& key, CacheKind kind, int width, int height,
                          const std::string& dependency, std::string* producer,
                          std::string* payloadDigest) const {
    if (producer) producer->clear();
    if (payloadDigest) payloadDigest->clear();
    if (!validKey(key) || (!dependency.empty() && !validKey(dependency))) throw std::invalid_argument("invalid AI cache key");
    const bool readDimensions = kind == CacheKind::SceneRGB && width == 0 && height == 0;
    if (!readDimensions) countFor(kind, width, height);
    const auto file = std::filesystem::u8path(directory_) / (key + suffix(kind));
    try {
        CacheReader input(file);
        CacheMeta meta;
        if (!readAndValidateHeader(input, key, kind, width, height, readDimensions, dependency, meta)) return false;
        std::vector<float> chunk(std::min(meta.count, kCacheStreamChunkFloats));
        hash::Sha256 hasher;
        size_t offset = 0;
        while (offset < meta.count) {
            const size_t n = std::min(chunk.size(), meta.count - offset);
            input.read(reinterpret_cast<char*>(chunk.data()), n * sizeof(float));
            if (!input) return false;
            hasher.update(chunk.data(), n * sizeof(float));
            for (size_t i = 0; i < n; ++i) {
                if (!std::isfinite(chunk[i])) return false;
            }
            offset += n;
        }
        const auto digest = hasher.finish();
        if (digest != meta.expectedDigest) return false;
        touchCacheEntry(file);
        if (producer) *producer = meta.savedProducer;
        if (payloadDigest) *payloadDigest = digest;
        return true;
    } catch (const std::bad_alloc&) { throw; }
    catch (const std::exception&) { return false; }
}

std::optional<std::vector<RGB>> DenoiseCache::loadRGBCorrection(const std::string& key, int width, int height,
                                                                const std::string& dependency,
                                                                std::string* producer,
                                                                std::string* payloadDigest) const {
    if (producer) producer->clear();
    if (payloadDigest) payloadDigest->clear();
    if (!validKey(key) || (!dependency.empty() && !validKey(dependency))) throw std::invalid_argument("invalid AI cache key");
    countFor(CacheKind::RGB, width, height);
    const auto file = std::filesystem::u8path(directory_) / (key + suffix(CacheKind::RGB));
    try {
        CacheReader input(file);
        CacheMeta meta;
        if (!readAndValidateHeader(input, key, CacheKind::RGB, width, height, false, dependency, meta)) return {};
        const size_t pixels = size_t(meta.width) * meta.height;
        std::vector<RGB> result(pixels);
        std::vector<float> chunk(std::min(pixels, kCacheStreamChunkFloats));
        hash::Sha256 hasher;
        for (int plane = 0; plane < 3; ++plane) {
            size_t offset = 0;
            while (offset < pixels) {
                const size_t n = std::min(chunk.size(), pixels - offset);
                input.read(reinterpret_cast<char*>(chunk.data()), n * sizeof(float));
                if (!input) return {};
                hasher.update(chunk.data(), n * sizeof(float));
                for (size_t i = 0; i < n; ++i) {
                    const float value = chunk[i];
                    if (!std::isfinite(value)) return {};
                    if (plane == 0) result[offset + i].r = value;
                    else if (plane == 1) result[offset + i].g = value;
                    else result[offset + i].b = value;
                }
                offset += n;
            }
        }
        const auto digest = hasher.finish();
        if (digest != meta.expectedDigest) return {};
        touchCacheEntry(file);
        if (producer) *producer = meta.savedProducer;
        if (payloadDigest) *payloadDigest = digest;
        return result;
    } catch (const std::bad_alloc&) { throw; }
    catch (const std::exception&) { return {}; }
}

void DenoiseCache::store(const std::string& key, CacheKind kind, int width, int height, const float* values, size_t count,
                         const std::string& dependency, const std::string& producer,
                         const std::function<void()>& beforePublish,
                         std::string* payloadDigest) const {
    if (payloadDigest) payloadDigest->clear();
    if (!validKey(key) || (!dependency.empty() && !validKey(dependency)) || !values || count != countFor(kind, width, height) ||
        producer.size() > 128 || !std::all_of(values, values + count, [](float x) { return std::isfinite(x); }))
        throw std::invalid_argument("invalid AI cache payload");
    const auto root = std::filesystem::u8path(directory_);
    const auto target = root / (key + suffix(kind));
    const auto digest = sha256Bytes(values, count * 4);
    Json header = {{"format", "rawlab-dualdn-cache-v1"}, {"key", key}, {"width", width}, {"height", height},
        {"channels", kind == CacheKind::Raw ? 1 : 3}, {"sha256", digest},
        {"dependency", dependency}, {"producer", producer}};
    header["header_sha256"] = digestJson(header);
    const auto text = header.dump();
    const uint32_t length = static_cast<uint32_t>(text.size());

    AtomicOutputOptions options;
    options.includeDestinationFilename = true;
    options.stagingPrefix = ".part";
    options.stagingExtension = ".tmp";
    options.modePolicy = OutputModePolicy::Standard0644;
    options.rejectSymlinkTarget = true;
    options.createParentDirs = true;
    options.syncFile = true;
    options.winRetryOnTransient = true;

    AtomicOutputTransaction tx(target, options);
    std::string errMsg;
    if (tx.begin(&errMsg) != AtomicOutputStatus::Ok) {
        throw std::runtime_error(errMsg.empty() ? "Cannot create AI cache staging file" : errMsg);
    }
    if (tx.writeAll(&length, sizeof(length), false, &errMsg) != AtomicOutputStatus::Ok ||
        tx.writeAll(text.data(), text.size(), false, &errMsg) != AtomicOutputStatus::Ok ||
        tx.writeAll(values, count * 4, false, &errMsg) != AtomicOutputStatus::Ok) {
        throw std::runtime_error(errMsg.empty() ? "Cannot write AI cache" : errMsg);
    }
    const auto commitStatus = tx.commit([&]() {
        if (beforePublish) beforePublish();
        return true;
    }, &errMsg);
    if (commitStatus != AtomicOutputStatus::Ok) {
        throw std::runtime_error(errMsg.empty() ? "Cannot replace AI cache" : errMsg);
    }
    if (payloadDigest) *payloadDigest = digest;
}

void DenoiseCache::prune(uint64_t byteLimit, const std::set<std::string>& protectedKeys) const {
    struct Entry { std::filesystem::path path; uint64_t bytes; std::filesystem::file_time_type used; };
    std::vector<Entry> candidates;
    uint64_t bytes = 0;
    std::error_code error;
    const auto root = std::filesystem::u8path(directory_);
    if (!std::filesystem::is_directory(root, error)) return;
    for (const auto& entry : std::filesystem::directory_iterator(root, std::filesystem::directory_options::skip_permission_denied)) {
        const auto name = entry.path().filename().u8string();
        if (name.size() < 73 || !validKey(name.substr(0,64)) ||
            (name.substr(64) != ".rawcache" && name.substr(64) != ".rgbcache" && name.substr(64) != ".scenecache") ||
            entry.is_symlink() || !entry.is_regular_file()) continue;
        const auto size = entry.file_size(); bytes += size;
        if (!protectedKeys.count(name.substr(0,64))) candidates.push_back({entry.path(), size, entry.last_write_time()});
    }
    std::sort(candidates.begin(), candidates.end(), [](const Entry& a, const Entry& b) { return a.used < b.used; });
    for (const auto& entry : candidates) {
        if (bytes <= byteLimit) break;
        if (std::filesystem::remove(entry.path, error)) bytes -= entry.bytes;
    }
}
}
