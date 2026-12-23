#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/linux/linux_ai_probe_model.h"

#include "backends/ai/ai_diagnostics.h"
#include "backends/ai/onnx_graph.h"
#include "base/gpu_software_filter.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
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

bool isSafePluginLibraryFile(const std::filesystem::path& path) noexcept {
    std::error_code ec;
    if (!path.is_absolute()) return false;
    const auto st = std::filesystem::symlink_status(path, ec);
    if (ec || !std::filesystem::exists(st) || std::filesystem::is_symlink(st) ||
        !std::filesystem::is_regular_file(st)) {
        return false;
    }
    struct stat sb{};
    if (::stat(path.c_str(), &sb) != 0) return false;
    // Refuse world-writable plugin shared objects.
    return (sb.st_mode & S_IWOTH) == 0;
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

bool probeEpDeviceAttachment(Ort::Env& env, const Ort::ConstEpDevice& epDev, std::string& outErr) {
    try {
        Ort::SessionOptions opts;
        opts.DisableMemPattern().DisableCpuMemArena().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        opts.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        std::vector<Ort::ConstEpDevice> single;
        single.push_back(epDev);
        const char* rawName = epDev.EpName();
        opts.AppendExecutionProvider_V2(env, single, epOptionsFor(canonicalLinuxAiProviderName(rawName ? rawName : "", true)));
        Ort::Session session(env, kLinuxAiProbeModelOnnx, sizeof(kLinuxAiProbeModelOnnx), opts);
        return session.GetInputCount() == 1 && session.GetOutputCount() == 1;
    } catch (const std::exception& e) {
        outErr = e.what();
        return false;
    }
}

bool probeBuiltInWebGpuAttachment(Ort::Env& env, std::string& outErr) {
    try {
        Ort::SessionOptions opts;
        opts.DisableMemPattern().DisableCpuMemArena().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        opts.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        opts.AppendExecutionProvider("WebGPU", epOptionsFor("WebGPU"));
        Ort::Session session(env, kLinuxAiProbeModelOnnx, sizeof(kLinuxAiProbeModelOnnx), opts);
        return session.GetInputCount() == 1 && session.GetOutputCount() == 1;
    } catch (const std::exception& e) {
        outErr = e.what();
        return false;
    }
}

bool matchesEpDevice(const DirectMLAdapter& adapter, const Ort::ConstEpDevice& epDev) {
    const auto hw = epDev.Device();
    if (hw.Type() != OrtHardwareDeviceType_GPU) return false;
    const char* rawEpName = epDev.EpName();
    if (!rawEpName || canonicalLinuxAiProviderName(rawEpName, true) != adapter.provider) return false;
    const auto hwMeta = hw.Metadata().GetKeyValuePairs();
    const std::string epSlot = normalizeLinuxPciSlot(firstMetaValue(hwMeta, {"pci_bus_id", "pci_slot", "bus_id", "luid"}));
    if (!adapter.luid.empty() && !epSlot.empty() && epSlot != adapter.luid) return false;
    if (adapter.vendor != 0u && hw.VendorId() != 0u && hw.VendorId() != adapter.vendor) return false;
    if (adapter.device != 0u && hw.DeviceId() != 0u && hw.DeviceId() != adapter.device) return false;
    const std::string devName = firstMetaValue(hwMeta, {"name", "device_name", "description"});
    return isHardwareLinuxGpu(hw.VendorId(), hw.DeviceId(), "", devName);
}

std::string providerBindingError(
    const std::string& provider,
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    uint32_t vendorId,
    uint32_t deviceId) {
    if (provider == "WebGPU") return linuxWebGpuBindingError(probeVulkanDevices(), vendorId, deviceId);
    if (provider == "CUDA") return linuxCudaBindingError(pciGpus);
    return {};
}

std::vector<LinuxEpDeviceInfo> collectRuntimeEpDevices(
    Ort::Env& env, const std::vector<LinuxPciGpuInfo>& pciGpus, AIDiagnostics* diagnostics) {
    registerLinuxAiPluginLibraries(env, diagnostics);
    std::vector<LinuxEpDeviceInfo> result;

    // 1. Primary path: ONNX Runtime 1.22+ Plugin EP / OrtEpDevice discovery (exact hardware device binding).
    try {
        const auto epDevices = env.GetEpDevices();
        int idx = 0;
        for (const auto& epDev : epDevices) {
            const auto hw = epDev.Device();
            if (hw.Type() != OrtHardwareDeviceType_GPU) continue;
            const char* epName = epDev.EpName();
            if (!epName || !*epName) continue;
            const auto hwMeta = hw.Metadata().GetKeyValuePairs();
            const auto epMeta = epDev.EpMetadata().GetKeyValuePairs();
            const std::string devName = firstMetaValue(hwMeta, {"name", "device_name", "description"});
            if (!isHardwareLinuxGpu(hw.VendorId(), hw.DeviceId(), "", devName)) continue;

            LinuxEpDeviceInfo info;
            info.epName = epName;
            info.epVendor = epDev.EpVendor() ? epDev.EpVendor() : "";
            info.epVersion = firstMetaValue(epMeta, {"version"});
            info.libraryPath = firstMetaValue(epMeta, {"library_path"});
            info.hardwareType = static_cast<int>(hw.Type());
            info.vendorId = hw.VendorId();
            info.deviceId = hw.DeviceId();
            info.deviceName = devName;
            info.pciBusId = normalizeLinuxPciSlot(firstMetaValue(hwMeta, {"pci_bus_id", "pci_slot", "bus_id", "luid"}));
            info.driverVersion = firstMetaValue(hwMeta, {"driver_version"});
            info.isDiscrete = isDiscreteFromMeta(hwMeta);
            info.isPluginEp = true;
            info.providerDeviceIndex = idx++;
            info.probeError = providerBindingError(
                canonicalLinuxAiProviderName(info.epName, true), pciGpus, info.vendorId, info.deviceId);
            info.sessionProbePassed = info.probeError.empty() && probeEpDeviceAttachment(env, epDev, info.probeError);
            result.push_back(std::move(info));
        }
    } catch (const std::exception& e) {
        if (diagnostics) diagnostics->log(2, "LinuxAI", std::string("GetEpDevices failed: ") + e.what());
    }

    // 2. Built-in WebGPU EP fallback (only when its single possible Vulkan target is a hardware GPU).
    const auto providers = Ort::GetAvailableProviders();
    const bool hasBuiltInWebGpu = std::find(providers.begin(), providers.end(), "WebGpuExecutionProvider") != providers.end();
    const bool alreadyHasWebGpu = std::any_of(result.begin(), result.end(), [](const LinuxEpDeviceInfo& e) {
        return classifyLinuxAiProvider(e.epName, e.isPluginEp) == LinuxAiProviderKind::WebGPU && e.sessionProbePassed;
    });
    if (hasBuiltInWebGpu && !alreadyHasWebGpu) {
        const auto vkDevices = probeVulkanDevices();
        for (size_t i = 0; i < vkDevices.size(); ++i) {
            const auto& vk = vkDevices[i];
            if (!vk.hardware) continue;
            LinuxEpDeviceInfo info;
            info.epName = "WebGpuExecutionProvider";
            info.epVendor = "Dawn-Vulkan";
            info.hardwareType = 1;
            info.vendorId = vk.vendorId;
            info.deviceId = vk.deviceId;
            info.deviceName = vk.deviceName;
            info.driverVersion = std::to_string(vk.driverVersion);
            info.isDiscrete = vk.discrete;
            info.isPluginEp = false;
            info.providerDeviceIndex = static_cast<int>(i);
            info.probeError = linuxWebGpuBindingError(vkDevices, vk.vendorId, vk.deviceId);
            info.sessionProbePassed = info.probeError.empty() && probeBuiltInWebGpuAttachment(env, info.probeError);
            result.push_back(std::move(info));
        }
    }

    return result;
}

struct LinuxAdapterCache {
    std::mutex mutex;
    bool initialized = false;
    std::vector<DirectMLAdapter> adapters;
};

LinuxAdapterCache& adapterCache() {
    static LinuxAdapterCache cache;
    return cache;
}

}  // namespace

