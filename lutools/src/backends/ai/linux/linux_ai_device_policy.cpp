#include "backends/ai/linux/linux_ai_device.h"

#include "backends/ai/model_package.h"
#include "base/gpu_software_filter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace sony2fuji::ai {
namespace {

using Json = nlohmann::json;

constexpr LinuxAiProvider kProviders[] = {
    {"webgpu", "WebGPU", 0u},
    {"migraphx", "MIGraphX", 0x1002u},
    {"openvino", "OpenVINO-GPU", 0x8086u},
    {"tensorrt", "TensorRT", 0x10deu},
    {"cuda", "CUDA", 0x10deu},
};

// Peaks in MiB on a Tesla T10 with ONNX Runtime 1.28.3 and its WebGPU plugin 0.2.1, from loading to the end of a run.
// saving: in a context without a buffer cache, measured beside the object decoder that starts such a context. Another run
// of a subject_mask network can take up to 900 MiB more; where that is missing, GpuNetwork loads it again instead. The
// other platforms use the numbers in subject_mask_plan.h and object_mask_session.cpp.
struct NetworkPeak {
    std::string_view network;
    int size;
    uint32_t normal, saving;
};
constexpr NetworkPeak kNetworkPeaks[] = {
    {"subject_mask", 512, 916, 853},
    {"subject_mask", 768, 1832, 1270},
    {"subject_mask", 1024, 2683, 1881},
    {"object_encoder", 1024, 1686, 1267},
    {"object_decoder", 1024, 108, 152},
    {"raw", 320, 3002, 2580},
    {"blind_rgb", 512, 628, 1117},
    {"ansel_coarse_bayer", 120, 36, 40},
    {"ansel_coarse_xtrans", 80, 24, 24},
    {"ansel_fine", 480, 354, 359},
};
// The same run differs by up to 25 MiB, and the driver keeps some memory for itself.
constexpr uint32_t kReserveMebibytes = 64;

std::string hexLower(uint64_t value) {
    std::ostringstream out;
    out << std::hex << value;
    return out.str();
}

std::string trimAscii(std::string_view raw) {
    size_t start = 0;
    while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start]))) ++start;
    size_t end = raw.size();
    while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) --end;
    return std::string(raw.substr(start, end - start));
}

std::string readSmallTextFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) return {};
    std::string line;
    std::getline(in, line);
    return trimAscii(line);
}

bool parseHexOrDecU64(std::string_view text, uint64_t& out) noexcept {
    const std::string trimmed = trimAscii(text);
    if (trimmed.empty()) return false;
    try {
        size_t pos = 0;
        const int base = (trimmed.size() > 2 && trimmed[0] == '0' &&
                          (trimmed[1] == 'x' || trimmed[1] == 'X')) ? 16 : 10;
        const uint64_t val = std::stoull(trimmed, &pos, base);
        if (pos != trimmed.size()) return false;
        out = val;
        return true;
    } catch (...) {
        return false;
    }
}

std::string vendorLabel(uint32_t vendorId) {
    switch (vendorId) {
    case 0x10deu: return "NVIDIA";
    case 0x1002u: return "AMD";
    case 0x8086u: return "Intel";
    default: return "GPU";
    }
}

bool isLikelyIntegratedGpu(uint32_t vendorId, std::string_view pciSlot, uint64_t vramBytes) noexcept {
    if (vendorId == 0x8086u) {
        // Intel integrated graphics sits on root bus 0000:00:02.0; discrete Arc sits on secondary PCIe buses.
        if (pciSlot.rfind("0000:00:", 0) == 0) return true;
        return vramBytes > 0u && vramBytes <= 512ull * 1024ull * 1024ull;
    }
    if (vendorId == 0x1002u) {
        return vramBytes > 0u && vramBytes <= 1024ull * 1024ull * 1024ull;
    }
    return false;
}

std::string driverNameFromSymlink(const std::filesystem::path& devDir) {
    std::error_code ec;
    const auto linkTarget = std::filesystem::read_symlink(devDir / "driver", ec);
    if (ec || linkTarget.empty()) return {};
    return linkTarget.filename().string();
}

