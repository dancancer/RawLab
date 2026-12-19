#include "backends/ai/model_package.h"
#include "backends/ai/dualdn_cache.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace sony2fuji::ai {
namespace {
std::string nativeModelPath(const std::filesystem::path& root, const nlohmann::json& graph, const char* name) {
    namespace fs = std::filesystem;
    const std::string directory = std::string(name) + ".mlmodelc";
    const auto folder = root / directory;
    if (graph.at("directory") != directory || fs::is_symlink(folder) || !fs::is_directory(folder))
        throw std::invalid_argument("Invalid Core ML model directory");
    const auto& files = graph.at("files");
    if (!files.is_array() || files.empty() || files.size() > 64)
        throw std::invalid_argument("Invalid Core ML file manifest");
    std::set<std::string> expected;
    uint64_t total = 0;
    for (const auto& entry : files) {
        const auto name = entry.at("path").get<std::string>();
        const auto relative = fs::u8path(name);
        if (name.empty() || name.find('\\') != std::string::npos || relative.is_absolute() ||
            relative.lexically_normal() != relative || relative.generic_u8string() != name || !expected.insert(name).second)
            throw std::invalid_argument("Invalid Core ML resource path");
        for (const auto& part : relative)
            if (part == "." || part == "..") throw std::invalid_argument("Core ML resource escapes its directory");
        const auto file = folder / relative;
        if (!entry.at("bytes").is_number_unsigned()) throw std::invalid_argument("Invalid Core ML resource size");
        const auto bytes = entry.at("bytes").get<uint64_t>();
        total += bytes;
        if (bytes == 0 || bytes > 512 * 1024 * 1024 || total > 512 * 1024 * 1024 || fs::is_symlink(file) ||
            !fs::is_regular_file(file) || fs::file_size(file) != bytes || sha256File(file.u8string()) != entry.at("sha256"))
            throw std::invalid_argument("Core ML resource SHA-256/size mismatch");
    }
    size_t count = 0;
    for (const auto& entry : fs::recursive_directory_iterator(folder)) {
        if (fs::is_symlink(entry.symlink_status())) throw std::invalid_argument("Core ML resources cannot contain symlinks");
        if (entry.is_directory()) continue;
        if (!entry.is_regular_file() || ++count > 64 || !expected.count(entry.path().lexically_relative(folder).generic_u8string()))
            throw std::invalid_argument("Untracked Core ML resource");
    }
    if (count != expected.size()) throw std::invalid_argument("Missing Core ML resource");
    return folder.u8string();
}

std::atomic<std::uint64_t> packageValidations{0};

// 包目录内容指纹（不读文件内容）：每个条目的 relpath + 类型 + 身份戳，排序后拼接。普通文件
// 复用 AISession::packageStamp() 同源的 sourceMetadataKey（POSIX dev/ino/ctime、Windows
// 卷/索引/创建/变更时间 + 模型变更租约；正常卷零内容读取），与 Windows 粗 mtime tick 及
// "保 size+mtime 篡改" 契约对齐。文件集合、任一身份或权限变化都改变指纹并触发全量重验；
// 遍历/取戳失败（含目录不可达、文件不可读）返回 false，调用方退回直接全量校验，错误仍由
// validate 原样抛出（与缓存引入前同语义）。
bool packageStateFingerprint(const std::filesystem::path& root, std::string& out) {
    namespace fs = std::filesystem;
    try {
        std::vector<std::string> lines;
        std::error_code error;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::none, error), end;
             !error && it != end; it.increment(error)) {
            const auto relative = it->path().lexically_relative(root).generic_u8string();
            if (fs::is_symlink(it->symlink_status())) lines.push_back("L " + relative);
            else if (it->is_directory()) lines.push_back("D " + relative);
            else if (it->is_regular_file()) {
#ifndef _WIN32
                // stat 对无读权限文件照样成功；旧语义里 validate 会在 ifstream 读取处报错，
                // 故不可读必须让缓存让路（Windows 由 sourceMetadataKey 内 GENERIC_READ 句柄把关）。
                if (::access(it->path().c_str(), R_OK) != 0) return false;
#endif
                lines.push_back("F " + relative + " " + sourceMetadataKey(it->path().u8string()));
            }
            else lines.push_back("X " + relative);
        }
        if (error) return false;
        std::sort(lines.begin(), lines.end());
        out = root.generic_u8string();
        for (const auto& line : lines) { out += '\n'; out += line; }
        return true;
    } catch (...) { return false; }
}

