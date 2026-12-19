// SONY2FUJI_SIMULATED_VRAM_BYTES (#909): the 8 GB release-gate switch.
// Default run: parsing and the sizes derived from it, with the switch unset and set (any platform).
// --d3d11 [cap]: on a hardware D3D11 adapter, the photo renderer, the HDR context and the DirectML
// inventory must size from min(real, cap); ctest runs it once unset and once capped, because the HDR
// context is a process singleton that reads the switch only when it creates its device.
#include "base/simulated_vram.h"
#include "backends/gpu/common/photo_bands.h"
#include "backends/gpu/common/hdr_gpu_bands.h"

#include <cstdint>
#include <cstdlib>
#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include <nlohmann/json.hpp>
#include <dxgi.h>
#include <wrl/client.h>
#endif

using namespace sony2fuji;

namespace {

constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr uint64_t kGiB = uint64_t(1) << 30;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void setSwitch(const char* value) {
#if defined(_WIN32)
    _putenv_s(kSimulatedVramEnv, value ? value : "");
#else
    if (value) setenv(kSimulatedVramEnv, value, 1);
    else unsetenv(kSimulatedVramEnv);
#endif
}

void testParsing() {
    require(parseSimulatedVramBytes(nullptr) == 0, "null is off");
    require(parseSimulatedVramBytes("") == 0, "empty is off");
    require(parseSimulatedVramBytes("0") == 0, "zero is off");
    require(parseSimulatedVramBytes("8589934592") == 8 * kGiB, "8 GiB in bytes");
    require(parseSimulatedVramBytes("8G") == 0, "suffixes are rejected, not truncated");
    require(parseSimulatedVramBytes("-1") == 0, "negative values are rejected");
    require(parseSimulatedVramBytes(" 1") == 0, "whitespace is rejected");
    require(parseSimulatedVramBytes("18446744073709551615") == UINT64_MAX, "largest value parses");
    // Without the overflow guard these wrap to 1 and 7766279631452241919, never to 0.
    require(parseSimulatedVramBytes("18446744073709551617") == 0, "overflow by one is rejected");
    require(parseSimulatedVramBytes("99999999999999999999") == 0, "a long overflow is rejected");
    require(capVramBytes(48 * kGiB, 0) == 48 * kGiB, "off keeps the real value");
    require(capVramBytes(48 * kGiB, 8 * kGiB) == 8 * kGiB, "a larger card is capped");
    require(capVramBytes(6 * kGiB, 8 * kGiB) == 6 * kGiB, "a smaller card is not raised");
    require(capVramBytes(0, 8 * kGiB) == 0, "an unknown budget stays unknown");

    // SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS (#933 G5): bit n = allocations at Tn fail.
    require(parseSimulatedDeviceOomTiers(nullptr) == 0u, "OOM switch: null is off");
    require(parseSimulatedDeviceOomTiers("") == 0u, "OOM switch: empty is off");
    require(parseSimulatedDeviceOomTiers("0") == 0b001u, "OOM switch: T0 only");
    require(parseSimulatedDeviceOomTiers("01") == 0b011u, "OOM switch: T0 and T1");
    require(parseSimulatedDeviceOomTiers("210") == 0b111u, "OOM switch: order does not matter");
    require(parseSimulatedDeviceOomTiers("3") == 0u, "OOM switch: T3 is not a GPU tier");
    require(parseSimulatedDeviceOomTiers("0,1") == 0u, "OOM switch: separators are rejected, not skipped");
    require(parseSimulatedDeviceOomTiers("T0") == 0u, "OOM switch: names are rejected");
}

// A 61 MP frame (9504 x 6336, float RGB) is 722 MB: resident on a 48 GB card, banded on an 8 GB one.
bool photoFrameResident(size_t budget) {
    return uint64_t(9504) * 6336 * sizeof(RGB) <= budget;
}

void testDerivedSizes() {
    setSwitch(nullptr);
    require(d3d11ResidentBudget(48 * kGiB, 0, kPhotoTileBytes) == 1 * kGiB, "unset: 48 GB photo budget is 1 GiB");
    require(d3d11ResidentBudget(48 * kGiB, 0, hdr::detail::kHdrBandBytes) == 1 * kGiB, "unset: 48 GB HDR budget is 1 GiB");
    require(d3d11ResidentBudget(6 * kGiB, 0, kPhotoTileBytes) == 384 * kMiB, "unset: 6 GB card is 384 MiB");
    require(d3d11ResidentBudget(0, 16 * kGiB, kPhotoTileBytes) == 1 * kGiB, "unset: shared memory sizes iGPUs");
    require(d3d11ResidentBudget(64 * kMiB, 0, kPhotoTileBytes) == kPhotoTileBytes, "unset: floor holds");
    require(effectiveVramBudget(47 * kGiB) == 47 * kGiB, "unset: DXGI budget is untouched");
    require(photoFrameResident(d3d11ResidentBudget(48 * kGiB, 0, kPhotoTileBytes)), "unset: 61 MP stays resident");

    setSwitch("8589934592");
    const size_t photo = d3d11ResidentBudget(48 * kGiB, 0, kPhotoTileBytes);
    const size_t hdrBudget = d3d11ResidentBudget(48 * kGiB, 0, hdr::detail::kHdrBandBytes);
    require(photo == 512 * kMiB, "8 GiB switch: photo budget is 512 MiB, got " + std::to_string(photo));
    require(hdrBudget == 512 * kMiB, "8 GiB switch: HDR budget is 512 MiB, got " + std::to_string(hdrBudget));
    require(!photoFrameResident(photo), "8 GiB switch: 61 MP frame goes banded");
    // HDR bands (16-byte rows per pixel at 16352 px wide) halve with the budget.
    const size_t rowBytes = size_t(16352) * 16u;
    require(hdr::detail::bandRowsForBudget(rowBytes, hdrBudget, 10880) * 2u ==
            hdr::detail::bandRowsForBudget(rowBytes, 1 * kGiB, 10880), "8 GiB switch: HDR bands halve");
    require(d3d11ResidentBudget(6 * kGiB, 0, kPhotoTileBytes) == 384 * kMiB, "8 GiB switch: 6 GB card unchanged");
    require(d3d11ResidentBudget(0, 16 * kGiB, kPhotoTileBytes) == 512 * kMiB, "8 GiB switch: iGPU shared capped");
    require(effectiveVramBudget(47 * kGiB) == 8 * kGiB, "8 GiB switch: DXGI budget capped");
    require(effectiveVramBudget(5 * kGiB) == 5 * kGiB, "8 GiB switch: smaller budget unchanged");
    require(effectiveDedicatedVram(48 * kGiB) == 8 * kGiB, "8 GiB switch: dedicated capped");

    setSwitch("not-a-number");
    require(d3d11ResidentBudget(48 * kGiB, 0, kPhotoTileBytes) == 1 * kGiB, "invalid switch is off");
    setSwitch(nullptr);
}

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
bool adapterMemory(uint32_t low, int32_t high, uint64_t& dedicated, uint64_t& shared) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT i = 0;; ++i) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) return false;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == low && desc.AdapterLuid.HighPart == high) {
            dedicated = desc.DedicatedVideoMemory;
            shared = desc.SharedSystemMemory;
            return true;
        }
    }
}

