#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "export_gate.h"
#include "nlohmann/json.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace rawlab::analog {
namespace {

std::mutex& customAssetsDirMutex() {
    static auto* m = new std::mutex();
    return *m;
}

std::string& customAssetsDirStorage() {
    static auto* s = new std::string();
    return *s;
}

std::atomic<uint64_t>& assetsDirGenerationAtomic() {
    static auto* g = new std::atomic<uint64_t>(1);
    return *g;
}

std::filesystem::path pathFromUtf8(const std::string& utf8) {
#if defined(__cpp_char8_t)
    std::u8string u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(std::move(u8));
#else
    return std::filesystem::u8path(utf8);
#endif
}

std::string readFixedString(const char* ptr, size_t maxLen) {
    size_t n = 0;
    while (n < maxLen && ptr[n] != '\0') ++n;
    return std::string(ptr, n);
}

bool readExact(std::ifstream& in, void* dst, size_t bytes) {
    in.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(bytes));
    return in.gcount() == static_cast<std::streamsize>(bytes);
}

char* allocCString(const std::string& text) {
    char* copy = static_cast<char*>(std::malloc(text.size() + 1u));
    if (copy) std::memcpy(copy, text.c_str(), text.size() + 1u);
    return copy;
}

bool loadDiffusionCatalog(const std::filesystem::path& path, AssetStore& store) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4]{};
    uint32_t version = 0, count = 0, reserved = 0;
    if (!readExact(in, magic, 4) || std::memcmp(magic, "ROPT", 4) != 0) return false;
    if (!readExact(in, &version, 4) || !readExact(in, &count, 4) || !readExact(in, &reserved, 4)) return false;
    if ((version != 1u && version != 2u && version != 3u) || count > 2048u) return false;

    store.diffusionPresets.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        char fam[48]{}, pre[32]{};
        DiffusionRecord rec{};
        uint32_t packedFlags = 0;
        if (!readExact(in, fam, 48) || !readExact(in, pre, 32) ||
            !readExact(in, &rec.scaleCount, 4) || !readExact(in, &packedFlags, 4) ||
            !readExact(in, rec.sigma.data(), 4 * sizeof(float))) {
            return false;
        }
        for (int k = 0; k < 4; ++k) {
            if (!readExact(in, rec.weight[k].data(), 3 * sizeof(float))) return false;
        }
        rec.family = readFixedString(fam, 48);
        rec.preset = readFixedString(pre, 32);
        decodeDiffusionFlags(packedFlags, version, rec);
        store.diffusionPresets.push_back(std::move(rec));
    }
    return true;
}

bool loadF16Lut3D(std::ifstream& in, int size, Lut3DData& out) {
    const size_t count = static_cast<size_t>(size) * size * size * 3u;
    std::vector<uint16_t> raw(count);
    if (!readExact(in, raw.data(), count * sizeof(uint16_t))) return false;
    out.size = size;
    out.rgb.resize(count);
    for (size_t i = 0; i < count; ++i) out.rgb[i] = halfToFloat(raw[i]);
    return true;
}