uint64_t readAmdVramBytes(const std::filesystem::path& devDir) {
    uint64_t bytes = 0;
    if (parseHexOrDecU64(readSmallTextFile(devDir / "mem_info_vram_total"), bytes)) {
        return bytes;
    }
    std::error_code ec;
    const auto drmDir = devDir / "drm";
    if (!std::filesystem::is_directory(drmDir, ec)) return 0;
    for (const auto& entry : std::filesystem::directory_iterator(drmDir, ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0) continue;
        if (parseHexOrDecU64(readSmallTextFile(entry.path() / "device" / "mem_info_vram_total"), bytes)) {
            return bytes;
        }
    }
    return 0;
}

const LinuxPciGpuInfo* matchPciGpu(
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const LinuxEpDeviceInfo& ep) {
    const std::string epSlot = normalizeLinuxPciSlot(ep.pciBusId);
    if (!epSlot.empty()) {
        for (const auto& pci : pciGpus) {
            if (normalizeLinuxPciSlot(pci.pciSlot) == epSlot) return &pci;
        }
    }
    if (ep.vendorId != 0u && ep.deviceId != 0u) {
        const LinuxPciGpuInfo* uniqueMatch = nullptr;
        for (const auto& pci : pciGpus) {
            if (pci.vendor == ep.vendorId && pci.device == ep.deviceId) {
                if (uniqueMatch != nullptr) return nullptr;  // Ambiguous: multiple identical GPUs without PCI slot.
                uniqueMatch = &pci;
            }
        }
        if (uniqueMatch != nullptr) return uniqueMatch;
    }
    return nullptr;
}

Json linuxAdapterToJSON(const DirectMLAdapter& value) {
    return {
        {"id", value.id},
        {"name", value.name},
        {"index", value.index},
        {"luid", value.luid},
        {"provider", value.provider},
        {"vendor_id", value.vendor},
        {"device_id", value.device},
        {"driver_version", value.driverVersion},
        {"dedicated_memory_bytes", value.dedicatedMemory},
        {"shared_memory_bytes", value.sharedMemory},
        {"memory_budget_bytes", value.memoryBudget},
        {"memory_usage_bytes", value.memoryUsage},
        {"integrated", value.integrated},
        {"available", value.available},
        {"error", value.error}
    };
}

}  // namespace

bool isHardwareLinuxGpu(
    uint32_t vendorId,
    uint32_t deviceId,
    std::string_view driverName,
    std::string_view deviceName) noexcept {
    (void)deviceId;
    try {
        if (vendorId != 0u && sony2fuji::isVirtualLinuxGpuPciVendor(vendorId)) return false;
        if (sony2fuji::isSoftwareLinuxGpuDriverName(driverName)) return false;
        if (sony2fuji::isSoftwareGpuRendererName(deviceName)) return false;
        return true;
    } catch (...) {
        return false;
    }
}

const LinuxAiProvider* findLinuxAiProvider(std::string_view epName) {
    const std::string lower = sony2fuji::asciiLowerString(epName);
    for (const auto& provider : kProviders) {
        if (lower.find(provider.token) != std::string::npos) return &provider;
    }
    return nullptr;
}

uint64_t linuxAiNeededBytes(std::string_view network, int size, bool savingContext) {
    for (const NetworkPeak& peak : kNetworkPeaks) {
        if (peak.network == network && peak.size == size)
            return uint64_t((savingContext ? peak.saving : peak.normal) + kReserveMebibytes) << 20;
    }
    return 0;
}

std::string normalizeLinuxPciSlot(std::string_view rawSlot) {
    std::string s = sony2fuji::asciiLowerString(trimAscii(rawSlot));
    if (s.empty()) return {};
    // Accept "01:00.0" and canonicalize to "0000:01:00.0".
    const size_t firstColon = s.find(':');
    if (firstColon == 2u && s.find(':', firstColon + 1u) == std::string::npos) {
        s = "0000:" + s;
    }
    return s;
}

std::string linuxAiDeviceId(const LinuxPciGpuInfo& pci) {
    const std::string slot = normalizeLinuxPciSlot(pci.pciSlot);
    const std::string material = slot + "|" + hexLower(pci.vendor) + ":" + hexLower(pci.device) +
                                 ":" + hexLower(pci.subVendor) + ":" + hexLower(pci.subDevice);
    return "pci:" + sha256Bytes(material.data(), material.size());
}