// 进程级已校验包缓存：每个新 AISession（缩略图/批量/编辑器）构造都会 loadModelPackage，
// 未命中才全量 SHA-256（Mac 正式包实测每次校验需读 622MB），命中直接复用已校验包。
// 键、校验与指纹一律走 canonical 目录（软链写法在入口处收敛，缓存内只存 canonical
// 路径前缀，返回前按调用方写法重拼）；指纹取放与校验同在锁内，校验后复核目录未变才
// 入库——锁外不做决定性命中，锁内校验也让并发构造的两个 session 只重算一次。
struct PackageCache {
    std::mutex mutex;
    std::map<std::string, std::pair<std::string, ModelPackage>> entries;
};
PackageCache& packageCache() { static PackageCache cache; return cache; }

// 缓存条目内部只存 canonical 前缀；返回前按调用方本次传入的写法重拼相对部分。
ModelPackage rebasePackage(const ModelPackage& stored, const std::filesystem::path& canonical,
                           const std::filesystem::path& caller) {
    if (canonical == caller) return stored;
    auto re = [&](const std::string& value) {
        if (value.empty()) return value; // 未配置的可选路径保持空。
        const auto full = std::filesystem::u8path(value);
        return (caller / full.lexically_relative(canonical)).u8string();
    };
    auto out = stored;
    for (auto& path : out.paths) path = re(path);
    for (auto& path : out.coreMLPaths) path = re(path);
    out.blindRGBPath = re(out.blindRGBPath);
    out.blindRGBCoreMLPath = re(out.blindRGBCoreMLPath);
    out.anselCoarseBayerPath = re(out.anselCoarseBayerPath);
    out.anselCoarseXTransPath = re(out.anselCoarseXTransPath);
    out.anselFinePath = re(out.anselFinePath);
    out.anselCoarseBayerCoreMLPath = re(out.anselCoarseBayerCoreMLPath);
    out.anselCoarseXTransCoreMLPath = re(out.anselCoarseXTransCoreMLPath);
    out.anselFineCoreMLPath = re(out.anselFineCoreMLPath);
    return out;
}

std::string verifiedOnnxFile(const std::filesystem::path& root, const nlohmann::json& graph, const std::string& expectedName) {
    namespace fs = std::filesystem;
    if (graph.at("file") != expectedName || !graph.at("bytes").is_number_unsigned())
        throw std::invalid_argument("Invalid AI ONNX graph filename or size: " + expectedName);
    const auto file = root / expectedName;
    const auto bytes = graph.at("bytes").get<uint64_t>();
    if (bytes == 0 || bytes > 512 * 1024 * 1024 || fs::is_symlink(file) ||
        !fs::is_regular_file(file) || fs::file_size(file) != bytes || sha256File(file.u8string()) != graph.at("sha256"))
        throw std::invalid_argument("AI ONNX graph SHA-256/size mismatch: " + expectedName);
    return file.u8string();
}

void verifiedLicenseFile(const std::filesystem::path& root, const std::string& fileName, const char* expectedSha256) {
    namespace fs = std::filesystem;
    const auto file = root / fileName;
    if (fs::is_symlink(file) || !fs::is_regular_file(file) || sha256File(file.u8string()) != expectedSha256)
        throw std::invalid_argument("AI model license SHA-256 mismatch: " + fileName);
}