bool loadFilmPackV3(const std::filesystem::path& path, AssetStore& store) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4]{};
    uint32_t version = 0, stockCount = 0, uniqueStockLutCount = 0, labCount = 0, printCount = 0, lutSize = 0;
    if (!readExact(in, magic, 4) || std::memcmp(magic, "RFLM", 4) != 0) return false;
    if (!readExact(in, &version, 4) || !readExact(in, &stockCount, 4) ||
        !readExact(in, &uniqueStockLutCount, 4) || !readExact(in, &labCount, 4) ||
        !readExact(in, &printCount, 4) || !readExact(in, &lutSize, 4)) {
        return false;
    }
    if (version != 3u || lutSize < 2u || lutSize > 65u) return false;
    store.filmPackVersion = 3u;
    store.filmPackFlags = 0u;
    const int n = static_cast<int>(lutSize);

    if (!loadF16Lut3D(in, n, store.cctToCineon) || !loadF16Lut3D(in, n, store.colorspaceRec709)) {
        return false;
    }

    store.stocks.reserve(stockCount);
    for (uint32_t i = 0; i < stockCount; ++i) {
        char name[48]{}, sys[32]{}, defPrint[32]{};
        uint32_t lutIdx = 0, flags = 0;
        float baseEv = 0.0f, nativeIso = 400.0f, grainFactor = 1.0f;
        if (!readExact(in, name, 48) || !readExact(in, sys, 32) || !readExact(in, defPrint, 32) ||
            !readExact(in, &lutIdx, 4) || !readExact(in, &flags, 4) || !readExact(in, &baseEv, 4) ||
            !readExact(in, &nativeIso, 4) || !readExact(in, &grainFactor, 4)) {
            return false;
        }
        if (lutIdx >= uniqueStockLutCount) return false;
        StockEntry e{};
        e.name = readFixedString(name, 48);
        e.displayName = e.name;
        e.system = readFixedString(sys, 32);
        e.defaultPrint = readFixedString(defPrint, 32);
        e.lutIndex = lutIdx;
        decodeStockFlags(flags, e);
        e.baseEv = baseEv;
        e.nativeIso = std::clamp(nativeIso, 25.0f, 6400.0f);
        e.grainFactor = std::clamp(grainFactor, 0.25f, 3.0f);
        store.stocks.push_back(std::move(e));
    }

    store.stockLuts.resize(uniqueStockLutCount);
    for (uint32_t i = 0; i < uniqueStockLutCount; ++i) {
        if (!loadF16Lut3D(in, n, store.stockLuts[i])) return false;
    }

    store.labs.reserve(labCount);
    for (uint32_t i = 0; i < labCount; ++i) {
        char name[32]{};
        Lut3DData lut{};
        if (!readExact(in, name, 32) || !loadF16Lut3D(in, n, lut)) return false;
        store.labs.emplace_back(readFixedString(name, 32), std::move(lut));
    }

    store.prints.reserve(printCount);
    for (uint32_t i = 0; i < printCount; ++i) {
        char name[32]{};
        Lut3DData lut{};
        if (!readExact(in, name, 32) || !loadF16Lut3D(in, n, lut)) return false;
        store.prints.emplace_back(readFixedString(name, 32), std::move(lut));
    }
    return true;
}