std::string linuxEpFallbackDeviceId(const LinuxEpDeviceInfo& ep) {
    const std::string slot = normalizeLinuxPciSlot(ep.pciBusId);
    const std::string material = ep.epName + "|" + hexLower(ep.vendorId) + ":" +
                                 hexLower(ep.deviceId) + "|" + slot + "|" + ep.deviceName;
    return "ep:" + sha256Bytes(material.data(), material.size());
}

std::vector<LinuxPciGpuInfo> scanLinuxPciGpus(
    const std::filesystem::path& pciDevicesRoot,
    const std::filesystem::path& moduleRoot) {
    namespace fs = std::filesystem;
    std::vector<LinuxPciGpuInfo> result;
    std::error_code ec;
    if (!fs::is_directory(pciDevicesRoot, ec)) return result;

    std::vector<fs::path> entries;
    for (const auto& entry : fs::directory_iterator(pciDevicesRoot, ec)) {
        if (ec) break;
        entries.push_back(entry.path());
    }
    std::sort(entries.begin(), entries.end());

    for (const auto& devDir : entries) {
        uint64_t pciClass = 0;
        if (!parseHexOrDecU64(readSmallTextFile(devDir / "class"), pciClass)) continue;
        // Every display subclass counts: laptop and secondary GPUs often report 0x0302 (3D) or 0x0380 (other), and
        // a card missing here would make another one look like the only candidate.
        if (((pciClass >> 16) & 0xffu) != 0x03u) continue;

        uint64_t vendor = 0, device = 0, subVendor = 0, subDevice = 0;
        if (!parseHexOrDecU64(readSmallTextFile(devDir / "vendor"), vendor) ||
            !parseHexOrDecU64(readSmallTextFile(devDir / "device"), device)) {
            continue;
        }
        parseHexOrDecU64(readSmallTextFile(devDir / "subsystem_vendor"), subVendor);
        parseHexOrDecU64(readSmallTextFile(devDir / "subsystem_device"), subDevice);

        const std::string driverName = driverNameFromSymlink(devDir);
        if (!isHardwareLinuxGpu(static_cast<uint32_t>(vendor), static_cast<uint32_t>(device), driverName, "")) {
            continue;
        }

        LinuxPciGpuInfo info;
        info.pciSlot = normalizeLinuxPciSlot(devDir.filename().string());
        info.pciClass = static_cast<uint32_t>(pciClass);
        info.vendor = static_cast<uint32_t>(vendor);
        info.device = static_cast<uint32_t>(device);
        info.subVendor = static_cast<uint32_t>(subVendor);
        info.subDevice = static_cast<uint32_t>(subDevice);
        info.driverName = driverName;
        if (!driverName.empty()) {
            info.driverVersion = readSmallTextFile(moduleRoot / driverName / "version");
            if (info.driverVersion.empty()) info.driverVersion = driverName;
        }
        info.vramBytes = readAmdVramBytes(devDir);
        info.integrated = isLikelyIntegratedGpu(info.vendor, info.pciSlot, info.vramBytes);
        result.push_back(std::move(info));
    }
    return result;
}

std::string linuxAiBindingError(
    const LinuxAiProvider& provider,
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const std::vector<LinuxVulkanDeviceInfo>& vulkanDevices,
    uint32_t vendorId,
    uint32_t deviceId) {
    const std::string name(provider.name);
    const auto sameModel = std::count_if(pciGpus.begin(), pciGpus.end(),
        [&](const LinuxPciGpuInfo& pci) { return pci.vendor == vendorId && pci.device == deviceId; });
    if (sameModel == 0) return "This GPU is no longer present";
    if (provider.vendorId != 0u) {
        if (vendorId != provider.vendorId) return name + " does not support this GPU";
        const auto sameVendor = std::count_if(pciGpus.begin(), pciGpus.end(),
            [&](const LinuxPciGpuInfo& pci) { return pci.vendor == provider.vendorId; });
        if (sameVendor == 1) return {};
        return name + " cannot be bound to one GPU while several " + vendorLabel(provider.vendorId) +
               " GPUs are present";
    }
    if (sameModel > 1) return name + " cannot tell several GPUs of the same model apart";
    const auto hardwareCount = std::count_if(vulkanDevices.begin(), vulkanDevices.end(),
        [](const LinuxVulkanDeviceInfo& device) { return device.hardware; });
    if (hardwareCount == 0) return "No hardware Vulkan driver is available for " + name;
    if (hardwareCount > 1) {
        return name + " cannot be bound to one GPU while several Vulkan GPUs are visible; "
               "limit the Vulkan loader to a single driver (VK_LOADER_DRIVERS_SELECT)";
    }
    if (vulkanDevices.size() != 1u) {
        return "A software Vulkan driver is visible next to the GPU; "
               "hide it from the Vulkan loader (VK_LOADER_DRIVERS_DISABLE=*lvp*)";
    }
    const auto& only = vulkanDevices.front();
    if (only.vendorId != vendorId || only.deviceId != deviceId) {
        return "The only Vulkan GPU is not the selected GPU; install a Vulkan driver for the selected GPU";
    }
    return {};
}