ModelPackage validateUnifiedV2Package(const std::filesystem::path& root, const std::filesystem::path& manifestPath,
                                      const nlohmann::json& manifest) {
    if (manifest.at("format_version") != 2 || manifest.at("model_id") != "rawlab-scheme1-v2")
        throw std::invalid_argument("Unsupported AI model v2 protocol");
    ModelPackage result;
    result.protocol = PackageProtocol::UnifiedV2;
    result.modelID = manifest.at("model_id");
    result.digest = sha256File(manifestPath.u8string());

    // 1. Ansel MSUNet Large FP16-480
    const auto& ansel = manifest.at("ansel");
    if (ansel.at("model_id") != "ansel-msunet-large-v1" ||
        ansel.at("source_revision") != anselSourceRevision ||
        ansel.at("weights_sha256") != anselWeightsSHA256 ||
        ansel.at("tile_size") != 480 || ansel.at("core") != 384 || ansel.at("halo") != 48 ||
        ansel.at("bayer_bin") != 4 || ansel.at("xtrans_bin") != 6 ||
        ansel.at("coarse_bayer_size") != 120 || ansel.at("coarse_xtrans_size") != 80 ||
        ansel.at("sigma_scale") != 1.0 ||
        ansel.at("fuse_scales") != nlohmann::json({16, 32, 64}) ||
        ansel.at("license_file") != "Ansel-LICENSE.txt" ||
        ansel.at("license_sha256") != anselLicenseSHA256)
        throw std::invalid_argument("Unsupported Ansel model protocol");
    verifiedLicenseFile(root, "Ansel-LICENSE.txt", anselLicenseSHA256);
    result.anselTileSize = 480;
    result.anselHalo = 48;
    result.anselBayerBin = 4;
    result.anselXTransBin = 6;
    result.anselCoarseBayerSize = 120;
    result.anselCoarseXTransSize = 80;
    result.anselSigmaScale = 1.0f;
    bool hasAnselGraph = false;
    if (ansel.contains("onnx")) {
        const auto& onnx = ansel.at("onnx");
        result.anselCoarseBayerPath = verifiedOnnxFile(root, onnx.at("coarse_bayer"), "ansel_coarse_bayer.onnx");
        result.anselCoarseXTransPath = verifiedOnnxFile(root, onnx.at("coarse_xtrans"), "ansel_coarse_xtrans.onnx");
        result.anselFinePath = verifiedOnnxFile(root, onnx.at("fine"), "ansel_fine.onnx");
        hasAnselGraph = true;
    }
    if (ansel.contains("coreml")) {
        const auto& ml = ansel.at("coreml");
        if (ml.at("format") != "mlmodelc" || ml.at("precision") != "float16")
            throw std::invalid_argument("Unsupported Ansel Core ML precision");
        result.anselCoarseBayerCoreMLPath = nativeModelPath(root, ml.at("coarse_bayer"), "ansel_coarse_bayer");
        result.anselCoarseXTransCoreMLPath = nativeModelPath(root, ml.at("coarse_xtrans"), "ansel_coarse_xtrans");
        result.anselFineCoreMLPath = nativeModelPath(root, ml.at("fine"), "ansel_fine");
        hasAnselGraph = true;
    }
    if (!hasAnselGraph) throw std::invalid_argument("Ansel section missing both ONNX and Core ML graphs");

    // 2. DualDn RAW-Only FP16-320
    const auto& dualdn = manifest.at("dualdn_raw");
    if (dualdn.at("model_id") != "dualdn-big-raw-only-v2" ||
        dualdn.at("source_revision") != dualdnSourceRevision ||
        dualdn.at("weights_sha256") != dualdnWeightsSHA256 ||
        dualdn.at("tile_size") != 320 || dualdn.at("core") != 256 || dualdn.at("halo") != 32 ||
        dualdn.at("packed_order") != nlohmann::json({"R", "G_top", "G_bottom", "B"}) ||
        dualdn.at("input_floor") != 1e-8 || dualdn.at("variance_floor") != 1e-7 ||
        dualdn.at("sigma_semantics") != "variance" ||
        dualdn.at("license_file") != "DualDn-LICENSE.txt" ||
        dualdn.at("license_sha256") != dualdnLicenseSHA256)
        throw std::invalid_argument("Unsupported DualDn RAW-only v2 protocol");
    verifiedLicenseFile(root, "DualDn-LICENSE.txt", dualdnLicenseSHA256);
    result.tileSize = 320;
    result.rawTileSize = 320;
    result.rawHalo = 32;
    bool hasRawGraph = false;
    if (dualdn.contains("onnx")) {
        result.paths[0] = verifiedOnnxFile(root, dualdn.at("onnx"), "raw.onnx");
        hasRawGraph = true;
    }
    if (dualdn.contains("coreml")) {
        const auto& ml = dualdn.at("coreml");
        if (ml.at("format") != "mlmodelc" || ml.at("precision") != "float16")
            throw std::invalid_argument("Unsupported DualDn Core ML precision");
        result.coreMLPaths[0] = nativeModelPath(root, ml, "raw");
        hasRawGraph = true;
    }
    if (!hasRawGraph) throw std::invalid_argument("DualDn RAW section missing both ONNX and Core ML graphs");

    // 3. NAFNet-SIDD-width32 FP16-512 (Scene RGB / Non-CFA)
    const auto& blind = manifest.at("blind_rgb");
    if (blind.at("model_id") != "nafnet-sidd-w32-v2" ||
        blind.at("protocol") != "rawlab-scene-rgb-v2" ||
        blind.at("weights_sha256") != nafnetWeightsSHA256 ||
        blind.at("tile_size") != 512 || blind.at("core") != 448 || blind.at("halo") != 32 ||
        blind.at("input") != "encoded_rgb" || blind.at("output") != "denoised_rgb" ||
        blind.at("license_file") != "NAFNet-LICENSE.txt" ||
        blind.at("license_sha256") != nafnetLicenseSHA256)
        throw std::invalid_argument("Unsupported NAFNet scene RGB v2 protocol");
    verifiedLicenseFile(root, "NAFNet-LICENSE.txt", nafnetLicenseSHA256);
    result.blindRGBTileSize = 512;
    result.blindRGBHalo = 32;
    bool hasBlindGraph = false;
    if (blind.contains("onnx")) {
        result.blindRGBPath = verifiedOnnxFile(root, blind.at("onnx"), "blind_rgb.onnx");
        hasBlindGraph = true;
    }
    if (blind.contains("coreml")) {
        const auto& ml = blind.at("coreml");
        if (ml.at("format") != "mlmodelc" || ml.at("precision") != "float16")
            throw std::invalid_argument("Unsupported NAFNet Core ML precision");
        result.blindRGBCoreMLPath = nativeModelPath(root, ml, "blind_rgb");
        hasBlindGraph = true;
    }
    if (!hasBlindGraph) throw std::invalid_argument("Scene RGB section missing both ONNX and Core ML graphs");

    return result;
}
}