int testHardware(uint64_t cap) {
    require(parseSimulatedVramBytes(std::getenv(kSimulatedVramEnv)) == cap,
        "ctest must set the switch to the value passed on the command line");
    D3D11PhotoRenderer renderer;
    ImageData pixel(4, 4);
    RenderParams params;
    params.inputType = RenderInputType::Buffer;
    params.intent = RenderIntent::Final;
    params.preserveSourceResolution = true;
    ImageData out;
    const auto outcome = renderer.renderWithOutcome(pixel, ColorSpace::sRGB, params, 4, 4, 1, out);
    uint32_t low = 0; int32_t high = 0;
    if (!outcome.succeeded() || !renderer.isHardwareAdapter() || !renderer.adapterLuid(low, high)) {
        std::cout << "SKIP no hardware D3D11 adapter: " << outcome.message << std::endl;
        return 77;
    }
    uint64_t dedicated = 0, shared = 0;
    require(adapterMemory(low, high, dedicated, shared), "renderer adapter is enumerable");
    const uint64_t sizedFrom = capVramBytes(dedicated > 0 ? dedicated : shared, cap);
    const size_t expectedHdr = std::clamp<size_t>(size_t(sizedFrom / 16u), hdr::detail::kHdrBandBytes, size_t(kGiB));
    // 照片渲染器（#933 G2）：常驻总量为 DXGI 额度（套用开关后）的 80%，单资源上限按显存 / 4；
    // 能分带的配方沿用旧规则，单缓冲上限与 HDR 同为 clamp(显存 / 16, 一个分带, 1 GiB)。
    const size_t expectedLegacy = std::clamp<size_t>(size_t(sizedFrom / 16u), kPhotoTileBytes, size_t(kGiB));
    const GpuMemoryBudget photoBudget = renderer.memoryBudget();
    const size_t photo = renderer.residentBudgetBytes();
    const size_t hdrBudget = hdr::detail::d3d11HdrResidentBudget();
    std::cout << "adapter dedicated=" << (dedicated >> 20) << " MiB, cap=" << (cap >> 20) << " MiB, photo device budget="
              << (photoBudget.deviceBudgetBytes >> 20) << " MiB (source " << int(photoBudget.source)
              << "), other usage=" << (photoBudget.otherUsageBytes >> 20)
              << " MiB, photo resident=" << (photo >> 20) << " MiB, max buffer=" << (photoBudget.maxBufferBytes >> 20)
              << " MiB, legacy per-buffer=" << (photoBudget.legacyResidentBufferBytes >> 20)
              << " MiB, HDR budget=" << (hdrBudget >> 20) << " MiB" << std::endl;
    // Every call site is checked before failing, so one red run names each one that ignores the switch.
    std::string failures;
    auto check = [&failures](bool condition, const std::string& message) {
        if (!condition) failures += (failures.empty() ? "" : "; ") + message;
    };
    check(cap == 0 || (photoBudget.deviceBudgetBytes > 0 && photoBudget.deviceBudgetBytes <= cap),
        "photo renderer device budget ignores the switch: " + std::to_string(photoBudget.deviceBudgetBytes));
    // 常驻上限 = (额度 - 本进程账本之外的占用) 的 80%，每次渲染前重读。
    const uint64_t available = photoBudget.deviceBudgetBytes > photoBudget.otherUsageBytes
        ? photoBudget.deviceBudgetBytes - photoBudget.otherUsageBytes : 0u;
    check(photo == photoBudget.residentBudgetBytes &&
            photoBudget.residentBudgetBytes == available / 100u * kResidentBudgetPercent +
                available % 100u * kResidentBudgetPercent / 100u,
        "photo renderer resident budget is not 80% of the available budget: " + std::to_string(photo));
    check(photoBudget.maxBufferBytes == d3d11MaxResourceBytes(sizedFrom),
        "photo renderer single-buffer limit ignores the switch: " + std::to_string(photoBudget.maxBufferBytes));
    check(photoBudget.legacyResidentBufferBytes == expectedLegacy,
        "photo renderer legacy per-buffer rule ignores the switch: " +
            std::to_string(photoBudget.legacyResidentBufferBytes) + " != " + std::to_string(expectedLegacy));
    check(hdrBudget == expectedHdr, "HDR context resident budget ignores the switch: " + std::to_string(hdrBudget) +
        " != " + std::to_string(expectedHdr));

    std::ostringstream luidText;
    luidText << std::hex << ((uint64_t(uint32_t(high)) << 32) | low);
    const std::string rendererLuid = luidText.str();
    const auto devices = nlohmann::json::parse(sony2fuji_ai_get_devices());
    require(devices.value("error", std::string()).empty(), "DirectML inventory failed: " + devices.dump());
    if (devices["devices"].empty()) {
        std::cout << "DirectML inventory empty (build without DirectML); photo and HDR checked only" << std::endl;
    }
    for (const auto& device : devices["devices"]) {
        const uint64_t budget = device.value("memory_budget_bytes", uint64_t(0));
        const uint64_t dedicatedAI = device.value("dedicated_memory_bytes", uint64_t(0));
        std::cout << "DirectML " << device.value("name", std::string()) << ": dedicated=" << (dedicatedAI >> 20)
                  << " MiB, budget=" << (budget >> 20) << " MiB" << std::endl;
        check(cap == 0 || budget <= cap, "DirectML budget ignores the switch: " + std::to_string(budget));
        // Selection ranks adapters by real dedicated memory; the switch must not reorder them.
        if (device.value("luid", std::string()) == rendererLuid)
            check(dedicatedAI == dedicated, "DirectML dedicated memory used for selection was capped");
    }
    require(failures.empty(), failures);
    std::cout << "PASS hardware sizing follows " << kSimulatedVramEnv << "=" << cap << std::endl;
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::string(argv[1]) == "--d3d11") {
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
            return testHardware(argc >= 3 ? parseSimulatedVramBytes(argv[2]) : 0);
#else
            std::cout << "SKIP --d3d11 needs a Windows D3D11 build" << std::endl;
            return 77;
#endif
        }
        testParsing();
        testDerivedSizes();
        std::cout << "PASS simulated VRAM switch parsing and derived sizes" << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