void addVulkanDetails(LinuxEpDeviceInfo& ep, const std::vector<LinuxVulkanDeviceInfo>& vulkanDevices) {
    // The Vulkan driver, not the kernel module, compiles the shaders, so its version belongs to the results.
    for (const auto& device : vulkanDevices) {
        if (device.vendorId != ep.vendorId || device.deviceId != ep.deviceId) continue;
        ep.driverVersion = std::to_string(device.driverVersion);
        if (device.discrete) ep.dedicatedMemoryBytes = device.localMemoryBytes;
        if (ep.deviceName.empty()) ep.deviceName = device.deviceName;
    }
}

std::string linuxAiProviderBuild(const LinuxEpDeviceInfo& ep) {
    // The file name only: this string is written to diagnostics, and the directory can contain the user's name.
    return ep.epName + "|" + ep.epVersion + "|" + std::filesystem::path(ep.libraryPath).filename().string() + "|" +
           ep.libraryStamp;
}

bool linuxAiEpMatchesAdapter(const LinuxEpDeviceInfo& ep, const DirectMLAdapter& adapter) {
    if (ep.hardwareType != 1 || linuxAiProviderBuild(ep) != adapter.providerBuild) return false;
    if (ep.vendorId != adapter.vendor || ep.deviceId != adapter.device) return false;
    const std::string slot = normalizeLinuxPciSlot(ep.pciBusId);
    return slot.empty() || adapter.luid.empty() || slot == adapter.luid;
}