static ModelPackage validateModelPackage(const std::string& directory) {
    packageValidations.fetch_add(1, std::memory_order_relaxed);
    const auto root = std::filesystem::u8path(directory);
    const auto path = root / "manifest.json";
    if (!std::filesystem::is_regular_file(path) || std::filesystem::file_size(path) > 65536)
        throw std::invalid_argument("Missing or oversized DualDn manifest");
    std::ifstream input(path);
    const auto manifest = nlohmann::json::parse(input);
    if (manifest.value("protocol", std::string()) == "rawlab-ai-denoise-v2") {
        return validateUnifiedV2Package(root, path, manifest);
    }
    const nlohmann::json isp = {{"demosaic", "AHD"}, {"gamma", "Rec709"},
                               {"reference", "D65"}, {"alpha", 0}, {"bgu", false}};
    if (manifest.at("format_version") != 1 || manifest.at("protocol") != "rawlab-dualdn-v1" ||
        manifest.at("model_id") != "dualdn-big-restormer-v1" ||
        manifest.at("source_revision") != dualdnSourceRevision || manifest.at("weights_sha256") != dualdnWeightsSHA256 ||
        manifest.at("tile_size") != 640 || manifest.at("production_geometry") != true ||
        manifest.at("raw_core") != 384 || manifest.at("raw_halo") != 128 ||
        manifest.at("rgb_core") != 512 || manifest.at("rgb_halo") != 64 ||
        manifest.at("packed_order") != nlohmann::json({"R", "G_top", "G_bottom", "B"}) ||
        manifest.at("input_floor") != 1e-8 || manifest.at("variance_floor") != 1e-7 ||
        manifest.at("sigma_semantics") != "variance" || manifest.at("isp") != isp)
        throw std::invalid_argument("Unsupported DualDn model protocol");
    ModelPackage result;
    result.protocol = PackageProtocol::DualDnV1;
    result.modelID = manifest.at("model_id"); result.tileSize = 640;
    result.rawTileSize = 640; result.rawHalo = 128;
    result.blindRGBTileSize = 640; result.blindRGBHalo = 64;
    // 路径字符串供 UTF-8 接口读取，不能经过 Windows 本地代码页。
    result.digest = sha256File(path.u8string());
    const char* names[] = {"raw", "isp", "rgb"};
    for (size_t i = 0; i < 3; ++i) {
        const auto& graph = manifest.at("graphs").at(names[i]);
        const std::string name = std::string(names[i]) + ".onnx";
        if (graph.at("file") != name || !graph.at("bytes").is_number_unsigned())
            throw std::invalid_argument("Invalid DualDn graph filename or size");
        const auto file = root / name;
        const auto bytes = graph.at("bytes").get<uint64_t>();
        if (bytes == 0 || bytes > 512 * 1024 * 1024 || !std::filesystem::is_regular_file(file) ||
            std::filesystem::file_size(file) != bytes || sha256File(file.u8string()) != graph.at("sha256"))
            throw std::invalid_argument("DualDn graph SHA-256/size mismatch: " + name);
        result.paths[i] = file.u8string();
    }
    if (manifest.contains("coreml")) {
        const auto& native = manifest.at("coreml");
        if (native.at("format") != "mlmodelc" || native.at("precision") != "float32")
            throw std::invalid_argument("Unsupported Core ML model protocol");
        result.coreMLPaths[0] = nativeModelPath(root, native.at("raw"), "raw");
        result.coreMLPaths[1] = nativeModelPath(root, native.at("rgb"), "rgb");
    }
    if (manifest.contains("blind_rgb")) {
        const auto& graph = manifest.at("blind_rgb");
        if (graph.at("model_id") != "restormer-real-srgb-v1" || graph.at("protocol") != "rawlab-scene-rgb-v1" ||
            graph.at("source_revision") != restormerSourceRevision || graph.at("weights_sha256") != restormerWeightsSHA256 ||
            graph.at("tile_size") != 640 || graph.at("core") != 512 || graph.at("halo") != 64 ||
            graph.at("input") != "encoded_rgb" || graph.at("output") != "denoised_rgb" ||
            graph.at("file") != "blind_rgb.onnx" || !graph.at("bytes").is_number_unsigned() ||
            graph.at("license_file") != "Restormer-LICENSE.txt" || graph.at("license_sha256") != restormerLicenseSHA256)
            throw std::invalid_argument("Unsupported scene RGB model protocol");
        const auto file = root / "blind_rgb.onnx", license = root / "Restormer-LICENSE.txt";
        const auto bytes = graph.at("bytes").get<uint64_t>();
        if (bytes == 0 || bytes > 512 * 1024 * 1024 || std::filesystem::is_symlink(file) ||
            !std::filesystem::is_regular_file(file) || std::filesystem::file_size(file) != bytes ||
            sha256File(file.u8string()) != graph.at("sha256") || std::filesystem::is_symlink(license) ||
            !std::filesystem::is_regular_file(license) || sha256File(license.u8string()) != restormerLicenseSHA256)
            throw std::invalid_argument("Scene RGB model or license SHA-256/size mismatch");
        result.blindRGBPath = file.u8string();
        if (graph.contains("coreml")) {
            const auto& native = graph.at("coreml");
            if (native.at("precision") != "float32") throw std::invalid_argument("Unsupported scene RGB Core ML precision");
            result.blindRGBCoreMLPath = nativeModelPath(root, native, "blind_rgb");
        }
    }
    return result;
}

