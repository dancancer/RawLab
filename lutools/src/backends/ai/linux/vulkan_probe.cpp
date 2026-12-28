#include "backends/ai/linux/linux_ai_device.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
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
constexpr uint32_t kVkStructureTypePhysicalDeviceFeatures2 = 1000059000u;
constexpr uint32_t kVkStructureTypePhysicalDeviceMemoryProperties2 = 1000059006u;
constexpr uint32_t kVkStructureTypePhysicalDeviceMemoryBudgetProperties = 1000237000u;
constexpr uint32_t kVkStructureTypePhysicalDeviceShaderFloat16Int8Features = 1000082000u;
constexpr uint32_t kVkStructureTypePhysicalDevice16BitStorageFeatures = 1000083000u;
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

struct VkPhysicalDeviceMemoryPropertiesMinimal {
    uint32_t memoryTypeCount;
    uint32_t memoryTypes[32][2];
    uint32_t memoryHeapCount;
    struct { uint64_t size; uint32_t flags; } memoryHeaps[16];
};
constexpr uint32_t kVkMemoryHeapDeviceLocalBit = 1u;

struct VkPhysicalDeviceMemoryProperties2Minimal {
    uint32_t sType;
    void* pNext;
    VkPhysicalDeviceMemoryPropertiesMinimal properties;
};

struct VkMemoryBudgetMinimal {
    uint32_t sType;
    void* pNext;
    uint64_t heapBudget[16];
    uint64_t heapUsage[16];
};

// Largest device-local heap, or -1.
int localHeap(const VkPhysicalDeviceMemoryPropertiesMinimal& memory) {
    int best = -1;
    for (uint32_t i = 0; i < std::min(memory.memoryHeapCount, 16u); ++i) {
        const auto& heap = memory.memoryHeaps[i];
        if ((heap.flags & kVkMemoryHeapDeviceLocalBit) && (best < 0 || heap.size > memory.memoryHeaps[best].size)) best = static_cast<int>(i);
    }
    return best;
}

struct VkFloat16Int8FeaturesMinimal {
    uint32_t sType;
    void* pNext;
    uint32_t shaderFloat16;
    uint32_t shaderInt8;
};

struct Vk16BitStorageFeaturesMinimal {
    uint32_t sType;
    void* pNext;
    uint32_t storageBuffer16BitAccess;
    uint32_t otherFeatures[3];
};

struct VkPhysicalDeviceFeatures2Minimal {
    uint32_t sType;
    void* pNext;
    uint32_t features[55];  // VkPhysicalDeviceFeatures
};
constexpr size_t kShaderInt16Feature = 41u;  // Index of shaderInt16 in VkPhysicalDeviceFeatures.

using FnGetFeatures2 = void (*)(void*, VkPhysicalDeviceFeatures2Minimal*);

// Drivers skip structures they do not know, so a missing extension reads as unsupported.
bool supportsShaderFloat16(void* device, FnGetFeatures2 getFeatures) {
    Vk16BitStorageFeaturesMinimal storage{};
    storage.sType = kVkStructureTypePhysicalDevice16BitStorageFeatures;
    VkFloat16Int8FeaturesMinimal arithmetic{};
    arithmetic.sType = kVkStructureTypePhysicalDeviceShaderFloat16Int8Features;
    arithmetic.pNext = &storage;
    VkPhysicalDeviceFeatures2Minimal all{};
    all.sType = kVkStructureTypePhysicalDeviceFeatures2;
    all.pNext = &arithmetic;
    getFeatures(device, &all);
    return arithmetic.shaderFloat16 && storage.storageBuffer16BitAccess && all.features[kShaderInt16Feature];
}

struct Vulkan {
    using FnCreateInstance = int32_t (*)(const VkInstanceCreateInfoMinimal*, const void*, void**);
    using FnDestroyInstance = void (*)(void*, const void*);
    using FnEnumPhys = int32_t (*)(void*, uint32_t*, void**);
    using FnGetProps = void (*)(void*, VkPhysicalDevicePropertiesMinimal*);
    using FnGetMemory = void (*)(void*, VkPhysicalDeviceMemoryPropertiesMinimal*);
    using FnGetMemory2 = void (*)(void*, VkPhysicalDeviceMemoryProperties2Minimal*);

    void* library = nullptr;
    void* instance = nullptr;
    FnDestroyInstance destroyInstance = nullptr;
    FnGetProps getProperties = nullptr;
    FnGetMemory getMemory = nullptr;
    // Missing from loaders older than Vulkan 1.1 (Android 8), which cannot run Dawn either.
    FnGetFeatures2 getFeatures = nullptr;
    FnGetMemory2 getMemory2 = nullptr;
    std::vector<void*> devices;  // Empty when there is no usable loader or driver.