std::vector<DirectMLAdapter> buildLinuxAiAdapters(
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const std::vector<LinuxEpDeviceInfo>& runtimeEps,
    const std::string& pluginProblems) {
    std::vector<DirectMLAdapter> adapters;
    std::vector<bool> pciClaimed(pciGpus.size(), false);

    for (const auto& ep : runtimeEps) {
        // Strictly reject non-GPU hardware devices (CPU / NPU) and software renderers (e.g. lavapipe).
        if (ep.hardwareType != 1) continue;
        const LinuxAiProvider* provider = findLinuxAiProvider(ep.epName);
        if (provider == nullptr) continue;

        const LinuxPciGpuInfo* matchedPci = matchPciGpu(pciGpus, ep);
        const uint32_t vendor = ep.vendorId != 0u ? ep.vendorId : (matchedPci ? matchedPci->vendor : 0u);
        const uint32_t device = ep.deviceId != 0u ? ep.deviceId : (matchedPci ? matchedPci->device : 0u);
        const std::string driver = matchedPci ? matchedPci->driverName : "";
        if (!isHardwareLinuxGpu(vendor, device, driver, ep.deviceName)) continue;

        DirectMLAdapter ad;
        ad.index = ep.providerDeviceIndex;
        ad.preference = static_cast<int>(provider - kProviders);
        ad.provider = std::string(provider->name);
        ad.providerBuild = linuxAiProviderBuild(ep);
        ad.vendor = vendor;
        ad.device = device;
        ad.luid = matchedPci ? matchedPci->pciSlot : normalizeLinuxPciSlot(ep.pciBusId);
        ad.id = matchedPci ? linuxAiDeviceId(*matchedPci) : linuxEpFallbackDeviceId(ep);
        ad.name = !ep.deviceName.empty()
            ? ep.deviceName
            : (vendorLabel(vendor) + " GPU (" + hexLower(vendor) + ":" + hexLower(device) + ")");
        ad.driverVersion = !ep.driverVersion.empty()
            ? ep.driverVersion
            : (matchedPci && !matchedPci->driverVersion.empty() ? matchedPci->driverVersion : ep.epVersion);
        ad.dedicatedMemory = ep.dedicatedMemoryBytes > 0u
            ? ep.dedicatedMemoryBytes
            : (matchedPci ? matchedPci->vramBytes : 0u);
        ad.integrated = ep.isDiscrete ? false : (matchedPci ? matchedPci->integrated : false);
        ad.available = ep.sessionProbePassed;
        ad.error = ep.sessionProbePassed
            ? std::string()
            : (!ep.probeError.empty() ? ep.probeError : "Hardware GPU execution provider session probe failed");
        ad.identity = linuxAiAdapterIdentity(ad);

        if (matchedPci != nullptr) {
            const size_t pciIdx = static_cast<size_t>(matchedPci - pciGpus.data());
            pciClaimed[pciIdx] = true;
            // If multiple EPs bind to the same physical PCI GPU, keep the highest-preference available EP
            // so the stable pci:<sha256> ID remains unambiguous.
            auto existing = std::find_if(adapters.begin(), adapters.end(), [&](const DirectMLAdapter& cur) {
                return cur.id == ad.id;
            });
            if (existing != adapters.end()) {
                const bool adBetter = (ad.available && !existing->available) ||
                                      (ad.available == existing->available && ad.preference < existing->preference);
                if (adBetter) *existing = std::move(ad);
                continue;
            }
        }
        adapters.push_back(std::move(ad));
    }

    // List unclaimed hardware PCI GPUs as unavailable so UI/diagnostics explain why AI cannot run on them.
    for (size_t i = 0; i < pciGpus.size(); ++i) {
        if (pciClaimed[i]) continue;
        const auto& pci = pciGpus[i];
        DirectMLAdapter ad;
        ad.index = -1;
        ad.preference = 99;
        ad.id = linuxAiDeviceId(pci);
        ad.luid = pci.pciSlot;
        ad.vendor = pci.vendor;
        ad.device = pci.device;
        ad.name = vendorLabel(pci.vendor) + " GPU (" + hexLower(pci.vendor) + ":" + hexLower(pci.device) + ")";
        ad.driverVersion = pci.driverVersion;
        ad.dedicatedMemory = pci.vramBytes;
        ad.integrated = pci.integrated;
        ad.available = false;
        ad.error = "No compatible ONNX Runtime hardware GPU execution provider is available for this GPU; "
                   "restart RawLab if the GPU was connected after it started";
        ad.identity = linuxAiAdapterIdentity(ad);
        adapters.push_back(std::move(ad));
    }

    if (!pluginProblems.empty()) {
        for (auto& adapter : adapters) {
            if (!adapter.available) adapter.error += " (" + pluginProblems + ")";
        }
    }
    return adapters;
}

DirectMLAdapter selectLinuxAiAdapter(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& requestedID) {
    const DirectMLAdapter* selected = nullptr;
    auto rank = [](const DirectMLAdapter& adapter) {
        return std::make_tuple(
            adapter.integrated,
            adapter.preference < 0 ? std::numeric_limits<int>::max() : adapter.preference,
            std::numeric_limits<uint64_t>::max() - adapter.dedicatedMemory,
            adapter.luid);
    };
    for (const auto& adapter : adapters) {
        if (!requestedID.empty()) {
            if (adapter.id != requestedID) continue;
            if (selected) {
                throw std::runtime_error("The selected AI GPU identity is ambiguous; choose Auto in Settings");
            }
            selected = &adapter;
        } else if (adapter.available && (!selected || rank(adapter) < rank(*selected))) {
            selected = &adapter;
        }
    }
    if (selected && selected->available) return *selected;
    if (selected) throw std::runtime_error("The selected AI GPU is unavailable: " + selected->error);
    if (!requestedID.empty()) {
        throw std::runtime_error("The selected AI GPU is missing; choose an available GPU or Auto in Settings");
    }
    std::string message = "Linux AI denoising requires a hardware GPU execution provider; "
                          "CPU neural inference is not supported";
    for (const auto& adapter : adapters) message += "; " + adapter.name + ": " + adapter.error;
    throw std::runtime_error(message);
}