bool loadFilmPackV4(const std::filesystem::path& path, AssetStore& store) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4]{};
    uint32_t version = 0, stockCount = 0, uniqueStockLutCount = 0, printCount = 0, lutSize = 0, packFlags = 0;
    if (!readExact(in, magic, 4) || std::memcmp(magic, "RFLM", 4) != 0) return false;
    if (!readExact(in, &version, 4) || !readExact(in, &stockCount, 4) ||
        !readExact(in, &uniqueStockLutCount, 4) || !readExact(in, &printCount, 4) ||
        !readExact(in, &lutSize, 4) || !readExact(in, &packFlags, 4)) {
        return false;
    }
    if (version != 4u || lutSize < 2u || lutSize > 65u || stockCount > 2048u || printCount > 2048u) return false;
    store.filmPackVersion = 4u;
    store.filmPackFlags = packFlags;
    const int n = static_cast<int>(lutSize);

    store.stocks.reserve(stockCount);
    for (uint32_t i = 0; i < stockCount; ++i) {
        char name[48]{}, displayName[48]{}, sys[32]{}, defPrint[32]{};
        uint32_t lutIdx = 0, flags = 0;
        float baseEv = 0.0f, nativeIso = 400.0f, grainFactor = 1.0f;
        float halDefaultAmount = 0.65f, halDefaultAmber = 0.26f;
        if (!readExact(in, name, 48) || !readExact(in, displayName, 48) ||
            !readExact(in, sys, 32) || !readExact(in, defPrint, 32) ||
            !readExact(in, &lutIdx, 4) || !readExact(in, &flags, 4) ||
            !readExact(in, &baseEv, 4) || !readExact(in, &nativeIso, 4) ||
            !readExact(in, &grainFactor, 4) || !readExact(in, &halDefaultAmount, 4) ||
            !readExact(in, &halDefaultAmber, 4)) {
            return false;
        }
        if (lutIdx >= uniqueStockLutCount) return false;
        StockEntry e{};
        e.name = readFixedString(name, 48);
        e.displayName = readFixedString(displayName, 48);
        if (e.displayName.empty()) e.displayName = e.name;
        e.system = readFixedString(sys, 32);
        e.defaultPrint = readFixedString(defPrint, 32);
        e.lutIndex = lutIdx;
        decodeStockFlags(flags, e);
        e.baseEv = baseEv;
        e.nativeIso = std::clamp(nativeIso, 25.0f, 6400.0f);
        e.grainFactor = std::clamp(grainFactor, 0.25f, 3.0f);
        e.halDefaultAmount = std::clamp(halDefaultAmount, 0.0f, 2.5f);
        e.halDefaultAmber = std::clamp(halDefaultAmber, 0.0f, 1.0f);
        store.stocks.push_back(std::move(e));
    }

    store.stockLuts.resize(uniqueStockLutCount);
    for (uint32_t i = 0; i < uniqueStockLutCount; ++i) {
        if (!loadF16Lut3D(in, n, store.stockLuts[i])) return false;
    }

    store.prints.reserve(printCount);
    for (uint32_t i = 0; i < printCount; ++i) {
        char name[32]{};
        Lut3DData lut{};
        if (!readExact(in, name, 32) || !loadF16Lut3D(in, n, lut)) return false;
        store.prints.emplace_back(readFixedString(name, 32), std::move(lut));
    }

    if ((packFlags & kFilmPackFlagExtSpatialGrain) != 0u) {
        char extMagic[4]{};
        uint32_t extVer = 0, uvGridN = 0, uvTableCount = 0;
        float uvScaleMax = 16.0f, grainScaleBase = kGrainPhysicalAnchor48um;
        if (!readExact(in, extMagic, 4) || std::memcmp(extMagic, "EXT1", 4) != 0) return false;
        if (!readExact(in, &extVer, 4) || !readExact(in, &uvGridN, 4) ||
            !readExact(in, &uvTableCount, 4) || !readExact(in, &uvScaleMax, 4) ||
            !readExact(in, &grainScaleBase, 4)) {
            return false;
        }
        if (extVer != 1u || uvTableCount > 512u ||
            (uvTableCount > 0u && (uvGridN < 8u || uvGridN > 512u))) {
            return false;
        }
        store.grainScaleBase = std::clamp(grainScaleBase, 0.001f, 0.05f);
        if (uvTableCount > 0u) {
            const size_t tableBytes = static_cast<size_t>(uvGridN) * static_cast<size_t>(uvGridN) * 3u * sizeof(uint16_t);
            std::vector<char> skipBuf(tableBytes);
            for (uint32_t t = 0; t < uvTableCount; ++t) {
                if (!readExact(in, skipBuf.data(), tableBytes)) return false;
            }
        }
        store.stockExts.resize(stockCount);
        for (uint32_t i = 0; i < stockCount; ++i) {
            uint32_t uvIdx = 0;
            std::array<float, 256> f{};
            if (!readExact(in, &uvIdx, 4) || !readExact(in, f.data(), f.size() * sizeof(float))) return false;
            if (uvTableCount > 0u && uvIdx >= uvTableCount) return false;
            StockExtData ext{};
            ext.valid = true;
            ext.uvTableIndex = uvIdx;
            ext.mtfSigmaMm = {f[0], f[1], f[2]};
            ext.mtfStrength = f[3];
            ext.halSigmaMm = {f[4], f[5], f[6]};
            ext.halWeightsR = {f[7], f[8], f[9]};
            ext.halSigmaGMul = f[10];
            ext.halWeightsG = {f[11], f[12], f[13]};
            ext.halBlueLeak = f[14];
            ext.dirStrength = f[15];
            ext.dirRadiusMm = f[16];
            ext.dirInterlayer = {f[17], f[18], f[19]};
            ext.grainRms48um = f[20];
            ext.grainChMul = {f[21], f[22], f[23]};
            ext.grainClump = f[24];
            ext.grainChroma = f[25];
            for (int c = 0; c < 3; ++c) {
                for (int k = 0; k < 16; ++k) {
                    ext.grainCurvesRgb[c][k] = f[26 + c * 16 + k];
                }
            }
            ext.cctMiredSlope = {f[74], f[75], f[76]};
            for (int k = 0; k < 41; ++k) ext.dMin41[k] = f[77 + k];
            for (int k = 0; k < 41; ++k) ext.dyeY41[k] = f[118 + k];
            for (int k = 0; k < 41; ++k) ext.dyeM41[k] = f[159 + k];
            for (int k = 0; k < 41; ++k) ext.dyeC41[k] = f[200 + k];
            ext.scanGrayDyesRgb = {f[241], f[242], f[243]};
            ext.scanDyeSlopeRgb = {f[244], f[245], f[246]};
            ext.scanGammaRgb = {f[247], f[248], f[249]};
            ext.scanGrayNormD = {f[250], f[251], f[252]};
            ext.scanBlackNormD = {f[253], f[254], f[255]};
            store.stockExts[i] = std::move(ext);
        }
    }
    return true;
}