void registerLinuxAiPluginLibraries(Ort::Env& env, AIDiagnostics* diagnostics) {
    static std::mutex regMutex;
    static std::set<std::string> registered;
    std::lock_guard<std::mutex> lock(regMutex);

    std::vector<std::filesystem::path> candidates;
    if (const char* envPlugins = std::getenv("RAWLAB_ORT_EP_PLUGINS"); envPlugins && *envPlugins) {
        std::stringstream ss(envPlugins);
        std::string item;
        while (std::getline(ss, item, ':')) {
            if (!item.empty()) candidates.emplace_back(item);
        }
    }
    const auto modDir = currentModuleDirectory();
    if (!modDir.empty()) {
        std::error_code ec;
        const auto pluginDir = modDir / "ort-plugins";
        if (std::filesystem::is_directory(pluginDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(pluginDir, ec)) {
                if (ec) break;
                const auto name = entry.path().filename().string();
                if (name.rfind("libonnxruntime_providers_", 0) == 0 && name.size() > 3 &&
                    name.compare(name.size() - 3, 3, ".so") == 0 &&
                    name != "libonnxruntime_providers_shared.so") {
                    candidates.push_back(entry.path());
                }
            }
        }
    }

    for (const auto& path : candidates) {
        if (!isSafePluginLibraryFile(path)) continue;
        const std::string key = path.string();
        if (registered.count(key) != 0) continue;
        const std::string regName = path.stem().string();
        try {
            env.RegisterExecutionProviderLibrary(regName.c_str(), key);
            registered.insert(key);
        } catch (const std::exception& e) {
            if (diagnostics) {
                diagnostics->log(2, "LinuxAI", "Plugin EP registration failed (" + regName + "): " + e.what());
            }
        }
    }
}