std::string linuxAiAdapterIdentity(const DirectMLAdapter& adapter) {
    return adapter.id + ":" + adapter.provider + ":" + adapter.luid + ":" +
           std::to_string(adapter.vendor) + ":" + std::to_string(adapter.device) + ":" +
           adapter.driverVersion + ":" + adapter.providerBuild;
}

std::string formatLinuxAiDevicesJSON(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& topLevelError) {
    Json result = {{"version", 1}, {"devices", Json::array()}, {"recommended_id", ""}, {"error", topLevelError}};
    for (const auto& adapter : adapters) {
        result["devices"].push_back(linuxAdapterToJSON(adapter));
    }
    if (topLevelError.empty()) {
        try {
            result["recommended_id"] = selectLinuxAiAdapter(adapters, {}).id;
        } catch (const std::exception& error) {
            result["error"] = error.what();
        }
    }
    return result.dump(-1, ' ', false, Json::error_handler_t::replace);
}

LinuxAiAdapterList::Answer LinuxAiAdapterList::get(
    const std::string& pciSnapshot, bool forceRefresh, const std::function<std::vector<DirectMLAdapter>()>& look) {
    Answer answer;
    const auto reuse = [&] {
        std::lock_guard<std::mutex> lock(listMutex_);
        // A list without a usable GPU is never reused: full VRAM or a driver restart must not disable AI until the
        // app restarts.
        if (forceRefresh || pciSnapshot != pciSnapshot_ ||
            std::none_of(adapters_.begin(), adapters_.end(), [](const auto& adapter) { return adapter.available; })) {
            return false;
        }
        answer.adapters = adapters_;
        return true;
    };
    if (reuse()) return answer;
    std::lock_guard<std::mutex> looking(lookMutex_);
    if (reuse()) return answer;  // Another caller looked while this one waited.
    answer = {look(), true};
    std::lock_guard<std::mutex> lock(listMutex_);
    adapters_ = answer.adapters;
    pciSnapshot_ = pciSnapshot;
    return answer;
}

bool isLinuxGpuProducerName(std::string_view producer) noexcept {
    return std::any_of(std::begin(kProviders), std::end(kProviders),
        [&](const LinuxAiProvider& provider) { return provider.name == producer; });
}

bool isLinuxAiOutOfMemoryMessage(const std::string& message) {
    const std::string lower = sony2fuji::asciiLowerString(message);
    static constexpr const char* kPatterns[] = {
        "out of memory",
        "out_of_memory",
        "out-of-memory",
        "insufficient memory",
        "not enough memory",
        "bad_alloc",
        "cudaerrormemoryallocation",
        "cublas_status_alloc_failed",
        "cudnn_status_alloc_failed",
        "vk_error_out_of_device_memory",
        "vk_error_out_of_host_memory",
        "hiperroroutofmemory",
        "failed to allocate"
    };
    for (const char* pat : kPatterns) {
        if (lower.find(pat) != std::string::npos) return true;
    }
    return false;
}

std::string enrichLinuxAiMemoryError(
    const std::string& baseMessage,
    bool suggestFastMode,
    uint64_t budgetBytes,
    uint64_t usageBytes) {
    if (!isLinuxAiOutOfMemoryMessage(baseMessage)) return baseMessage;
    std::ostringstream out;
    out << baseMessage;
    if (budgetBytes > 0u) {
        const uint64_t budgetMB = budgetBytes / (1024ull * 1024ull);
        const uint64_t usageMB = usageBytes / (1024ull * 1024ull);
        const uint64_t availMB = budgetBytes > usageBytes ? (budgetBytes - usageBytes) / (1024ull * 1024ull) : 0ull;
        out << " [GPU VRAM: " << usageMB << " MB used / " << budgetMB
            << " MB budget, " << availMB << " MB available]";
    }
    if (suggestFastMode) {
        out << " (Try switching AI Denoise mode from Quality to Fast to reduce GPU VRAM usage.)";
    }
    return out.str();
}

}  // namespace sony2fuji::ai