bool loadFilmPack(const std::filesystem::path& path, AssetStore& store) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4]{};
    uint32_t version = 0;
    if (!readExact(in, magic, 4) || std::memcmp(magic, "RFLM", 4) != 0) return false;
    if (!readExact(in, &version, 4)) return false;
    in.close();
    if (version == 4u) return loadFilmPackV4(path, store);
    if (version == 3u) return loadFilmPackV3(path, store);
    return false;
}

int32_t queryReadyCb(void*) {
    return loadAssetStore() != nullptr ? 1 : 0;
}

void setMaxUnlockedMajorCb(void*, int32_t major) {
    setMaxUnlockedMajor(major);
}

int32_t queryCatalogJsonCb(void*, char** outJson) {
    if (!outJson) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;
    nlohmann::json j;
    j["diffusion"] = nlohmann::json::array();
    for (const auto& d : store->diffusionPresets) {
        j["diffusion"].push_back({
            {"family", d.family},
            {"preset", d.preset},
            {"scales", d.scaleCount},
            {"tier", d.isFree ? "free" : "pro"},
            {"since_major", d.sinceMajor}
        });
    }
    j["stocks"] = nlohmann::json::array();
    for (const auto& s : store->stocks) {
        j["stocks"].push_back({
            {"name", s.name},
            {"display_name", s.displayName.empty() ? s.name : s.displayName},
            {"system", s.system},
            {"default_print", s.defaultPrint},
            {"monochrome", s.isMonochrome},
            {"reversal", s.isReversal},
            {"unbacked_halation", s.unbackedHalation},
            {"halation_default_amount", s.halDefaultAmount},
            {"halation_default_amber", s.halDefaultAmber},
            {"native_iso", s.nativeIso},
            {"grain_factor", s.grainFactor},
            {"tier", s.isFree ? "free" : "pro"},
            {"since_major", s.sinceMajor}
        });
    }
    j["prints"] = nlohmann::json::array();
    for (const auto& p : store->prints) j["prints"].push_back(p.first);
    j["formats"] = {"8mm", "16mm", "35mm", "120", "65mm", "4x5"};
    char* copy = allocCString(j.dump());
    if (!copy) return RAWLAB_ANALOG_OUT_OF_MEMORY;
    *outJson = copy;
    return RAWLAB_ANALOG_OK;
}

void trimMemoryCb(void*) {
#if defined(__APPLE__) && defined(RAWLAB_ANALOG_ENABLE_METAL)
    trimMetalAnalogMemory();
#elif defined(_WIN32) && defined(RAWLAB_ANALOG_ENABLE_D3D11)
    trimD3d11AnalogMemory();
#elif defined(__ANDROID__) && defined(RAWLAB_ANALOG_ENABLE_GLES)
    trimGlesAnalogMemory();
#endif
}

void freeStringCb(char* ptr) { std::free(ptr); }

int32_t queryRoiHaloPxCb(void*, const rawlab_analog_halo_query_v1* query, int32_t* outHaloPx) {
    return queryRoiHaloPx(query, outHaloPx);
}

void releaseGpuDeviceCb(void*, uint32_t backend, void* device) {
    if (!device) return;
#if defined(__APPLE__) && defined(RAWLAB_ANALOG_ENABLE_METAL)
    if (backend == RAWLAB_ANALOG_GPU_METAL) releaseMetalAnalogDevice(device);
#elif defined(_WIN32) && defined(RAWLAB_ANALOG_ENABLE_D3D11)
    if (backend == RAWLAB_ANALOG_GPU_D3D11) releaseD3d11AnalogDevice(device);
#elif defined(__ANDROID__) && defined(RAWLAB_ANALOG_ENABLE_GLES)
    if (backend == RAWLAB_ANALOG_GPU_GLES) releaseGlesAnalogContext(device);
#else
    (void)backend;
#endif
}

int32_t diffusionCpuCb(void*, const rawlab_analog_linear_view_v1* image, const rawlab_analog_diffusion_exec_v1* exec) {
    return runDiffusionCpuImpl(image, exec);
}

