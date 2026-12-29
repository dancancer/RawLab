#include "backends/ai/cache_reader.h"
#include "backends/ai/dualdn_cache.h"
#include "backends/ai/model_package.h"
#include "base/sha256.h"
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <future>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/xattr.h>
#endif

using namespace sony2fuji;
using namespace sony2fuji::ai;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

int main(int argc, char** argv) {
    try {
        require(argc == 2, "requires temporary directory path");
        const auto root = std::filesystem::u8path(argv[1]);
        std::filesystem::remove_all(root);
        require(std::filesystem::create_directories(root), "cannot create temporary directory");
        const auto raw = root / "source.raw";
        { std::ofstream(raw) << "immutable RAW fixture"; }
        const auto key = rawCacheKey(raw.string(), std::string(64, 'a'), 0);
        require(rawCacheKey(raw.string(), std::string(64, 'a'), 0, true) != key,
                "different Sony crop references shared the same AI cache key");
        const auto legacyIdentity = std::string("{\"backend\":0,\"decoder\":\"rawlab-bayer-v2\",\"model\":\"")+
            std::string(64,'a')+"\",\"noise\":\"rawlab-bayer-noise-v2:haar-mad-v1:sony-ilce-7cm2-20261022-bce08d93bc36\","+
            "\"protocol\":\"rawlab-dualdn-v1\",\"source\":\""+sourceIdentityKey(raw.string())+"\"}";
        const auto legacyKey = sha256Bytes(legacyIdentity.data(),legacyIdentity.size());
        DenoiseCache legacyCache((root/"legacy-cache").string());
        const std::vector<float> oldRaw{.18f}, oldRGB{.01f,.02f,.03f};
        const auto oldPayload = sha256Bytes(oldRaw.data(),oldRaw.size()*sizeof(float));
        RAWProcessOptions legacyOptions;
        legacyCache.store(legacyKey,CacheKind::Raw,1,1,oldRaw.data(),oldRaw.size());
        legacyCache.store(rgbCacheKey(legacyKey,legacyOptions),CacheKind::RGB,1,1,oldRGB.data(),oldRGB.size(),oldPayload);
        legacyCache.store(sceneRGBCacheKey(legacyKey,legacyOptions),CacheKind::SceneRGB,1,1,oldRGB.data(),oldRGB.size());
        require(!legacyCache.load(key,CacheKind::Raw,1,1),"previous noise protocol RAW cache was reused");
        require(!legacyCache.load(rgbCacheKey(key,legacyOptions),CacheKind::RGB,1,1,oldPayload),
                "previous noise protocol RGB cache was reused");
        require(!legacyCache.load(sceneRGBCacheKey(key,legacyOptions),CacheKind::SceneRGB,0,0),
                "previous noise protocol scene cache was reused");
        const auto originalStamp = std::filesystem::last_write_time(raw);
        const auto replacement = root / "replacement.raw";
        { std::ofstream(replacement) << "immutable RAW fixture"; }
        std::filesystem::last_write_time(replacement, originalStamp);
#ifdef _WIN32
        require(MoveFileExW(replacement.c_str(), raw.c_str(), MOVEFILE_REPLACE_EXISTING) != 0,
                "failed to replace RAW fixture atomically");
#else
        std::filesystem::rename(replacement, raw);
#endif
        require(rawCacheKey(raw.string(), std::string(64, 'a'), 0) != key,
                "atomic replacement with preserved size/time reused stale AI data");
        const auto beforeMetadata = sourceIdentityKey(raw.string());
        const auto permissions = std::filesystem::status(raw).permissions();
        std::filesystem::permissions(raw, permissions | std::filesystem::perms::owner_exec);
        require(sourceIdentityKey(raw.string()) == beforeMetadata, "permissions invalidated unchanged AI source");
        std::filesystem::permissions(raw, permissions);
#ifdef __APPLE__
        require(setxattr(raw.c_str(), "com.rawlab.cache-test", "tag", 3, 0, 0) == 0, "cannot write test xattr");
        require(sourceIdentityKey(raw.string()) == beforeMetadata, "xattr invalidated unchanged AI source");
        removexattr(raw.c_str(), "com.rawlab.cache-test", 0);
#endif
        const auto beforeOverwrite = sourceIdentityKey(raw.string());
        { std::fstream stream(raw, std::ios::in | std::ios::out | std::ios::binary); stream.put('I'); }
        std::filesystem::last_write_time(raw, originalStamp);
        require(sourceIdentityKey(raw.string()) != beforeOverwrite,
                "in-place replacement with preserved size/time reused stale AI data");
        RAWProcessOptions options;
        const auto rgbKey = rgbCacheKey(key, options);
        const auto sceneKey = sceneRGBCacheKey(key, options);
        options.lensCorrection.distortion = true;
        require(sceneRGBCacheKey(key, options) != sceneKey && rgbCacheKey(key, options) == rgbKey,
                "lens settings did not isolate scene RGB cache");
        const auto distortedScene = sceneRGBCacheKey(key, options);
        options.lensCorrection.vignetting = true;
        require(sceneRGBCacheKey(key, options) != distortedScene && rgbCacheKey(key, options) == rgbKey,
                "vignetting did not invalidate only the developed scene cache");
        options.lensCorrection = {};
        options.exposure = 2; options.brightness = 1.2f; options.applyBaselineExposure = false;
        require(rgbCacheKey(key, options) == rgbKey, "exposure invalidated AI cache");
        require(sceneRGBCacheKey(key, options) == sceneKey, "exposure invalidated scene RGB cache");
        for (int version = 1; version <= 4; ++version) {
            options.processingVersion = version;
            require(sceneRGBCacheKey(key, options) == sceneKey, "versions 1 to 4 must keep their cached AI scene pictures");
        }
        options.processingVersion = 5;
        require(sceneRGBCacheKey(key, options) != sceneKey && rgbCacheKey(key, options) == rgbKey,
                "version 5 shares a scene picture without the DNG brightness correction");
        options.processingVersion = 0;
        options.useTemperatureWhiteBalance = true; options.temperature = 4000;
        require(rgbCacheKey(key, options) != rgbKey, "white balance did not invalidate RGB cache");
        require(rawCacheKey(raw.string(), std::string(64, 'b'), 0) != key, "model change did not invalidate RAW cache");
        auto originalTime = std::filesystem::last_write_time(raw);
        { std::ofstream(raw, std::ios::app) << "changed"; }
        std::filesystem::last_write_time(raw, originalTime);
        require(rawCacheKey(raw.string(), std::string(64, 'a'), 0) != key, "file size change did not invalidate RAW cache");
        DenoiseCache cache((root / "cache").string());
        std::vector<float> values{-.2f, 0, .1f, .4f, .8f, 1.2f};
        cache.store(key, CacheKind::Raw, 3, 2, values.data(), values.size());
        const auto restored = cache.load(key, CacheKind::Raw, 3, 2);
        require(restored && restored->values == values, "cache did not preserve finite float32 values");
        const auto rawPayload = sha256Bytes(values.data(), values.size() * sizeof(float));
        std::string producer = "stale", storedDigest = "stale", loadedDigest = "stale";
        require(cache.load(key, CacheKind::Raw, 3, 2, {}, &producer) && producer.empty(),
                "legacy cache invented a producer");
        bool storeAborted = false;
        try {
            cache.store(key, CacheKind::Raw, 3, 2, values.data(), values.size(), {}, "CoreML",
                        [] { throw std::runtime_error("abort"); }, &storedDigest);
        } catch (const std::runtime_error&) { storeAborted = true; }
        require(storeAborted && storedDigest.empty(), "aborted cache store leaked a payload digest");
        storedDigest = "stale";
        cache.store(key, CacheKind::Raw, 3, 2, values.data(), values.size(), {}, "CoreML", {}, &storedDigest);
        require(storedDigest == rawPayload, "cache store did not report exact payload digest");
        require(cache.load(key, CacheKind::Raw, 3, 2, {}, &producer, &loadedDigest) &&
                producer == "CoreML" && loadedDigest == storedDigest,
                "cache did not retain actual producer or payload digest");
        require(!cache.load(key, CacheKind::Raw, 2, 3, {}, nullptr, &loadedDigest) && loadedDigest.empty(),
                "wrong geometry accepted or retained stale payload digest");
        {
            const auto path = root / "cache" / (key + ".rawcache");
            std::string expected;
            { CacheReader reader(path); expected.resize(reader.size()); reader.read(expected.data(), expected.size()); }
            auto activeReader = std::make_unique<CacheReader>(path);
            auto replacement = std::async(std::launch::async, [&] {
                cache.store(key, CacheKind::Raw, 3, 2, values.data(), values.size(), {}, "DirectML-longer-producer");
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            std::string actual(activeReader->size(), '\0'); activeReader->read(actual.data(), actual.size());
            const bool intact = bool(*activeReader) && actual == expected;
            activeReader.reset(); replacement.get();
            require(intact, "atomic replacement changed an active reader's snapshot");
            require(cache.load(key, CacheKind::Raw, 3, 2, {}, &producer) && producer == "DirectML-longer-producer",
                "replacement failed while the previous cache reader was open");
        }

        const auto file = root / "cache" / (key + ".rawcache");
        { std::fstream stream(file, std::ios::in | std::ios::out | std::ios::binary); stream.seekp(-1, std::ios::end); stream.put('\0'); }
        require(!cache.load(key, CacheKind::Raw, 3, 2), "corrupt cache accepted");
        loadedDigest = "stale";
        require(!cache.load(key, CacheKind::Raw, 3, 2, {}, &producer, &loadedDigest) &&
                producer.empty() && loadedDigest.empty(),
                "failed cache load retained a stale producer or payload digest");
        cache.store(key, CacheKind::Raw, 3, 2, values.data(), values.size());
        require(cache.load(key, CacheKind::Raw, 3, 2)->values == values, "corrupt cache could not be repaired");
        cache.store(sceneKey, CacheKind::SceneRGB, 2, 1, values.data(), values.size(), {}, "CoreML");
        const auto scene = cache.load(sceneKey, CacheKind::SceneRGB, 0, 0);
        require(scene && scene->width == 2 && scene->height == 1 && scene->values == values,
                "scene RGB cache lost canvas or exact values");
        const auto sceneFile = root/"cache"/(sceneKey+".scenecache");
        {
            std::fstream stream(sceneFile,std::ios::in|std::ios::out|std::ios::binary);
            uint32_t length = 0; stream.read(reinterpret_cast<char*>(&length),4);
            std::string header(length,'\0'); stream.read(header.data(),length);
            header.replace(header.find("\"width\":2"),9,"\"width\":1");
            header.replace(header.find("\"height\":1"),10,"\"height\":2");
            stream.seekp(4); stream.write(header.data(),header.size());
        }
        require(!cache.load(sceneKey,CacheKind::SceneRGB,0,0),"same-size scene header corruption was reused");
        cache.store(sceneKey,CacheKind::SceneRGB,2,1,values.data(),values.size());
        cache.store(rgbKey, CacheKind::RGB, 1, 2, values.data(), values.size(), rawPayload);
        require(cache.load(rgbKey, CacheKind::RGB, 1, 2, rawPayload).has_value(), "matching RAW dependency rejected");
        {
            std::string verifiedProducer, verifiedDigest;
            require(cache.verify(rgbKey, CacheKind::RGB, 1, 2, rawPayload, &verifiedProducer, &verifiedDigest) &&
                    verifiedDigest == sha256Bytes(values.data(), values.size() * sizeof(float)),
                    "streaming verify rejected valid RGB cache");
            std::string loadedProducer, loadedRgbDigest;
            const auto rgbCorrection = cache.loadRGBCorrection(rgbKey, 1, 2, rawPayload, &loadedProducer, &loadedRgbDigest);
            require(rgbCorrection && rgbCorrection->size() == 2 &&
                    loadedRgbDigest == verifiedDigest &&
                    (*rgbCorrection)[0].r == values[0] && (*rgbCorrection)[0].g == values[2] && (*rgbCorrection)[0].b == values[4] &&
                    (*rgbCorrection)[1].r == values[1] && (*rgbCorrection)[1].g == values[3] && (*rgbCorrection)[1].b == values[5],
                    "loadRGBCorrection did not match planar RGB cache");
            require(cache.verify(sceneKey, CacheKind::SceneRGB, 0, 0),
                    "streaming verify rejected valid SceneRGB cache");
            const std::array<size_t, 5> splitSizes = {1, 63, 64, 65, 131079};
            for (size_t sz : splitSizes) {
                std::vector<uint8_t> bytes(sz);
                for (size_t i = 0; i < sz; ++i) bytes[i] = static_cast<uint8_t>((i * 41 + 7) & 0xff);
                hash::Sha256 streamed;
                size_t pos = 0;
                while (pos < sz) {
                    const size_t step = std::min<size_t>(sz - pos, 17);
                    streamed.update(bytes.data() + pos, step);
                    pos += step;
                }
                require(streamed.finish() == sha256Bytes(bytes.data(), bytes.size()),
                        "streaming Sha256 diverged from one-shot sha256Bytes");
            }
        }
        auto rebuiltRaw = values; rebuiltRaw[0] += .01f;
        const auto rebuiltPayload = sha256Bytes(rebuiltRaw.data(), rebuiltRaw.size() * sizeof(float));
        require(!cache.load(rgbKey, CacheKind::RGB, 1, 2, rebuiltPayload),
                "RGB correction from a different RAW payload was reused");
        cache.store(key, CacheKind::Raw, 3, 2, rebuiltRaw.data(), rebuiltRaw.size());
        require(cache.load(key, CacheKind::Raw, 3, 2)->values == rebuiltRaw,
                "replacement RAW payload was silently discarded");
        { std::ofstream(root / "cache" / "keep-me.rawcache") << "not owned by the cache"; }
        cache.prune(0, {rgbKey});
        require(!cache.load(sceneKey, CacheKind::SceneRGB, 0, 0), "scene RGB cache was never pruned");
        require(!cache.load(key, CacheKind::Raw, 3, 2) && cache.load(rgbKey, CacheKind::RGB, 1, 2, rawPayload), "pruning removed protected entry");
        require(std::filesystem::exists(raw) && std::filesystem::exists(root / "cache" / "keep-me.rawcache"), "pruning removed unrelated files");
        std::filesystem::remove_all(root);
        std::cout << "PASS AI cache identity, exact floats, corruption recovery and scoped eviction\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