    Vulkan() {
        library = ::dlopen(kVulkanLibrary, RTLD_LAZY | RTLD_LOCAL);
        if (!library) return;
        const auto createInstance = reinterpret_cast<FnCreateInstance>(::dlsym(library, "vkCreateInstance"));
        const auto enumerate = reinterpret_cast<FnEnumPhys>(::dlsym(library, "vkEnumeratePhysicalDevices"));
        destroyInstance = reinterpret_cast<FnDestroyInstance>(::dlsym(library, "vkDestroyInstance"));
        getProperties = reinterpret_cast<FnGetProps>(::dlsym(library, "vkGetPhysicalDeviceProperties"));
        getFeatures = reinterpret_cast<FnGetFeatures2>(::dlsym(library, "vkGetPhysicalDeviceFeatures2"));
        getMemory = reinterpret_cast<FnGetMemory>(::dlsym(library, "vkGetPhysicalDeviceMemoryProperties"));
        getMemory2 = reinterpret_cast<FnGetMemory2>(::dlsym(library, "vkGetPhysicalDeviceMemoryProperties2"));
        if (!createInstance || !destroyInstance || !enumerate || !getProperties || !getMemory) return;

        VkApplicationInfoMinimal app{};
        app.sType = kVkStructureTypeApplicationInfo;
        app.pApplicationName = "rawlab-ai-probe";
        app.apiVersion = kVkApiVersion1_1;
        VkInstanceCreateInfoMinimal ci{};
        ci.sType = kVkStructureTypeInstanceCreateInfo;
        ci.pApplicationInfo = &app;
        if (createInstance(&ci, nullptr, &instance) != 0) instance = nullptr;
        if (!instance) return;

        uint32_t count = 0;
        if (enumerate(instance, &count, nullptr) != 0 || count == 0u || count > 32u) return;
        std::vector<void*> found(count, nullptr);
        if (enumerate(instance, &count, found.data()) != 0) return;
        for (void* device : found) {
            if (device) devices.push_back(device);
        }
    }
    ~Vulkan() {
        if (instance) destroyInstance(instance, nullptr);
        if (library) ::dlclose(library);
    }
    Vulkan(const Vulkan&) = delete;
    Vulkan& operator=(const Vulkan&) = delete;
};

}  // namespace

std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices() {
    std::vector<LinuxVulkanDeviceInfo> out;
    const Vulkan vulkan;
    for (void* device : vulkan.devices) {
        VkPhysicalDevicePropertiesMinimal props{};
        vulkan.getProperties(device, &props);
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
        gpu.shaderFloat16 = vulkan.getFeatures && props.apiVersion >= kVkApiVersion1_1 &&
                            supportsShaderFloat16(device, vulkan.getFeatures);
        VkPhysicalDeviceMemoryPropertiesMinimal memory{};
        vulkan.getMemory(device, &memory);
        if (const int heap = localHeap(memory); heap >= 0) gpu.localMemoryBytes = memory.memoryHeaps[heap].size;
        out.push_back(std::move(gpu));
    }
    return out;
}

std::optional<LinuxGpuMemory> readVulkanMemory() {
    // Creating an instance takes about 0.1 s and this is asked before every network is loaded, so one is kept. It is
    // never destroyed: at process exit the driver can be gone first.
    static std::mutex& mutex = *new std::mutex;
    static std::unique_ptr<Vulkan>& kept = *new std::unique_ptr<Vulkan>;
    std::lock_guard<std::mutex> lock(mutex);
    if (!kept || kept->devices.empty()) kept = std::make_unique<Vulkan>();
    // Only a single GPU is ever used for AI on WebGPU, see linuxAiBindingError.
    if (kept->devices.size() != 1u || !kept->getMemory2) return std::nullopt;
    VkPhysicalDevicePropertiesMinimal props{};
    kept->getProperties(kept->devices.front(), &props);
    if (props.deviceType != kVkPhysicalDeviceTypeDiscreteGpu || props.apiVersion < kVkApiVersion1_1) return std::nullopt;
    VkMemoryBudgetMinimal budget{};
    budget.sType = kVkStructureTypePhysicalDeviceMemoryBudgetProperties;
    VkPhysicalDeviceMemoryProperties2Minimal memory{};
    memory.sType = kVkStructureTypePhysicalDeviceMemoryProperties2;
    memory.pNext = &budget;
    kept->getMemory2(kept->devices.front(), &memory);
    const int heap = localHeap(memory.properties);
    if (heap < 0 || budget.heapBudget[heap] == 0u) return std::nullopt;  // Drivers without the extension leave it at 0.
    const uint64_t own = budget.heapUsage[heap];
    return LinuxGpuMemory{budget.heapBudget[heap] - std::min(own, budget.heapBudget[heap]), own};
}

#else

std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices() { return {}; }
std::optional<LinuxGpuMemory> readVulkanMemory() { return std::nullopt; }

#endif
}  // namespace sony2fuji::ai