ModelPackage loadModelPackage(const std::string& directory) {
    std::error_code error;
    const auto canonical = std::filesystem::canonical(std::filesystem::u8path(directory), error);
    // canonical 失败（目录缺失/不可达）硬失败，不回退未规范化串；消息与原缺失语义一致。
    if (error) throw std::invalid_argument("Missing or oversized DualDn manifest");
    const auto caller = std::filesystem::u8path(directory);
    const auto canonicalDirectory = canonical.u8string();
    auto& cache = packageCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    std::string key;
    // 枚举异常只跳过缓存这一优化层；校验仍对 canonical 执行，错误语义与缓存引入前一致。
    if (!packageStateFingerprint(canonical, key))
        return rebasePackage(validateModelPackage(canonicalDirectory), canonical, caller);
    const auto entry = cache.entries.find(canonicalDirectory);
    if (entry != cache.entries.end() && entry->second.first == key)
        return rebasePackage(entry->second.second, canonical, caller);
    auto result = validateModelPackage(canonicalDirectory);
    std::string after; // 校验后复核：目录在校验期间变过就不入库，也不信任旧条目。
    if (packageStateFingerprint(canonical, after) && after == key) {
        cache.entries.insert_or_assign(canonicalDirectory, std::make_pair(std::move(key), std::move(result)));
        result = cache.entries.at(canonicalDirectory).second;
    } else cache.entries.erase(canonicalDirectory);
    return rebasePackage(result, canonical, caller);
}

std::uint64_t modelPackageValidationCount() {
    return packageValidations.load(std::memory_order_relaxed);
}
} // namespace sony2fuji::ai
