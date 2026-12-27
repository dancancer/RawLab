#pragma once

#include "backends/ai/directml_device.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Ort {
struct Env;
struct SessionOptions;
}  // namespace Ort

namespace sony2fuji::ai {

class AIDiagnostics;

// The execution providers this backend may use, in order of preference. Anything else is refused.
struct LinuxAiProvider {
    std::string_view token;   // Lower-case fragment of the ONNX Runtime provider name.
    std::string_view name;    // Name reported as cache producer and in diagnostics.
    uint32_t vendorId;        // The only GPU vendor it can run on, or 0 for any.
};
const LinuxAiProvider* findLinuxAiProvider(std::string_view epName);

struct LinuxPciGpuInfo {
    std::string pciSlot;
    uint32_t pciClass = 0;
    uint32_t vendor = 0;
    uint32_t device = 0;
    uint32_t subVendor = 0;
    uint32_t subDevice = 0;
    std::string driverName;
    std::string driverVersion;
    uint64_t vramBytes = 0;
    bool integrated = false;
};

struct LinuxEpDeviceInfo {
    std::string epName;
    std::string epVendor;
    std::string epVersion;
    std::string libraryPath;
    std::string libraryStamp;  // Size and time of the plugin file when it was loaded.
    // Matches OrtHardwareDeviceType: 0 = CPU, 1 = GPU, 2 = NPU.
    int hardwareType = 0;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    std::string deviceName;
    std::string pciBusId;
    std::string driverVersion;
    uint64_t dedicatedMemoryBytes = 0;
    bool isDiscrete = false;
    bool sessionProbePassed = false;
    int providerDeviceIndex = 0;
    std::string probeError;
};

// One physical device reported by the system Vulkan loader, software ICDs included.
struct LinuxVulkanDeviceInfo {
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t driverVersion = 0;
    std::string deviceName;
    bool hardware = false;
    bool discrete = false;
    bool shaderFloat16 = false;  // 16-bit float arithmetic and storage, as Dawn requires for shader-f16.
    uint64_t localMemoryBytes = 0;  // Largest device-local heap. System memory on integrated GPUs.
};

// Asks the system Vulkan loader (Linux and Android). Empty without a loader, and on other platforms.
std::vector<LinuxVulkanDeviceInfo> probeVulkanDevices();

// Graphics memory at this moment. free is what the driver still gives to this process, with what other programs hold
// already taken off; own is what this process holds: the WebGPU networks, and with the NVIDIA driver also what the photo
// renderer takes through OpenGL.
struct LinuxGpuMemory {
    uint64_t free = 0, own = 0;
};
// Empty when the driver does not tell (no VK_EXT_memory_budget), on integrated GPUs, which use system memory, and on
// other platforms.
std::optional<LinuxGpuMemory> readVulkanMemory();

// The same run differs by up to 25 MiB, and the driver keeps some memory for itself.
constexpr uint64_t kLinuxAiReserveBytes = uint64_t(64) << 20;

// What a network needs on WebGPU from loading it to the end of a run, with the reserve. 0 when it was never measured.
// network is the name in diagnostics, size its tile or picture edge. savingContext: the network that started the shared
// context asked for saveMemory, which then holds for all networks in it. ranBefore: it has shown that this card can run
// it, so it comes back without the reserve.
uint64_t linuxAiNeededBytes(std::string_view network, int size, bool savingContext, bool ranBefore = false);

// Pure cross-platform policy APIs (compiled into rawlab_dualdn_core and tested on macOS/Windows/Linux).
bool isHardwareLinuxGpu(
    uint32_t vendorId,
    uint32_t deviceId,
    std::string_view driverName,
    std::string_view deviceName) noexcept;

std::string normalizeLinuxPciSlot(std::string_view rawSlot);
std::string linuxAiDeviceId(const LinuxPciGpuInfo& pci);
std::string linuxEpFallbackDeviceId(const LinuxEpDeviceInfo& ep);

std::vector<LinuxPciGpuInfo> scanLinuxPciGpus(
    const std::filesystem::path& pciDevicesRoot = "/sys/bus/pci/devices",
    const std::filesystem::path& moduleRoot = "/sys/module");

// ONNX Runtime does not prove which card a provider runs on: its WebGPU EP ignores the requested device and
// lets Dawn pick one, its CUDA EP numbers cards by enumeration order, and its OpenVINO EP maps every Intel GPU
// to the only one OpenVINO sees. So a GPU is accepted only when it is the provider's single possible target.
// Returns an empty string, or the reason for refusing.
std::string linuxAiBindingError(
    const LinuxAiProvider& provider,
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const std::vector<LinuxVulkanDeviceInfo>& vulkanDevices,
    uint32_t vendorId,
    uint32_t deviceId);

// Completes what the plugin does not report from the Vulkan device of the same model. NVIDIA's driver offers its
// memory size only here; AMD's is also in sysfs.
void addVulkanDetails(LinuxEpDeviceInfo& ep, const std::vector<LinuxVulkanDeviceInfo>& vulkanDevices);

// Identifies the exact provider binary, so a session binds the one that passed the probe and results of an
// older plugin are not reused.
std::string linuxAiProviderBuild(const LinuxEpDeviceInfo& ep);
bool linuxAiEpMatchesAdapter(const LinuxEpDeviceInfo& ep, const DirectMLAdapter& adapter);

std::vector<DirectMLAdapter> buildLinuxAiAdapters(
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const std::vector<LinuxEpDeviceInfo>& runtimeEps,
    const std::string& pluginProblems = {});

DirectMLAdapter selectLinuxAiAdapter(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& requestedID);

std::string linuxAiAdapterIdentity(const DirectMLAdapter& adapter);
std::string formatLinuxAiDevicesJSON(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& topLevelError = {});

// The GPUs found last. Looking again probes each GPU, and a probe can wait seconds for its turn on the GPU, so only
// callers that need a new look wait for one. The others keep getting the list that is there.
class LinuxAiAdapterList {
public:
    struct Answer {
        std::vector<DirectMLAdapter> adapters;
        bool fresh = false;  // Found by this call.
    };
    Answer get(const std::string& pciSnapshot, bool forceRefresh,
               const std::function<std::vector<DirectMLAdapter>()>& look);

private:
    std::mutex lookMutex_;  // Taken before listMutex_, and held during a look.
    std::mutex listMutex_;
    std::string pciSnapshot_;
    std::vector<DirectMLAdapter> adapters_;
};

bool isLinuxGpuProducerName(std::string_view producer) noexcept;
bool isLinuxAiOutOfMemoryMessage(const std::string& message);
std::string enrichLinuxAiMemoryError(
    const std::string& baseMessage,
    bool suggestFastMode,
    uint64_t budgetBytes,
    uint64_t usageBytes);

// Runtime ONNX Runtime Linux hardware GPU APIs (implemented in linux_ai_device.cpp).
std::vector<DirectMLAdapter> enumerateLinuxAiAdapters(bool forceRefresh = false);
DirectMLAdapter findLinuxAiAdapter(const std::string& requestedID = {}, bool forceRefresh = false);
bool linuxAiHardwareAvailable(bool forceRefresh = false);
std::string linuxAiDevicesJSON(bool forceRefresh = false);
std::string linuxAiRuntimeVersion(const DirectMLAdapter* adapter = nullptr);
std::optional<LinuxGpuMemory> linuxAiGpuMemory();

void appendLinuxAiExecutionProvider(
    Ort::Env& env,
    Ort::SessionOptions& options,
    const DirectMLAdapter& adapter,
    AIDiagnostics* diagnostics = nullptr,
    bool saveMemory = false);

}  // namespace sony2fuji::ai