int32_t filmCpuCb(void*, const rawlab_analog_linear_view_v1* inView, const rawlab_analog_linear_view_v1* outView,
                  const rawlab_analog_film_exec_v1* exec) {
    return runFilmCpuImpl(inView, outView, exec);
}

#if defined(__APPLE__) && defined(RAWLAB_ANALOG_ENABLE_METAL)
int32_t diffusionMetalCb(void*, const rawlab_analog_metal_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec) {
    return runDiffusionMetalImpl(view, exec);
}

int32_t filmMetalCb(void*, const rawlab_analog_metal_view_v1* view, const rawlab_analog_film_exec_v1* exec) {
    return runFilmMetalImpl(view, exec);
}
#endif

#if defined(_WIN32) && defined(RAWLAB_ANALOG_ENABLE_D3D11)
int32_t diffusionD3d11Cb(void*, const rawlab_analog_d3d11_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec) {
    return runDiffusionD3d11Impl(view, exec);
}

int32_t filmD3d11Cb(void*, const rawlab_analog_d3d11_view_v1* view, const rawlab_analog_film_exec_v1* exec) {
    return runFilmD3d11Impl(view, exec);
}
#endif

#if defined(__ANDROID__) && defined(RAWLAB_ANALOG_ENABLE_GLES)
int32_t diffusionGlesCb(void*, const rawlab_analog_gles_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec) {
    return runDiffusionGlesImpl(view, exec);
}

int32_t filmGlesCb(void*, const rawlab_analog_gles_view_v1* view, const rawlab_analog_film_exec_v1* exec) {
    return runFilmGlesImpl(view, exec);
}
#endif

} // namespace

void decodeDiffusionFlags(uint32_t packed, uint32_t version, DiffusionRecord& rec) noexcept {
    rec.flags = packed & 0x00FFFFFFu;
    rec.isFree = version >= 2u && (packed & 0x80000000u) != 0u;
    const uint32_t sinceMajor = (packed >> 24) & 0x7Fu;
    rec.sinceMajor = sinceMajor == 0u ? 1u : sinceMajor;
}

void decodeStockFlags(uint32_t flags, StockEntry& e) noexcept {
    e.useCctToCineon = (flags & 1u) != 0u;
    e.isMonochrome = (flags & 2u) != 0u;
    e.isReversal = (flags & 4u) != 0u;
    e.isFree = (flags & 8u) != 0u;
    e.unbackedHalation = (flags & 16u) != 0u;
    const uint32_t sinceMajor = (flags >> 8) & 0xFFu;
    e.sinceMajor = sinceMajor == 0u ? 1u : sinceMajor;
}