std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool forceRefresh) {
    auto& cache = adapterCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (!forceRefresh && cache.initialized) {
        return cache.adapters;
    }
    const auto pciGpus = scanLinuxPciGpus();
    const auto epDevices = collectRuntimeEpDevices(sharedOrtEnvironment(), pciGpus, nullptr);
    cache.adapters = buildLinuxAiAdapters(pciGpus, epDevices);
    cache.initialized = true;
    return cache.adapters;
}

DirectMLAdapter findLinuxAiAdapter(const std::string& requestedID, bool forceRefresh) {
    return selectLinuxAiAdapter(enumerateLinuxAiAdapters(forceRefresh), requestedID);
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
    std::string identity = "linux-gpu-v1";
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
    if (!adapter.available || adapter.provider.empty()) {
        throw std::runtime_error("Selected Linux AI GPU adapter has no available hardware execution provider");
    }
    registerLinuxAiPluginLibraries(env, diagnostics);
    options.DisableMemPattern().DisableCpuMemArena().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);

    // The set of visible GPUs may have changed since enumeration, so the binding is proven again per session.
    const std::string bindingError =
        providerBindingError(adapter.provider, scanLinuxPciGpus(), adapter.vendor, adapter.device);
    if (!bindingError.empty()) throw std::runtime_error(bindingError);

    const auto epDevices = env.GetEpDevices();
    for (const auto& epDev : epDevices) {
        if (!matchesEpDevice(adapter, epDev)) continue;
        std::vector<Ort::ConstEpDevice> single;
        single.push_back(epDev);
        options.AppendExecutionProvider_V2(env, single, epOptionsFor(adapter.provider));
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        if (diagnostics) diagnostics->field("selected_ep_binding", "plugin_v2:" + adapter.provider);
        return;
    }

    if (adapter.provider == "WebGPU") {
        options.AppendExecutionProvider("WebGPU", epOptionsFor(adapter.provider));
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
        if (diagnostics) diagnostics->field("selected_ep_binding", "builtin:WebGPU");
        return;
    }

    throw std::runtime_error(
        "The selected Linux AI GPU execution provider (" + adapter.provider +
        ") is no longer registered; refusing silent fallback");
}

#else

void registerLinuxAiPluginLibraries(Ort::Env&, AIDiagnostics*) {}
std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool) { return {}; }
DirectMLAdapter findLinuxAiAdapter(const std::string&, bool) {
    throw std::runtime_error("Linux GPU AI backend is unavailable on this platform");
}
bool linuxAiHardwareAvailable(bool) { return false; }
std::string linuxAiDevicesJSON(bool) {
    return formatLinuxAiDevicesJSON({}, "Linux GPU AI backend is unavailable on this platform");
}
std::string linuxAiRuntimeVersion(const DirectMLAdapter*) { return "linux-gpu-v1:unavailable"; }
void appendLinuxAiExecutionProvider(Ort::Env&, Ort::SessionOptions&, const DirectMLAdapter&, AIDiagnostics*) {
    throw std::runtime_error("Linux GPU AI backend is unavailable on this platform");
}

#endif

}  // namespace sony2fuji::ai
