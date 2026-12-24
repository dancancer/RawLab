#include "backends/ai/linux/linux_ai_device.h"

#include <cstdint>
#include <utility>

#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace sony2fuji::ai {
#if defined(__linux__)
namespace {

#if defined(__ANDROID__)
constexpr const char* kVulkanLibrary = "libvulkan.so";
#else
constexpr const char* kVulkanLibrary = "libvulkan.so.1";
#endif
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

}  // namespace

std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices() {
    std::vector<LinuxVulkanDeviceInfo> out;
    void* lib = ::dlopen(kVulkanLibrary, RTLD_LAZY | RTLD_LOCAL);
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

#else

std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices() { return {}; }

#endif
}  // namespace sony2fuji::ai