bool parseDiffusionParams(const rawlab_analog_diffusion_exec_v1& exec, ParsedDiffusionParams& out) {
    out = {};
    if (!exec.params_json) return false;
    out.focalMm = exec.exif_focal_35mm > 1.0f ? exec.exif_focal_35mm : 50.0f;
    try {
        const auto j = nlohmann::json::parse(exec.params_json);
        out.enabled = j.value("enabled", true);
        if (!out.enabled) return true;
        out.family = j.value("family", out.family);
        out.preset = j.value("preset", out.preset);
        out.intensity = std::clamp(j.value("intensity", 1.0f), 0.0f, 3.0f);
        if (j.contains("focal_mm") && j["focal_mm"].is_number() && j["focal_mm"].get<float>() > 1.0f) {
            out.focalMm = j["focal_mm"].get<float>();
        }
        const std::string edgeStr = j.value("edge_mode", std::string("mirrored"));
        if (edgeStr == "repeated") out.edgeMode = EdgeMode::Repeated;
        else if (edgeStr == "vignette") out.edgeMode = EdgeMode::Vignette;
        else out.edgeMode = EdgeMode::Mirrored;
        out.edgeGain = std::clamp(j.value("edge_gain", 1.0f), 0.0f, 3.0f);
        out.boostStops = std::clamp(j.value("highlight_boost_ev", 0.0f), 0.0f, 4.0f);
        if (j.contains("highlight_recovery") && j["highlight_recovery"].is_object()) {
            const auto& hr = j["highlight_recovery"];
            out.recoveryEnabled = hr.value("enabled", false);
            out.recoveryRadius = std::clamp(hr.value("radius", 8.0f), 1.0f, 32.0f);
            out.recoverySaturation = std::clamp(hr.value("saturation", 2.0f), 0.0f, 3.0f);
            out.clipStart = std::clamp(hr.value("clip_start", out.clipStart), 0.5f, 8.0f);
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool parseFilmParams(const rawlab_analog_film_exec_v1& exec, ParsedFilmParams& out) {
    out = {};
    if (!exec.params_json) return false;
    out.grainSeed = exec.seed ? exec.seed : 0x9E3779B9u;
    try {
        const auto j = nlohmann::json::parse(exec.params_json);
        out.enabled = j.value("enabled", true);
        if (!out.enabled) return true;
        out.stockName = j.value("stock", out.stockName);
        out.printName = j.value("print_profile", out.printName);
        out.format = j.value("format", out.format);
        out.strength = std::clamp(j.value("strength", 1.0f), 0.0f, 1.0f);
        if (exec.strength_override >= 0.0f) out.strength = std::clamp(exec.strength_override, 0.0f, 1.0f);
        out.exposureEv = std::clamp(j.value("exposure_ev", 0.0f), -4.0f, 4.0f);

        if (j.contains("halation") && j["halation"].is_object()) {
            const auto& h = j["halation"];
            out.halEnabled = h.value("enabled", false);
            out.halAmount = std::clamp(h.value("amount", 0.65f), 0.0f, 2.5f);
            out.halThresholdEv = std::clamp(h.value("threshold_ev", 1.6f), -1.0f, 5.0f);
            out.halRadiusScale = std::clamp(h.value("radius_scale", 1.0f), 0.25f, 4.0f);
            out.halAmberRatio = std::clamp(h.value("amber_ratio", 0.26f), 0.0f, 1.0f);
        }
        if (j.contains("grain") && j["grain"].is_object()) {
            const auto& g = j["grain"];
            out.grainEnabled = g.value("enabled", false);
            out.grainAmount = std::clamp(g.value("amount", 1.0f), 0.0f, 2.5f);
            if (g.contains("iso") && g["iso"].is_number()) {
                const float reqIso = g["iso"].get<float>();
                out.grainIsoOverride = reqIso > 0.0f ? std::clamp(reqIso, 25.0f, 6400.0f) : 0.0f;
            }
            if (g.contains("chroma_coupling") && g["chroma_coupling"].is_number()) {
                out.grainChromaOverride = std::clamp(g["chroma_coupling"].get<float>(), 0.0f, 1.0f);
            }
            out.grainExposureCoupling = std::clamp(g.value("exposure_coupling", 1.0f), 0.0f, 2.0f);
            if (g.contains("seed") && g["seed"].is_number_unsigned()) out.grainSeed = g["seed"].get<uint32_t>();
        }
        if (j.contains("lab") && j["lab"].is_object()) {
            const auto& l = j["lab"];
            out.labVibrance = std::clamp(l.value("vibrance", 0.0f), -1.0f, 1.0f);
            out.labDensity = std::clamp(l.value("density", 0.0f), -1.0f, 1.0f);
            out.labSeparation = std::clamp(l.value("separation", 0.0f), -1.0f, 1.0f);
        }
        if (j.contains("acutance") && j["acutance"].is_object()) {
            const auto& a = j["acutance"];
            out.acutanceEnabled = a.value("enabled", false);
            out.acutanceAmount = std::clamp(a.value("amount", 0.25f), 0.0f, 1.5f);
            out.acutanceRadius = std::clamp(a.value("radius", 1.5f), 0.4f, 6.0f);
            out.acutanceRinging = std::clamp(a.value("ringing", 0.25f), 0.0f, 1.0f);
        }
        return true;
    } catch (...) {
        return false;
    }
}

namespace {

inline uint64_t fnv1aLower64(const std::string& s) noexcept {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch + ('a' - 'A'));
        h ^= static_cast<uint64_t>(ch);
        h *= 0x100000001b3ULL;
    }
    return h;
}

inline const char* resolveLegacyDiffusionFamily(uint64_t h) noexcept {
    switch (h) {
        case 0x638eb29d888b6847ULL:
        case 0x9c2c00de0f1317cfULL:
        case 0x16ed1101829be176ULL:
        case 0x2199fe43745e7adeULL:
            return "Shadow-Retaining Mist";
        case 0xc075340dac02a05aULL:
        case 0xdcb26d18fed9c7dfULL:
            return "Pure Veil Mist";
        case 0x2a455e56f1db9db0ULL:
        case 0x4366cf74aaf1a5a8ULL:
            return "Sparkle Highlight Veil";
        case 0xd157af691539f029ULL:
        case 0x32bd8713d7c3f18cULL:
            return "Classic Soft Focus";
        case 0xfd6fc463ad825975ULL:
        case 0x7335f80d656b28fcULL:
            return "Warm Edge Soft";
        default:
            return nullptr;
    }
}

inline const char* resolveLegacyDiffusionPreset(uint64_t h) noexcept {
    switch (h) {
        case 0xf26bba9be1a65948ULL:
        case 0x4580b918183128c3ULL:
            return "Subtle 1/8";
        case 0xffbe2660a81c5667ULL:
        case 0x4580c51818313d27ULL:
            return "Light 1/4";
        case 0x2e33a6cc74123124ULL:
        case 0x4580c318183139c1ULL:
            return "Medium 1/2";
        case 0x1a08aa1921ca5cafULL:
        case 0x865b7478db00e67cULL:
        case 0xaf63ac4c86019afcULL:
            return "Strong 1";
        case 0x5714d319447c9709ULL:
        case 0xaf63af4c8601a015ULL:
        case 0x5a73f1720ca645a3ULL:
            return "Heavy 2";
        default:
            return nullptr;
    }
}

} // namespace

const DiffusionRecord* AssetStore::findDiffusion(const std::string& family, const std::string& preset) const noexcept {
    for (const auto& r : diffusionPresets) {
        if (r.family == family && r.preset == preset) return &r;
    }
    const char* mappedFam = resolveLegacyDiffusionFamily(fnv1aLower64(family));
    if (!mappedFam) return nullptr;
    const char* mappedPre = resolveLegacyDiffusionPreset(fnv1aLower64(preset));
    const std::string targetPre = mappedPre ? std::string(mappedPre) : preset;
    for (const auto& r : diffusionPresets) {
        if (r.family == mappedFam && r.preset == targetPre) return &r;
    }
    if (targetPre == "Heavy 2") {
        for (const auto& r : diffusionPresets) {
            if (r.family == mappedFam && r.preset == "Strong 1") return &r;
        }
    }
    return nullptr;
}

const StockEntry* AssetStore::findStock(const std::string& name) const noexcept {
    for (const auto& s : stocks) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

const StockExtData* AssetStore::findStockExt(const StockEntry& stock) const noexcept {
    if (stocks.empty() || stockExts.size() != stocks.size()) return nullptr;
    const auto idx = static_cast<size_t>(&stock - stocks.data());
    if (idx < stockExts.size() && stockExts[idx].valid) {
        return &stockExts[idx];
    }
    return nullptr;
}

const Lut3DData* AssetStore::findLab(const std::string& name) const noexcept {
    for (const auto& kv : labs) {
        if (kv.first == name) return &kv.second;
    }
    return nullptr;
}

const Lut3DData* AssetStore::findPrint(const std::string& name) const noexcept {
    for (const auto& kv : prints) {
        if (kv.first == name) return &kv.second;
    }
    return nullptr;
}

const AssetStore* loadAssetStore() {
    static std::mutex mutex;
    static std::unique_ptr<AssetStore> cached;
    static uint64_t failedGeneration = 0;

    std::lock_guard<std::mutex> lock(mutex);
    if (cached) return cached.get();

    std::string customDir;
    uint64_t scanGeneration = 0;
    {
        std::lock_guard<std::mutex> dirLock(customAssetsDirMutex());
        scanGeneration = assetsDirGenerationAtomic().load(std::memory_order_acquire);
        if (scanGeneration == failedGeneration) {
            return nullptr;
        }
        customDir = customAssetsDirStorage();
    }

    std::vector<std::filesystem::path> candidates;
    if (!customDir.empty()) {
        candidates.push_back(pathFromUtf8(customDir));
    }
#if defined(_WIN32)
    if (const wchar_t* envDir = _wgetenv(L"RAWLAB_ANALOG_ASSETS_DIR"); envDir && *envDir) {
        candidates.emplace_back(envDir);
    }
    for (auto& winDir : windowsAnalogAssetsDirs()) {
        candidates.push_back(std::move(winDir));
    }
#else
    if (const char* envDir = std::getenv("RAWLAB_ANALOG_ASSETS_DIR"); envDir && *envDir) {
        candidates.emplace_back(envDir);
    }
#if defined(__APPLE__)
    if (const std::string bundleDir = appleBundleAnalogAssetsDir(); !bundleDir.empty()) {
        candidates.emplace_back(bundleDir);
    }
#endif
#endif

    for (const auto& dir : candidates) {
        const auto diffPath = dir / "diffusion_catalog.roptics";
        const auto filmV4Path = dir / "film_pack_v4.rfilm";
        const auto filmV3Path = dir / "film_pack_v3.rfilm";
        std::error_code ec;
        const bool hasDiff = std::filesystem::exists(diffPath, ec) && !ec;
        if (!hasDiff) {
            continue;
        }
        ec.clear();
        std::filesystem::path filmPath;
        if (std::filesystem::exists(filmV4Path, ec) && !ec) {
            filmPath = filmV4Path;
        } else {
            ec.clear();
            if (std::filesystem::exists(filmV3Path, ec) && !ec) {
                filmPath = filmV3Path;
            }
        }
        if (filmPath.empty()) {
            continue;
        }
        auto store = std::make_unique<AssetStore>();
        if (loadDiffusionCatalog(diffPath, *store) && loadFilmPack(filmPath, *store)) {
            cached = std::move(store);
            return cached.get();
        }
    }

    failedGeneration = scanGeneration;
    return nullptr;
}

} // namespace rawlab::analog

extern "C" void rawlab_analog_set_assets_dir(const char* dir) {
    std::lock_guard<std::mutex> lock(rawlab::analog::customAssetsDirMutex());
    if (dir && *dir) {
        rawlab::analog::customAssetsDirStorage() = dir;
    } else {
        rawlab::analog::customAssetsDirStorage().clear();
    }
    rawlab::analog::assetsDirGenerationAtomic().fetch_add(1, std::memory_order_release);
}

extern "C" int32_t rawlab_analog_get_provider_v1(rawlab_analog_v1* out_provider) {
    if (!out_provider) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    rawlab_analog_v1 provider{};
    provider.abi_version = RAWLAB_ANALOG_ABI_VERSION;
    provider.struct_size = sizeof(rawlab_analog_v1);
    provider.capabilities = RAWLAB_ANALOG_CAP_CPU;
#if defined(__APPLE__) && defined(RAWLAB_ANALOG_ENABLE_METAL)
    provider.capabilities |= RAWLAB_ANALOG_CAP_METAL;
    provider.run_diffusion_metal = rawlab::analog::diffusionMetalCb;
    provider.run_film_metal = rawlab::analog::filmMetalCb;
#endif
#if defined(_WIN32) && defined(RAWLAB_ANALOG_ENABLE_D3D11)
    provider.capabilities |= RAWLAB_ANALOG_CAP_D3D11;
    provider.run_diffusion_d3d11 = rawlab::analog::diffusionD3d11Cb;
    provider.run_film_d3d11 = rawlab::analog::filmD3d11Cb;
#endif
#if defined(__ANDROID__) && defined(RAWLAB_ANALOG_ENABLE_GLES)
    provider.capabilities |= RAWLAB_ANALOG_CAP_GLES;
    provider.run_diffusion_gles = rawlab::analog::diffusionGlesCb;
    provider.run_film_gles = rawlab::analog::filmGlesCb;
#endif
    provider.context = nullptr;
    provider.query_catalog_json = rawlab::analog::queryCatalogJsonCb;
    provider.free_string = rawlab::analog::freeStringCb;
    provider.trim_memory = rawlab::analog::trimMemoryCb;
    provider.query_ready = rawlab::analog::queryReadyCb;
    provider.set_max_unlocked_major = rawlab::analog::setMaxUnlockedMajorCb;
    provider.run_diffusion_cpu = rawlab::analog::diffusionCpuCb;
    provider.run_film_cpu = rawlab::analog::filmCpuCb;
    provider.query_roi_halo_px = rawlab::analog::queryRoiHaloPxCb;
    provider.release_gpu_device = rawlab::analog::releaseGpuDeviceCb;
    *out_provider = provider;
    return RAWLAB_ANALOG_OK;
}
