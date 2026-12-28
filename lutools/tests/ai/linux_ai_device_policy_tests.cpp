#include "backends/ai/linux/linux_ai_device.h"
#include "base/gpu_software_filter.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sony2fuji::ai;

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void writeFile(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
    out.close();
    require(bool(out), "Failed to write synthetic sysfs fixture file");
}

void createPciFixture(
    const std::filesystem::path& pciRoot,
    const std::filesystem::path& modRoot,
    const std::string& slot,
    const std::string& pciClass,
    const std::string& vendor,
    const std::string& device,
    const std::string& subVendor,
    const std::string& subDevice,
    const std::string& driverName,
    const std::string& driverVersion,
    const std::string& vramBytes = {}) {
    const auto devDir = pciRoot / slot;
    writeFile(devDir / "class", pciClass + "\n");
    writeFile(devDir / "vendor", vendor + "\n");
    writeFile(devDir / "device", device + "\n");
    writeFile(devDir / "subsystem_vendor", subVendor + "\n");
    writeFile(devDir / "subsystem_device", subDevice + "\n");
    if (!vramBytes.empty()) {
        writeFile(devDir / "mem_info_vram_total", vramBytes + "\n");
    }
    if (!driverName.empty()) {
        const auto driverTarget = modRoot / driverName;
        std::filesystem::create_directories(driverTarget);
        if (!driverVersion.empty()) {
            writeFile(driverTarget / "version", driverVersion + "\n");
        }
        std::error_code ec;
        std::filesystem::create_directory_symlink(driverTarget, devDir / "driver", ec);
        // Symlink creation on unprivileged Windows hosts may fail; tests still cover direct policy below.
    }
}

void testSoftwareAndVirtualFilters() {
    require(!isHardwareLinuxGpu(0x10deu, 0x2684u, "nvidia", "llvmpipe (LLVM 18.1.3, 256 bits)"),
            "llvmpipe renderer must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "amdgpu", "llvmpipe"),
            "llvmpipe short name must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "amdgpu", "Lavapipe (LLVM 18)"),
            "Lavapipe Vulkan software ICD must be rejected");
    require(!isHardwareLinuxGpu(0x8086u, 0x56a0u, "xe", "SwiftShader Device (Subzero)"),
            "SwiftShader renderer must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "amdgpu", "softpipe"),
            "softpipe renderer must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "amdgpu", "Mesa OffScreen"),
            "Mesa OffScreen must be rejected");
    require(!isHardwareLinuxGpu(0x1414u, 0x008cu, "", "Microsoft Basic Render Driver"),
            "Hyper-V / Microsoft virtual PCI vendor 0x1414 must be rejected");
    require(!isHardwareLinuxGpu(0x1af4u, 0x1050u, "virtio-pci", "VirtIO GPU"),
            "VirtIO PCI vendor 0x1af4 must be rejected");
    require(!isHardwareLinuxGpu(0x1234u, 0x1111u, "bochs-drm", "QEMU Standard VGA"),
            "QEMU/Bochs PCI vendor 0x1234 must be rejected");
    require(!isHardwareLinuxGpu(0x15adu, 0x0405u, "vmwgfx", "SVGA3D"),
            "VMware PCI vendor 0x15ad must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "simpledrm", "Radeon"),
            "simpledrm driver must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "vkms", "VKMS"),
            "vkms driver must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "evdi", "DisplayLink"),
            "evdi driver must be rejected");
    require(!isHardwareLinuxGpu(0x1002u, 0x744cu, "udl", "DisplayLink"),
            "udl driver must be rejected");

    require(isHardwareLinuxGpu(0x1002u, 0x744cu, "amdgpu", "AMD Radeon RX 7900 XTX (RADV NAVI31)"),
            "Real AMD RADV GPU must be accepted");
    require(isHardwareLinuxGpu(0x8086u, 0x56a0u, "xe", "Intel Arc A770 (ANV DG2)"),
            "Real Intel Arc GPU must be accepted");
    require(isHardwareLinuxGpu(0x10deu, 0x2684u, "nvidia", "NVIDIA GeForce RTX 4090"),
            "Real NVIDIA GPU must be accepted");
}

