#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/linux/linux_ai_probe.h"

#include "backends/ai/ai_diagnostics.h"
#include "backends/ai/onnx_graph.h"
#include "base/gpu_software_filter.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

#if defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
#include <sys/stat.h>
#endif

namespace sony2fuji::ai {

#if defined(__linux__) && !defined(__ANDROID__)
namespace {

constexpr uint32_t kVkApiVersion1_1 = (1u << 22) | (1u << 12);
constexpr uint32_t kVkStructureTypeApplicationInfo = 0u;
constexpr uint32_t kVkStructureTypeInstanceCreateInfo = 1u;
constexpr uint32_t kVkPhysicalDeviceTypeIntegratedGpu = 1u;
constexpr uint32_t kVkPhysicalDeviceTypeDiscreteGpu = 2u;

struct VkApplicationInfoMinimal {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceCreateInfoMinimal {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    const VkApplicationInfoMinimal* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct alignas(8) VkPhysicalDevicePropertiesMinimal {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint8_t tailPadding[2048];  // Generous padding covering VkPhysicalDeviceLimits + SparseProperties.
};

std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices() {
    std::vector<LinuxVulkanDeviceInfo> out;
    void* lib = ::dlopen("libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) return out;
    struct LibGuard {
        void* handle;
        ~LibGuard() { if (handle) ::dlclose(handle); }
    } guard{lib};

    using FnCreateInstance = int32_t (*)(const VkInstanceCreateInfoMinimal*, const void*, void**);
    using FnDestroyInstance = void (*)(void*, const void*);
    using FnEnumPhys = int32_t (*)(void*, uint32_t*, void**);
    using FnGetProps = void (*)(void*, VkPhysicalDevicePropertiesMinimal*);

    auto createInst = reinterpret_cast<FnCreateInstance>(::dlsym(lib, "vkCreateInstance"));
    auto destroyInst = reinterpret_cast<FnDestroyInstance>(::dlsym(lib, "vkDestroyInstance"));
    auto enumPhys = reinterpret_cast<FnEnumPhys>(::dlsym(lib, "vkEnumeratePhysicalDevices"));
    auto getProps = reinterpret_cast<FnGetProps>(::dlsym(lib, "vkGetPhysicalDeviceProperties"));
    if (!createInst || !destroyInst || !enumPhys || !getProps) return out;

    VkApplicationInfoMinimal app{};
    app.sType = kVkStructureTypeApplicationInfo;
    app.pApplicationName = "rawlab-ai-probe";
    app.apiVersion = kVkApiVersion1_1;
    VkInstanceCreateInfoMinimal ci{};
    ci.sType = kVkStructureTypeInstanceCreateInfo;
    ci.pApplicationInfo = &app;

    void* instance = nullptr;
    if (createInst(&ci, nullptr, &instance) != 0 || !instance) return out;
    struct InstGuard {
        void* inst;
        FnDestroyInstance fn;
        ~InstGuard() { if (inst && fn) fn(inst, nullptr); }
    } instGuard{instance, destroyInst};

    uint32_t count = 0;
    if (enumPhys(instance, &count, nullptr) != 0 || count == 0u || count > 32u) return out;
    std::vector<void*> devices(count, nullptr);
    if (enumPhys(instance, &count, devices.data()) != 0) return out;

    for (uint32_t i = 0; i < count; ++i) {
        if (!devices[i]) continue;
        VkPhysicalDevicePropertiesMinimal props{};
        getProps(devices[i], &props);
        props.deviceName[255] = '\0';
        const bool gpuType = props.deviceType == kVkPhysicalDeviceTypeDiscreteGpu ||
                             props.deviceType == kVkPhysicalDeviceTypeIntegratedGpu;
        LinuxVulkanDeviceInfo gpu;
        gpu.vendorId = props.vendorID;
        gpu.deviceId = props.deviceID;
        gpu.driverVersion = props.driverVersion;
        gpu.deviceName = props.deviceName;
        gpu.hardware = gpuType && isHardwareLinuxGpu(props.vendorID, props.deviceID, "", gpu.deviceName);
        gpu.discrete = props.deviceType == kVkPhysicalDeviceTypeDiscreteGpu;
        out.push_back(std::move(gpu));
    }
    return out;
}

// Plugins are code: accept only an absolute path to a regular file that not everyone can write.
// Returns the file's size and time, or an empty string when it is refused.
std::string pluginLibraryStamp(const std::filesystem::path& path) {
    struct stat sb{};
    if (!path.is_absolute() || ::lstat(path.c_str(), &sb) != 0 || !S_ISREG(sb.st_mode) ||
        (sb.st_mode & S_IWOTH) != 0) {
        return {};
    }
    return std::to_string(sb.st_size) + "@" + std::to_string(sb.st_mtim.tv_sec) + "." +
           std::to_string(sb.st_mtim.tv_nsec);
}

std::filesystem::path currentModuleDirectory() {
    Dl_info info{};
    if (::dladdr(reinterpret_cast<const void*>(&currentModuleDirectory), &info) != 0 &&
        info.dli_fname != nullptr && *info.dli_fname != '\0') {
        std::error_code ec;
        const auto canon = std::filesystem::canonical(std::filesystem::path(info.dli_fname), ec);
        if (!ec) return canon.parent_path();
        return std::filesystem::path(info.dli_fname).parent_path();
    }
    return {};
}

std::string firstMetaValue(
    const std::unordered_map<std::string, std::string>& meta,
    std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        auto it = meta.find(k);
        if (it != meta.end() && !it->second.empty()) return it->second;
    }
    return {};
}

bool isDiscreteFromMeta(const std::unordered_map<std::string, std::string>& meta) {
    const std::string val = sony2fuji::asciiLowerString(firstMetaValue(meta, {"Discrete", "discrete", "is_discrete", "device_type"}));
    return val == "1" || val == "true" || val == "discrete";
}

std::unordered_map<std::string, std::string> epOptionsFor(const std::string& provider) {
    if (provider == "CUDA") return {{"use_tf32", "0"}, {"cudnn_conv_algo_search", "HEURISTIC"}};
    if (provider == "WebGPU") return {{"preferredLayout", "NCHW"}};
    return {};
}

struct PluginRegistry {
    std::mutex mutex;
    std::map<std::string, std::string> loadedStamps;  // By library path. ONNX Runtime keeps the first load.
};

PluginRegistry& pluginRegistry() {
    static PluginRegistry registry;
    return registry;
}

std::vector<std::filesystem::path> pluginCandidates() {
    std::vector<std::filesystem::path> candidates;
    if (const char* configured = std::getenv("RAWLAB_ORT_EP_PLUGINS"); configured && *configured) {
        std::stringstream paths(configured);
        std::string item;
        while (std::getline(paths, item, ':')) {
            if (!item.empty()) candidates.emplace_back(item);
        }
    }
    const auto moduleDirectory = currentModuleDirectory();
    if (moduleDirectory.empty()) return candidates;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(moduleDirectory / "ort-plugins", ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.rfind("libonnxruntime_providers_", 0) == 0 && it->path().extension() == ".so" &&
            name != "libonnxruntime_providers_shared.so") {
            candidates.push_back(it->path());
        }
    }
    return candidates;
}

// Loads plugins that are not loaded yet and returns why any of them could not be used.
std::string registerPluginLibraries(Ort::Env& env) {
    auto& registry = pluginRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    std::string problems;
    for (const auto& path : pluginCandidates()) {
        const std::string key = path.string();
        if (registry.loadedStamps.count(key) != 0) continue;
        std::string problem;
        const std::string stamp = pluginLibraryStamp(path);
        if (stamp.empty()) {
            problem = "must be an absolute path to a regular file that is not world-writable";
        } else {
            try {
                env.RegisterExecutionProviderLibrary(path.stem().string().c_str(), key);
                registry.loadedStamps.emplace(key, stamp);
            } catch (const std::exception& e) {
                problem = e.what();
            }
        }
        if (!problem.empty()) problems += (problems.empty() ? "" : "; ") + path.filename().string() + ": " + problem;
    }
    return problems;
}

LinuxEpDeviceInfo describeEpDevice(const Ort::ConstEpDevice& epDev, const std::vector<LinuxVulkanDeviceInfo>& vulkan) {
    const auto hw = epDev.Device();
    const auto hwMeta = hw.Metadata().GetKeyValuePairs();
    const auto epMeta = epDev.EpMetadata().GetKeyValuePairs();
    LinuxEpDeviceInfo info;
    if (const char* name = epDev.EpName()) info.epName = name;
    if (const char* vendor = epDev.EpVendor()) info.epVendor = vendor;
    info.epVersion = firstMetaValue(epMeta, {"version"});
    info.libraryPath = firstMetaValue(epMeta, {"library_path"});
    {
        auto& registry = pluginRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        const auto stamp = registry.loadedStamps.find(info.libraryPath);
        if (stamp != registry.loadedStamps.end()) info.libraryStamp = stamp->second;
    }
    info.hardwareType = static_cast<int>(hw.Type());
    info.vendorId = hw.VendorId();
    info.deviceId = hw.DeviceId();
    info.deviceName = firstMetaValue(hwMeta, {"name", "device_name", "description"});
    info.pciBusId = normalizeLinuxPciSlot(firstMetaValue(hwMeta, {"pci_bus_id", "pci_slot", "bus_id", "luid"}));
    info.driverVersion = firstMetaValue(hwMeta, {"driver_version"});
    info.isDiscrete = isDiscreteFromMeta(hwMeta);
    const auto* provider = findLinuxAiProvider(info.epName);
    if (provider && provider->vendorId == 0u) {
        // The Vulkan driver, not the kernel module, compiles the shaders, so its version belongs to the results.
        for (const auto& device : vulkan) {
            if (device.vendorId != info.vendorId || device.deviceId != info.deviceId) continue;
            info.driverVersion = std::to_string(device.driverVersion);
            if (info.deviceName.empty()) info.deviceName = device.deviceName;
        }
    }
    return info;
}

void configureGpuOnly(Ort::Env& env, Ort::SessionOptions& options, const Ort::ConstEpDevice& epDev,
                      const std::string& provider) {
    options.DisableMemPattern().DisableCpuMemArena().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
    options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
    std::vector<Ort::ConstEpDevice> single;
    single.push_back(epDev);
    options.AppendExecutionProvider_V2(env, single, epOptionsFor(provider));
}

std::vector<LinuxEpDeviceInfo> collectRuntimeEpDevices(Ort::Env& env, const std::vector<LinuxPciGpuInfo>& pciGpus) {
    const auto vulkan = probeVulkanDevices();
    std::vector<LinuxEpDeviceInfo> result;
    for (const auto& epDev : env.GetEpDevices()) {
        auto info = describeEpDevice(epDev, vulkan);
        const auto* provider = findLinuxAiProvider(info.epName);
        if (info.hardwareType != 1 || provider == nullptr ||
            !isHardwareLinuxGpu(info.vendorId, info.deviceId, "", info.deviceName)) {
            continue;
        }
        info.providerDeviceIndex = static_cast<int>(result.size());
        info.probeError = linuxAiBindingError(*provider, pciGpus, vulkan, info.vendorId, info.deviceId);
        if (info.probeError.empty()) {
            try {
                Ort::SessionOptions options;
                configureGpuOnly(env, options, epDev, std::string(provider->name));
                runLinuxAiProbe(env, options);
                info.sessionProbePassed = true;
            } catch (const std::exception& e) {
                info.probeError = e.what();
            }
        }
        result.push_back(std::move(info));
    }
    return result;
}

std::string pciSnapshot(const std::vector<LinuxPciGpuInfo>& pciGpus) {
    std::string snapshot;
    for (const auto& pci : pciGpus) snapshot += linuxAiDeviceId(pci) + "|" + pci.driverName + "|" + pci.driverVersion + ";";
    return snapshot;
}

struct LinuxAdapterCache {
    std::mutex mutex;
    std::string pciSnapshot;
    std::vector<DirectMLAdapter> adapters;
};

LinuxAdapterCache& adapterCache() {
    static LinuxAdapterCache cache;
    return cache;
}

struct AdapterList {
    std::vector<DirectMLAdapter> adapters;
    bool fresh = false;
};

AdapterList enumerateAdapters(bool forceRefresh) {
    auto& cache = adapterCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto pciGpus = scanLinuxPciGpus();
    const auto snapshot = pciSnapshot(pciGpus);
    // A list without a usable GPU is never reused: full VRAM or a driver restart must not disable AI until the
    // app restarts.
    const bool reusable = snapshot == cache.pciSnapshot &&
        std::any_of(cache.adapters.begin(), cache.adapters.end(), [](const auto& adapter) { return adapter.available; });
    if (!forceRefresh && reusable) return {cache.adapters, false};
    auto& env = sharedOrtEnvironment();
    const auto problems = registerPluginLibraries(env);
    cache.adapters = buildLinuxAiAdapters(pciGpus, collectRuntimeEpDevices(env, pciGpus), problems);
    cache.pciSnapshot = snapshot;
    return {cache.adapters, true};
}

}  // namespace

std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool forceRefresh) {
    return enumerateAdapters(forceRefresh).adapters;
}

DirectMLAdapter findLinuxAiAdapter(const std::string& requestedID, bool forceRefresh) {
    auto current = enumerateAdapters(forceRefresh);
    const bool requestedUnavailable = !requestedID.empty() &&
        std::none_of(current.adapters.begin(), current.adapters.end(),
            [&](const auto& adapter) { return adapter.id == requestedID && adapter.available; });
    if (requestedUnavailable && !current.fresh) current = enumerateAdapters(true);
    return selectLinuxAiAdapter(current.adapters, requestedID);
}

bool linuxAiHardwareAvailable(bool forceRefresh) {
    try {
        (void)findLinuxAiAdapter({}, forceRefresh);
        return true;
    } catch (...) {
        return false;
    }
}

std::string linuxAiDevicesJSON(bool forceRefresh) {
    try {
        return formatLinuxAiDevicesJSON(enumerateLinuxAiAdapters(forceRefresh));
    } catch (const std::exception& error) {
        return formatLinuxAiDevicesJSON({}, error.what());
    }
}

std::string linuxAiRuntimeVersion(const DirectMLAdapter* adapter) {
    // v2: results cached by v1 can come from an empty input.
    std::string identity = "linux-gpu-v2";
    if (adapter) return identity + ":" + linuxAiAdapterIdentity(*adapter);
    try {
        return identity + ":" + linuxAiAdapterIdentity(findLinuxAiAdapter());
    } catch (const std::runtime_error&) {
        return identity + ":unavailable";
    }
}

void appendLinuxAiExecutionProvider(
    Ort::Env& env,
    Ort::SessionOptions& options,
    const DirectMLAdapter& adapter,
    AIDiagnostics* diagnostics) {
    const auto* provider = findLinuxAiProvider(adapter.provider);
    if (!adapter.available || provider == nullptr) {
        throw std::runtime_error("Selected Linux AI GPU adapter has no available hardware execution provider");
    }
    // The visible GPUs may have changed since enumeration, so the binding is proven again for every session.
    const auto vulkan = probeVulkanDevices();
    const auto bindingError =
        linuxAiBindingError(*provider, scanLinuxPciGpus(), vulkan, adapter.vendor, adapter.device);
    if (!bindingError.empty()) throw std::runtime_error(bindingError);

    std::vector<Ort::ConstEpDevice> matches;
    for (const auto& epDev : env.GetEpDevices()) {
        if (linuxAiEpMatchesAdapter(describeEpDevice(epDev, vulkan), adapter)) matches.push_back(epDev);
    }
    if (matches.size() != 1u) {
        throw std::runtime_error("The " + adapter.provider +
                                 " provider that was checked for this GPU is no longer the one loaded");
    }
    configureGpuOnly(env, options, matches.front(), adapter.provider);
    if (diagnostics) diagnostics->field("selected_provider_build", adapter.providerBuild);
}

#else

std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool) { return {}; }
DirectMLAdapter findLinuxAiAdapter(const std::string&, bool) {
    throw std::runtime_error("Linux GPU AI backend is unavailable on this platform");
}
bool linuxAiHardwareAvailable(bool) { return false; }
std::string linuxAiDevicesJSON(bool) {
    return formatLinuxAiDevicesJSON({}, "Linux GPU AI backend is unavailable on this platform");
}
std::string linuxAiRuntimeVersion(const DirectMLAdapter*) { return "linux-gpu-v2:unavailable"; }
void appendLinuxAiExecutionProvider(Ort::Env&, Ort::SessionOptions&, const DirectMLAdapter&, AIDiagnostics*) {
    throw std::runtime_error("Linux GPU AI backend is unavailable on this platform");
}

#endif

}  // namespace sony2fuji::ai
