#pragma once

#include "backends/ai/directml_device.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Ort {
struct Env;
struct SessionOptions;
}  // namespace Ort

namespace sony2fuji::ai {

class AIDiagnostics;

enum class LinuxAiProviderKind : uint8_t {
    Unknown = 0,
    WebGPU = 1,
    PluginGpu = 2,
    Cuda = 3,
};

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
    // Matches OrtHardwareDeviceType: 0 = CPU, 1 = GPU, 2 = NPU.
    int hardwareType = 0;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    std::string deviceName;
    std::string pciBusId;
    std::string driverVersion;
    uint64_t dedicatedMemoryBytes = 0;
    bool isDiscrete = false;
    bool isPluginEp = false;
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
};

// Pure cross-platform policy APIs (compiled into rawlab_dualdn_core and tested on macOS/Windows/Linux).
bool isHardwareLinuxGpu(
    uint32_t vendorId,
    uint32_t deviceId,
    std::string_view driverName,
    std::string_view deviceName) noexcept;

LinuxAiProviderKind classifyLinuxAiProvider(std::string_view epName, bool isPluginEp) noexcept;
std::string canonicalLinuxAiProviderName(std::string_view epName, bool isPluginEp);
std::string normalizeLinuxPciSlot(std::string_view rawSlot);
std::string linuxAiDeviceId(const LinuxPciGpuInfo& pci);
std::string linuxEpFallbackDeviceId(const LinuxEpDeviceInfo& ep);

std::vector<LinuxPciGpuInfo> scanLinuxPciGpus(
    const std::filesystem::path& pciDevicesRoot = "/sys/bus/pci/devices",
    const std::filesystem::path& moduleRoot = "/sys/module");

// ONNX Runtime's WebGPU EP ignores the requested OrtHardwareDevice (Dawn picks an adapter itself), and its
// CUDA EP numbers NVIDIA GPUs by enumeration order. Neither can prove which card runs the network once there
// is a choice, so these return a non-empty reason unless the requested GPU is the only possible target.
std::string linuxWebGpuBindingError(
    const std::vector<LinuxVulkanDeviceInfo>& vulkanDevices,
    uint32_t vendorId,
    uint32_t deviceId);
std::string linuxCudaBindingError(const std::vector<LinuxPciGpuInfo>& pciGpus);

std::vector<DirectMLAdapter> buildLinuxAiAdapters(
    const std::vector<LinuxPciGpuInfo>& pciGpus,
    const std::vector<LinuxEpDeviceInfo>& runtimeEps);

DirectMLAdapter selectLinuxAiAdapter(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& requestedID);

std::string linuxAiAdapterIdentity(const DirectMLAdapter& adapter);
std::string formatLinuxAiDevicesJSON(
    const std::vector<DirectMLAdapter>& adapters,
    const std::string& topLevelError = {});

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

void registerLinuxAiPluginLibraries(Ort::Env& env, AIDiagnostics* diagnostics = nullptr);
void appendLinuxAiExecutionProvider(
    Ort::Env& env,
    Ort::SessionOptions& options,
    const DirectMLAdapter& adapter,
    AIDiagnostics* diagnostics = nullptr);

}  // namespace sony2fuji::ai