void testSysfsScanAndStableIdentity() {
    namespace fs = std::filesystem;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("rawlab-linux-ai-sysfs-" + std::to_string(stamp));
    const fs::path pciRoot = root / "pci";
    const fs::path modRoot = root / "module";
    fs::remove_all(root);

    try {
        // 1. Intel integrated GPU on root bus 0000:00:02.0 (VGA 0x030000)
        createPciFixture(pciRoot, modRoot, "0000:00:02.0", "0x030000", "0x8086", "0x46a6",
                         "0x17aa", "0x22e8", "i915", "6.8.0-i915");
        // 2. AMD discrete GPU on secondary bus 0000:01:00.0 (VGA 0x030000) with VRAM
        createPciFixture(pciRoot, modRoot, "0000:01:00.0", "0x030000", "0x1002", "0x744c",
                         "0x1002", "0x0e3a", "amdgpu", "6.8.0-amdgpu", "25769803776");
        // 3. NVIDIA headless compute GPU on 0000:02:00.0 (3D controller 0x030200)
        createPciFixture(pciRoot, modRoot, "0000:02:00.0", "0x030200", "0x10de", "0x2684",
                         "0x10de", "0x16a0", "nvidia", "560.35.03");
        // Intel Arc reporting the "other display controller" class 0x038000, as many secondary GPUs do
        createPciFixture(pciRoot, modRoot, "0000:03:00.0", "0x038000", "0x8086", "0x56a0",
                         "0x8086", "0x1020", "xe", "6.8.0-xe");
        // 4. VirtIO virtual GPU — must be filtered out
        createPciFixture(pciRoot, modRoot, "0000:00:05.0", "0x030000", "0x1af4", "0x1050",
                         "0x1af4", "0x1100", "virtio-pci", "6.8");
        // 5. Non-display NIC (0x020000) — must be filtered out
        createPciFixture(pciRoot, modRoot, "0000:00:1f.6", "0x020000", "0x8086", "0x15fb",
                         "0x17aa", "0x22e8", "e1000e", "6.8");

        const auto gpus = scanLinuxPciGpus(pciRoot, modRoot);
        require(gpus.size() == 4, "Every hardware display controller must be listed, without VirtIO and the NIC");
        require(gpus[3].pciClass == 0x038000u && gpus[3].device == 0x56a0u, "A 0x0380 GPU must be listed");
        require(gpus[0].pciSlot == "0000:00:02.0" && gpus[0].vendor == 0x8086u && gpus[0].integrated,
                "Intel root-bus VGA GPU must be classified as integrated");
        require(gpus[1].pciSlot == "0000:01:00.0" && gpus[1].vendor == 0x1002u && !gpus[1].integrated &&
                    gpus[1].vramBytes == 25769803776ull,
                "AMD discrete GPU must report VRAM and discrete classification");
        require(gpus[2].pciSlot == "0000:02:00.0" && gpus[2].pciClass == 0x030200u && gpus[2].vendor == 0x10deu &&
                    !gpus[2].integrated,
                "NVIDIA 0x030200 3D controller must be accepted as discrete GPU");

        require(normalizeLinuxPciSlot("01:00.0") == "0000:01:00.0", "Short PCI slot must canonicalize");
        const std::string amdIdA = linuxAiDeviceId(gpus[1]);
        LinuxPciGpuInfo amdCopy = gpus[1];
        amdCopy.pciSlot = "01:00.0";
        require(amdIdA == linuxAiDeviceId(amdCopy) && amdIdA.rfind("pci:", 0) == 0,
                "pci:<sha256> ID must be canonical and deterministic");
        require(amdIdA != linuxAiDeviceId(gpus[0]) && amdIdA != linuxAiDeviceId(gpus[2]),
                "Distinct PCI GPUs must produce distinct device IDs");
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(root, ignored);
        throw;
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
}

void testBindingRankingAndSelection() {
    LinuxPciGpuInfo intel{};
    intel.pciSlot = "0000:00:02.0";
    intel.vendor = 0x8086u;
    intel.device = 0x46a6u;
    intel.driverName = "i915";
    intel.driverVersion = "6.8.1";
    intel.integrated = true;

    LinuxPciGpuInfo nvidia{};
    nvidia.pciSlot = "0000:02:00.0";
    nvidia.vendor = 0x10deu;
    nvidia.device = 0x2684u;
    nvidia.driverName = "nvidia";
    nvidia.driverVersion = "560.35.03";
    nvidia.vramBytes = 24ull * 1024 * 1024 * 1024;
    nvidia.integrated = false;

    LinuxEpDeviceInfo cpuEp{};
    cpuEp.epName = "CPUExecutionProvider";
    cpuEp.hardwareType = 0;  // CPU
    cpuEp.sessionProbePassed = true;

    LinuxEpDeviceInfo softwareWebGpu{};
    softwareWebGpu.epName = "WebGpuExecutionProvider";
    softwareWebGpu.hardwareType = 1;
    softwareWebGpu.deviceName = "llvmpipe (LLVM 18)";
    softwareWebGpu.sessionProbePassed = true;

    LinuxEpDeviceInfo failedIntel{};
    failedIntel.epName = "WebGpuExecutionProvider";
    failedIntel.hardwareType = 1;
    failedIntel.vendorId = 0x8086u;
    failedIntel.deviceId = 0x46a6u;
    failedIntel.pciBusId = "0000:00:02.0";
    failedIntel.deviceName = "Intel Iris Xe";
    failedIntel.sessionProbePassed = false;
    failedIntel.probeError = "Dawn failed to compile probe shader";

    LinuxEpDeviceInfo intelOk = failedIntel;
    intelOk.sessionProbePassed = true;
    intelOk.probeError.clear();

    LinuxEpDeviceInfo nvidiaCuda{};
    nvidiaCuda.epName = "CUDAExecutionProvider";
    nvidiaCuda.hardwareType = 1;
    nvidiaCuda.vendorId = 0x10deu;
    nvidiaCuda.deviceId = 0x2684u;
    nvidiaCuda.pciBusId = "02:00.0";
    nvidiaCuda.deviceName = "NVIDIA RTX 4090";
    nvidiaCuda.isDiscrete = true;
    nvidiaCuda.sessionProbePassed = true;

    LinuxEpDeviceInfo nvidiaWebGpu = nvidiaCuda;
    nvidiaWebGpu.epName = "WebGpuExecutionProvider";

    // 1. CPU & software-only EPs must never yield an available adapter.
    {
        const auto adapters = buildLinuxAiAdapters({intel}, {cpuEp, softwareWebGpu});
        require(adapters.size() == 1 && !adapters[0].available,
                "PCI GPU without valid hardware EP must remain unavailable");
        bool threw = false;
        try { (void)selectLinuxAiAdapter(adapters, ""); }
        catch (const std::runtime_error&) { threw = true; }
        require(threw, "Auto selection must fail when no hardware GPU EP is available");
    }

    // 2. Failed session probe must not be selected; available integrated GPU IS selected if discrete failed.
    {
        LinuxEpDeviceInfo failedNvidia = nvidiaWebGpu;
        failedNvidia.sessionProbePassed = false;
        const auto adapters = buildLinuxAiAdapters({intel, nvidia}, {intelOk, failedNvidia});
        const auto chosen = selectLinuxAiAdapter(adapters, "");
        require(chosen.id == linuxAiDeviceId(intel) && chosen.provider == "WebGPU",
                "Auto must skip discrete GPU whose session probe failed and pick healthy hardware iGPU");
    }

    // 3. Same GPU with both CUDA and WebGPU prefers WebGPU (rank 0 < CUDA rank 2), and discrete > integrated.
    {
        const auto adapters = buildLinuxAiAdapters({intel, nvidia}, {intelOk, nvidiaCuda, nvidiaWebGpu});
        require(adapters.size() == 2, "Multiple EPs on same PCI slot must deduplicate cleanly");
        const auto chosen = selectLinuxAiAdapter(adapters, "");
        require(chosen.id == linuxAiDeviceId(nvidia) && chosen.provider == "WebGPU",
                "Auto must prefer discrete GPU with WebGPU over CUDA and over iGPU");

        // Explicit selection of integrated GPU is respected regardless of enumeration order.
        const auto reordered = buildLinuxAiAdapters({nvidia, intel}, {nvidiaWebGpu, intelOk});
        const auto manual = selectLinuxAiAdapter(reordered, linuxAiDeviceId(intel));
        require(manual.id == linuxAiDeviceId(intel), "Explicit integrated GPU selection must be respected across reorderings");

        // Driver update or provider switch must invalidate cache identity.
        auto updatedDriver = chosen;
        updatedDriver.driverVersion = "570.00.00";
        require(linuxAiAdapterIdentity(chosen) != linuxAiAdapterIdentity(updatedDriver),
                "Driver update must invalidate Linux AI runtime identity");
        auto switchedProvider = chosen;
        switchedProvider.provider = "CUDA";
        require(linuxAiAdapterIdentity(chosen) != linuxAiAdapterIdentity(switchedProvider),
                "Provider change must invalidate Linux AI runtime identity");

        // Missing or ambiguous explicit ID must throw without silent reroute.
        bool missingRejected = false;
        try { (void)selectLinuxAiAdapter(adapters, "pci:does-not-exist"); }
        catch (const std::runtime_error&) { missingRejected = true; }
        require(missingRejected, "Missing explicit GPU ID must throw");

        bool ambiguousRejected = false;
        try { (void)selectLinuxAiAdapter({chosen, chosen}, chosen.id); }
        catch (const std::runtime_error&) { ambiguousRejected = true; }
        require(ambiguousRejected, "Ambiguous explicit GPU ID must throw");

        // JSON schema check
        const auto parsed = nlohmann::json::parse(formatLinuxAiDevicesJSON(adapters));
        require(parsed.at("version") == 1 && parsed.at("devices").is_array() && parsed.at("devices").size() == 2,
                "Device JSON must be version 1 with 2 adapters");
        require(parsed.at("recommended_id") == linuxAiDeviceId(nvidia),
                "recommended_id must match selected discrete adapter");
        require(parsed.at("devices")[0].contains("provider") && parsed.at("devices")[0].contains("driver_version"),
                "Device JSON entries must expose provider and driver_version");
    }
}

LinuxPciGpuInfo pciGpu(const std::string& slot, uint32_t vendor, uint32_t device) {
    LinuxPciGpuInfo gpu{};
    gpu.pciSlot = slot;
    gpu.vendor = vendor;
    gpu.device = device;
    return gpu;
}

void testSingleTargetBinding() {
    const LinuxVulkanDeviceInfo amdVk{0x1002u, 0x744cu, 1u, "AMD Radeon RX 7900 XTX (RADV NAVI31)", true, true};
    const LinuxVulkanDeviceInfo intelVk{0x8086u, 0x46a6u, 1u, "Intel Iris Xe", true, false};
    const LinuxVulkanDeviceInfo lavapipe{0x10005u, 0u, 1u, "llvmpipe (LLVM 18.1.3, 256 bits)", false, false};
    const auto amd = pciGpu("0000:01:00.0", 0x1002u, 0x744cu);
    const auto amdTwin = pciGpu("0000:02:00.0", 0x1002u, 0x744cu);
    const auto iris = pciGpu("0000:00:02.0", 0x8086u, 0x46a6u);
    const auto arc = pciGpu("0000:03:00.0", 0x8086u, 0x56a0u);
    const auto nvidia = pciGpu("0000:04:00.0", 0x10deu, 0x2684u);
    const auto nvidiaOther = pciGpu("0000:05:00.0", 0x10deu, 0x1eb8u);

    const auto accepts = [](const char* ep, const std::vector<LinuxPciGpuInfo>& gpus,
                            const std::vector<LinuxVulkanDeviceInfo>& vulkan, const LinuxPciGpuInfo& chosen) {
        const auto* provider = findLinuxAiProvider(ep);
        require(provider != nullptr, "Known provider not found");
        return linuxAiBindingError(*provider, gpus, vulkan, chosen.vendor, chosen.device).empty();
    };
    const char* webgpu = "WebGpuExecutionProvider";
    require(accepts(webgpu, {amd, iris}, {amdVk}, amd), "The only Vulkan GPU must be accepted");
    require(!accepts(webgpu, {amd}, {}, amd), "WebGPU without a Vulkan driver must be rejected");
    require(!accepts(webgpu, {amd}, {lavapipe}, amd), "Software-only Vulkan must be rejected");
    require(!accepts(webgpu, {amd}, {amdVk, lavapipe}, amd), "Dawn could still pick a visible software driver");
    require(!accepts(webgpu, {amd, iris}, {amdVk, intelVk}, amd) && !accepts(webgpu, {amd, iris}, {intelVk, amdVk}, amd),
            "Two Vulkan GPUs leave the choice to Dawn");
    require(!accepts(webgpu, {amd, iris}, {intelVk}, amd), "A GPU without its own Vulkan driver must not borrow another");
    require(!accepts(webgpu, {amd, amdTwin}, {amdVk}, amd), "A hidden identical twin must not stand in for the selected GPU");

    require(accepts("CUDAExecutionProvider", {nvidia, iris}, {}, nvidia), "A single NVIDIA GPU must be accepted for CUDA");
    require(!accepts("CUDAExecutionProvider", {nvidia, nvidiaOther}, {}, nvidia), "CUDA order is unproven with two GPUs");
    require(!accepts("CUDAExecutionProvider", {nvidia, iris}, {}, iris), "CUDA must not claim an Intel GPU");
    require(accepts("OpenVINOExecutionProvider", {arc, nvidia}, {}, arc), "A single Intel GPU must be accepted for OpenVINO");
    require(!accepts("OpenVINOExecutionProvider", {iris, arc}, {}, arc),
            "OpenVINO maps every Intel GPU to the one it sees, so two Intel GPUs must be rejected");
    require(!accepts("OpenVINOExecutionProvider", {iris}, {}, arc) && !accepts(webgpu, {iris}, {amdVk}, amd),
            "A GPU that is not on the PCI bus must be rejected");
    require(!accepts("MIGraphXExecutionProvider", {amd, amdTwin}, {}, amd), "Two AMD GPUs must be rejected for MIGraphX");
}

// NVIDIA offers no memory size in sysfs, and without a number the object tool never keeps its network loaded.
void testMemoryFromVulkan() {
    constexpr uint64_t kGiB = 1024ull * 1024 * 1024;
    LinuxVulkanDeviceInfo discrete{0x10deu, 0x1eb8u, 7u, "Tesla T10", true, true};
    discrete.localMemoryBytes = 16u * kGiB;
    LinuxEpDeviceInfo ep{};
    ep.epName = "WebGpuExecutionProvider";
    ep.hardwareType = 1;
    ep.vendorId = 0x10deu;
    ep.deviceId = 0x1eb8u;
    ep.sessionProbePassed = true;
    addVulkanDetails(ep, {discrete});
    const auto adapters = buildLinuxAiAdapters({pciGpu("0000:01:00.0", 0x10deu, 0x1eb8u)}, {ep});
    require(adapters.size() == 1 && adapters[0].dedicatedMemory == 16u * kGiB && !adapters[0].integrated &&
                adapters[0].driverVersion == "7" && adapters[0].name == "Tesla T10",
            "A discrete GPU without a sysfs size must take it from Vulkan");

    LinuxVulkanDeviceInfo integrated{0x8086u, 0x46a6u, 1u, "Intel Iris Xe", true, false};
    integrated.localMemoryBytes = 24u * kGiB;
    LinuxEpDeviceInfo iris = ep;
    iris.vendorId = 0x8086u;
    iris.deviceId = 0x46a6u;
    iris.dedicatedMemoryBytes = 0u;
    addVulkanDetails(iris, {discrete, integrated});
    require(iris.dedicatedMemoryBytes == 0u, "System memory of an integrated GPU is not dedicated memory");
}

// The amounts of free memory at which each network was seen to work or to fail on a Tesla T10.
void testNeededMemoryMatchesTheMeasuredLimits() {
    const auto fits = [](const char* network, int size, bool savingContext, uint64_t freeMebibytes) {
        const uint64_t needed = linuxAiNeededBytes(network, size, savingContext);
        require(needed != 0, "A network the app uses has no measured amount");
        return needed <= freeMebibytes << 20;
    };
    require(fits("subject_mask", 1024, false, 3000) && !fits("subject_mask", 1024, false, 2600), "Select Subject at 1024 works with 3.0 GB and not with 2.6 GB");
    require(fits("subject_mask", 768, false, 2200) && fits("subject_mask", 512, false, 1000), "The lower levels must run where 1024 does not fit");
    require(fits("subject_mask", 1024, true, 2500), "The edge network at 1024 works beside the object decoder with 2.6 GB");
    require(fits("object_encoder", 1024, false, 1800) && !fits("object_encoder", 1024, false, 1500), "The object encoder does not work with 1.5 GB");
    require(fits("object_encoder", 1024, true, 1500), "The saving encoder must run where the normal one does not fit");
    require(fits("object_decoder", 1024, true, 250) && fits("object_decoder", 1024, false, 200), "The decoder must fit beside everything else");
    require(fits("raw", 320, false, 3100) && !fits("raw", 320, false, 3000), "A Quality tile fills 3.0 GB");
    require(fits("blind_rgb", 512, false, 1000) && fits("ansel_fine", 480, false, 500) && fits("ansel_coarse_bayer", 120, false, 500) &&
                fits("ansel_coarse_xtrans", 80, false, 500), "The other denoise networks run with 1.0 GB");
    require(linuxAiNeededBytes("raw", 320, false, true) <= uint64_t(3039) << 20, "A Quality denoise that ran comes back with the 3039 MB it had");
    require(linuxAiNeededBytes("subject_mask", 640, false) == 0 && linuxAiNeededBytes("subject_mask", 640, false, true) == 0,
            "A network that was never measured must not be refused");
}

void testProviderBuildIdentity() {
    const auto amd = pciGpu("0000:01:00.0", 0x1002u, 0x744cu);
    LinuxEpDeviceInfo plugin{};
    plugin.epName = "WebGpuExecutionProvider";
    plugin.epVersion = "0.5.0";
    plugin.libraryPath = "/opt/plugins/libonnxruntime_providers_webgpu.so";
    plugin.libraryStamp = "100@1.0";
    plugin.hardwareType = 1;
    plugin.vendorId = amd.vendor;
    plugin.deviceId = amd.device;
    plugin.driverVersion = "1";
    plugin.sessionProbePassed = true;
    LinuxEpDeviceInfo builtIn = plugin;
    builtIn.epVersion = "1.27.0";
    builtIn.libraryPath.clear();
    builtIn.libraryStamp.clear();
    builtIn.sessionProbePassed = false;

    const auto adapters = buildLinuxAiAdapters({amd}, {builtIn, plugin});
    require(adapters.size() == 1 && adapters[0].available, "The provider that passed the probe must represent the GPU");
    require(linuxAiEpMatchesAdapter(plugin, adapters[0]), "The checked provider must match its adapter");
    require(!linuxAiEpMatchesAdapter(builtIn, adapters[0]), "A same-named provider that failed the probe must not match");
    auto otherSlot = plugin;
    otherSlot.pciBusId = "0000:09:00.0";
    require(!linuxAiEpMatchesAdapter(otherSlot, adapters[0]), "A provider on another PCI slot must not match");

    const auto identityWith = [&](auto change) {
        auto ep = plugin;
        change(ep);
        return linuxAiAdapterIdentity(buildLinuxAiAdapters({amd}, {ep})[0]);
    };
    const auto original = linuxAiAdapterIdentity(adapters[0]);
    require(identityWith([](auto&) {}) == original, "An unchanged provider must keep its cached results");
    require(adapters[0].providerBuild.find("/opt/plugins") == std::string::npos,
            "Diagnostics must not expose the plugin directory");
    require(identityWith([](auto& ep) { ep.epVersion = "0.6.0"; }) != original, "A plugin update must drop old results");
    require(identityWith([](auto& ep) { ep.libraryStamp = "101@2.0"; }) != original,
            "A plugin rebuilt under the same version must drop old results");
    require(identityWith([](auto& ep) { ep.driverVersion = "2"; }) != original, "A Vulkan driver update must drop old results");
}

void testUnavailableReasonsReachTheUser() {
    const auto amd = pciGpu("0000:01:00.0", 0x1002u, 0x744cu);
    const auto adapters = buildLinuxAiAdapters({amd}, {}, "libonnxruntime_providers_webgpu.so: requires a newer runtime");
    const auto messageFor = [&](const std::string& id) -> std::string {
        try { (void)selectLinuxAiAdapter(adapters, id); }
        catch (const std::runtime_error& error) { return error.what(); }
        return {};
    };
    require(messageFor("").find("requires a newer runtime") != std::string::npos, "Auto must say why no GPU is usable");
    require(messageFor(adapters[0].id).find("requires a newer runtime") != std::string::npos,
            "An explicitly selected GPU must say why it is unusable");
}

// A new look waits for its turn on the GPU. A selection or a denoise that only reads the list must not wait with it,
// because it cannot be cancelled there.
void testListStaysReadableDuringALook() {
    const auto adapters = [](const char* id, bool available) {
        DirectMLAdapter adapter;
        adapter.id = id;
        adapter.available = available;
        return std::vector<DirectMLAdapter>{adapter};
    };
    const auto isReady = [](auto& future, int milliseconds) {
        return future.wait_for(std::chrono::milliseconds(milliseconds)) == std::future_status::ready;
    };
    const auto mustNotLook = []() -> std::vector<DirectMLAdapter> { throw std::logic_error("Looked without a reason"); };
    LinuxAiAdapterList list;

    // Two callers without a list: one looks, the other waits and takes what was found.
    std::promise<void> firstLooks, firstMayEnd;
    auto first = std::async(std::launch::async, [&] {
        return list.get("a", false, [&] {
            firstLooks.set_value();
            firstMayEnd.get_future().wait();
            return adapters("old", true);
        });
    });
    firstLooks.get_future().wait();
    auto second = std::async(std::launch::async, [&] { return list.get("a", false, mustNotLook); });
    const bool secondWaited = !isReady(second, 100);
    firstMayEnd.set_value();
    require(first.get().fresh, "The caller that looked must know that its list is new");
    const auto shared = second.get();
    require(secondWaited && !shared.fresh && shared.adapters[0].id == "old", "Two callers must share one look");

    // A look that takes long: the old list stays readable, another look waits.
    std::promise<void> refreshLooks, refreshMayEnd;
    std::atomic<int> looking{0};
    std::atomic<bool> together{false};
    auto refresh = std::async(std::launch::async, [&] {
        return list.get("a", true, [&] {
            ++looking;
            refreshLooks.set_value();
            refreshMayEnd.get_future().wait();
            --looking;
            return adapters("new", true);
        });
    });
    refreshLooks.get_future().wait();
    auto reader = std::async(std::launch::async, [&] { return list.get("a", false, mustNotLook); });
    auto otherRefresh = std::async(std::launch::async, [&] {
        return list.get("a", true, [&] {
            together = looking > 0;
            return adapters("newest", true);
        });
    });
    const bool readable = isReady(reader, 2000);
    const bool otherWaited = !isReady(otherRefresh, 100);
    refreshMayEnd.set_value();
    require(readable && reader.get().adapters[0].id == "old", "Reading the list waited for a look");
    require(refresh.get().adapters[0].id == "new" && otherRefresh.get().adapters[0].id == "newest", "A look was lost");
    require(otherWaited && !together, "Two looks ran at the same time");
    require(list.get("a", false, mustNotLook).adapters[0].id == "newest", "The last look must be kept");

    // A failed look keeps the old list and lets the next caller in.
    bool threw = false;
    try {
        (void)list.get("a", true, mustNotLook);
    } catch (const std::logic_error&) {
        threw = true;
    }
    require(threw && list.get("a", false, mustNotLook).adapters[0].id == "newest", "A failed look must change nothing");

    // Other hardware, or no usable GPU the last time: look again.
    require(list.get("b", false, [&] { return adapters("none", false); }).fresh, "Changed hardware must be looked at");
    require(list.get("b", false, [&] { return adapters("back", true); }).fresh, "A list without a usable GPU was reused");
}

void testProducerAndOomHelpers() {
    require(isLinuxGpuProducerName("WebGPU"), "WebGPU must be valid GPU producer");
    require(isLinuxGpuProducerName("CUDA"), "CUDA must be valid GPU producer");
    require(isLinuxGpuProducerName("MIGraphX"), "MIGraphX must be valid GPU producer");
    require(isLinuxGpuProducerName("OpenVINO-GPU"), "OpenVINO-GPU must be valid GPU producer");
    require(isLinuxGpuProducerName("TensorRT"), "TensorRT must be valid GPU producer");
    require(!isLinuxGpuProducerName("LinuxGPU:CustomEp"), "Unknown plugins must not be trusted as GPU producers");
    require(!isLinuxGpuProducerName(""), "Empty producer must be rejected");
    require(!isLinuxGpuProducerName("CPU"), "CPU producer must be rejected");
    require(!isLinuxGpuProducerName("CPUExecutionProvider"), "CPUExecutionProvider must be rejected");
    require(!isLinuxGpuProducerName("llvmpipe"), "llvmpipe must be rejected");

    require(findLinuxAiProvider("CPUExecutionProvider") == nullptr, "CPUExecutionProvider must be refused");
    require(findLinuxAiProvider("SomeVendorExecutionProvider") == nullptr, "Unknown plugins must be refused");

    require(isLinuxAiOutOfMemoryMessage("CUDA failure: cudaErrorMemoryAllocation"), "CUDA OOM not detected");
    require(isLinuxAiOutOfMemoryMessage("Dawn Vulkan error: VK_ERROR_OUT_OF_DEVICE_MEMORY"), "Vulkan OOM not detected");
    require(isLinuxAiOutOfMemoryMessage("hipErrorOutOfMemory while allocating tensor"), "HIP OOM not detected");
    require(isLinuxAiOutOfMemoryMessage("std::bad_alloc"), "bad_alloc not detected");
    require(!isLinuxAiOutOfMemoryMessage("VK_ERROR_DEVICE_LOST"), "A driver crash is not an out-of-memory error");
    require(!isLinuxAiOutOfMemoryMessage("Invalid zoom factor in graph"), "Non-OOM 'zoom' falsely flagged as OOM");
    require(!isLinuxAiOutOfMemoryMessage("Invalid protobuf header"), "Non-OOM error falsely flagged as OOM");

    const std::string enrichedQuality = enrichLinuxAiMemoryError(
        "VK_ERROR_OUT_OF_DEVICE_MEMORY", true, 8192ull * 1024 * 1024, 6144ull * 1024 * 1024);
    require(enrichedQuality.find("6144 MB used / 8192 MB budget, 2048 MB available") != std::string::npos,
            "Enriched OOM error missing VRAM stats");
    require(enrichedQuality.find("Fast") != std::string::npos,
            "Quality OOM error missing Fast-mode suggestion");
    const std::string enrichedFast = enrichLinuxAiMemoryError(
        "VK_ERROR_OUT_OF_DEVICE_MEMORY", false, 8192ull * 1024 * 1024, 6144ull * 1024 * 1024);
    require(enrichedFast.find("Fast") == std::string::npos,
            "Non-Quality OOM error should not suggest switching to Fast");
    require(enrichLinuxAiMemoryError("Invalid protobuf", true, 8192ull * 1024 * 1024, 0) == "Invalid protobuf",
            "Non-OOM error must remain unaltered");
}

}  // namespace

int main() {
    try {
        testSoftwareAndVirtualFilters();
#ifdef _WIN32
        // PCI slot names contain ':', which Windows does not allow in directory names, so the sysfs fixture
        // cannot exist there. Every other check below still runs.
        std::cout << "SKIP Linux sysfs scan: PCI slot directories cannot be created on Windows\n";
#else
        testSysfsScanAndStableIdentity();
#endif
        testBindingRankingAndSelection();
        testSingleTargetBinding();
        testMemoryFromVulkan();
        testNeededMemoryMatchesTheMeasuredLimits();
        testProviderBuildIdentity();
        testUnavailableReasonsReachTheUser();
        testListStaysReadableDuringALook();
        testProducerAndOomHelpers();
        std::cout << "PASS Linux AI GPU hardware policy, sysfs scan, EP binding, ranking, GPU list, and OOM diagnostics\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
