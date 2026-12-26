#include "backends/gpu/d3d11/d3d11_photo.h"
#include "backends/gpu/common/compute_denoise.h"
#include "base/gpu_memory_budget.h"
#include "base/processing_cancellation.h"
#include "d3d11_test_hooks.h"
#undef RGB
#include <dxgi.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

using namespace sony2fuji;
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
RenderParams makeParams() {
    RenderParams p{};
    p.intent = RenderIntent::Preview;
    return p;
}
bool render(D3D11PhotoRenderer& renderer, ImageData& output) {
    ImageData input(17, 19);
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);
    return renderer.render(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
}
void recovery() {
    D3D11PhotoRenderer renderer;
    ImageData output(1, 1);
    output.pixels[0] = RGB(7, 8, 9);
    d3d11_test::initializationFailures = 2;
    require(!render(renderer, output), "injected initialization must fail");
    require(!render(renderer, output), "cooldown must fail without rebuilding");
    require(d3d11_test::photoInitializations == 1, "C7: immediate retry rebuilt the failed renderer");
    require(output.width == 1 && output.pixels[0].r == 7, "failed render published output");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(!render(renderer, output), "second initialization must fail");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(!render(renderer, output), "second cooldown must double");
    require(d3d11_test::photoInitializations == 2, "C7: exponential cooldown was not retained");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(render(renderer, output), "renderer did not recover after cooldown");
    require(d3d11_test::photoInitializations == 3, "recovery did not rebuild exactly once");
    d3d11_test::deviceStatus = DXGI_ERROR_DEVICE_REMOVED;
    require(!render(renderer, output), "removed device must fail");
    d3d11_test::deviceStatus = S_OK;
    require(!render(renderer, output), "removed device must enter cooldown");
    require(d3d11_test::photoInitializations == 3, "device loss caused an immediate rebuild");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(render(renderer, output), "successful render did not reset the failure streak");
    const int before = d3d11_test::photoInitializations;
    try {
        ProcessingCancellationScope scope({[](void*) -> int32_t { return 1; }, nullptr});
        render(renderer, output);
        require(false, "cancellation was swallowed");
    } catch (const ProcessingCancelled&) {}
    require(render(renderer, output), "cancellation incorrectly entered cooldown");
    require(d3d11_test::photoInitializations == before, "cancellation discarded the healthy device");
    ImageData input(17, 19);
    require(!renderer.render(input, ColorSpace::SonyNative, makeParams(), 17, 19, 0, output),
        "unsupported color conversion must fail");
    require(render(renderer, output), "non-device failure entered cooldown");
    require(d3d11_test::photoInitializations == before, "non-device failure discarded a healthy device");
}
void filterRecovery() {
    ImageData input(17, 19);
    d3d11_test::initializationFailures = 2;
    require(!gpuDetailFilter(input, .2f, 0), "filter initialization must fail");
    require(!gpuDetailFilter(input, .2f, 0), "filter cooldown must fail");
    require(d3d11_test::filterInitializations == 1, "C7: shared filters rebuilt without cooldown");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(!gpuDetailFilter(input, .2f, 0), "second filter initialization must fail");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(!gpuDetailFilter(input, .2f, 0), "filter cooldown must double");
    require(d3d11_test::filterInitializations == 2, "filter failure count did not survive device teardown");
    d3d11_test::now += std::chrono::milliseconds(100);
    require(gpuDetailFilter(input, .2f, 0), "shared filter did not recover");
    // GetDeviceRemovedReason 的失败码也包含 INVALID_CALL，不能只认四个设备错误码。
    for (const auto reason : {DXGI_ERROR_DEVICE_REMOVED, DXGI_ERROR_DEVICE_RESET, DXGI_ERROR_DEVICE_HUNG,
                              DXGI_ERROR_DRIVER_INTERNAL_ERROR, DXGI_ERROR_INVALID_CALL}) {
        const int before = d3d11_test::filterInitializations;
        d3d11_test::deviceStatus = reason;
        require(!gpuDetailFilter(input, .2f, 0), "removed filter device must fail");
        d3d11_test::deviceStatus = S_OK;
        require(!gpuDetailFilter(input, .2f, 0), "C7: removed filter device skipped recovery cooldown");
        require(d3d11_test::filterInitializations == before, "removed filter device rebuilt immediately");
        d3d11_test::now += std::chrono::milliseconds(100);
        require(gpuDetailFilter(input, .2f, 0), "removed filter device did not recover at its deadline");
        require(d3d11_test::filterInitializations == before + 1, "removed filter device was not recreated");
    }
}
void firstRenderError() {
    D3D11PhotoRenderer renderer;
    ImageData input(17, 19), output;
    require(!renderer.render(input, ColorSpace::SonyNative, makeParams(), 17, 19, 0, output),
        "first render must reject implicit camera-native conversion");
    require(d3d11_test::photoInitializations == 1, "test did not initialize a device");
    require(render(renderer, output), "C7: first non-device render error entered cooldown");
    require(d3d11_test::photoInitializations == 1, "first render error discarded a healthy device");
}
void firstFilterError() {
    ImageData input(17, 19);
    d3d11_test::allocationFailures = 1;
    require(!gpuDetailFilter(input, .2f, 0), "first filter allocation must fail");
    require(d3d11_test::filterInitializations == 1, "test did not initialize a filter device");
    require(gpuDetailFilter(input, .2f, 0), "C7: first non-device filter error entered cooldown");
    require(d3d11_test::filterInitializations == 1, "first filter error discarded a healthy device");
}
void diagnostics() {
    d3d11_test::initializationFailures = 0;
    d3d11_test::allocationFailures = 0;
    d3d11_test::deviceStatus = S_OK;
    D3D11PhotoRenderer renderer;
    ImageData input(17, 19), output;
    for (auto& p : input.pixels) p = RGB(.2f, .3f, .4f);

    ImageData oversized;
    oversized.width = 65536;
    oversized.height = 1;
    auto params = makeParams();
    params.sharpening = 0.25f;
    const auto oversizedOutcome = renderer.renderWithOutcome(
        oversized, ColorSpace::sRGB, params, 65536, 1, 0, output);
    require(oversizedOutcome.failure == GpuFailureKind::Unsupported &&
            oversizedOutcome.fault == GpuBackendFault::UnsupportedCapability &&
            !oversizedOutcome.message.empty(),
        "65536-wide nativeFilters render must return Unsupported with diagnostic message");

    {
        struct ScopedOomTiers {
            explicit ScopedOomTiers(const char* v) { _putenv_s("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS", v); }
            ~ScopedOomTiers() { _putenv_s("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS", ""); }
        };
        ImageData outT0, outT1, outT2, outExhausted;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, outT0).succeeded(),
            "healthy WARP T0 render must succeed");
        auto rep = renderer.lastExecutionReport();
        require(rep.planned && rep.tier == GpuExecutionTier::Resident &&
                rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 0,
            "clean WARP render reports T0 with 0 retries");
        {
            ScopedOomTiers oom("0");
            require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, outT1).succeeded(),
                "T0 device OOM must step down to T1");
            rep = renderer.lastExecutionReport();
            require(rep.planned && rep.tier == GpuExecutionTier::PartialResident &&
                    rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 1 && rep.bandRows > 0,
                "T0 OOM report must record T1, planned T0, 1 retry");
        }
        {
            ScopedOomTiers oom("01");
            require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, outT2).succeeded(),
                "T0+T1 device OOM must step down to T2");
            rep = renderer.lastExecutionReport();
            require(rep.planned && rep.tier == GpuExecutionTier::Banded &&
                    rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 2 && rep.bandRows > 0,
                "T0+T1 OOM report must record T2, planned T0, 2 retries");
        }
        {
            ScopedOomTiers oom("0");
            int asked = 0;
            const uint64_t token = registerGpuMemoryYieldCallback([&asked] {
                _putenv_s("SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS", "");
                return ++asked == 1;
            });
            ImageData again;
            const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, again);
            unregisterGpuMemoryYieldCallback(token);
            rep = renderer.lastExecutionReport();
            require(outcome.succeeded() && asked == 1 && rep.tier == GpuExecutionTier::Resident && rep.retries == 0,
                "a T0 OOM that made an idle AI model give way must render at T0 again");
            require(again.pixels.size() == outT0.pixels.size() &&
                    std::memcmp(again.pixels.data(), outT0.pixels.data(), again.pixels.size() * sizeof(RGB)) == 0,
                "the repeated T0 render must equal the undisturbed one");
        }
        {
            // 本进程别处占着显存，计划因此放不下。让出来就放得下才去要；清空了也放不下就别让人家白白放掉。
            D3D11PhotoRenderer crowded;
            for (const bool worthIt : {true, false}) {
                GpuMemoryBudget budget = defaultD3D11MemoryBudget(16u << 20);
                budget.maxBufferBytes = 256u << 20;
                budget.legacyResidentBufferBytes = 1u;
                budget.deviceBudgetBytes = uint64_t(worthIt ? 200u : 50u) << 20;
                budget.otherUsageBytes = budget.deviceBudgetBytes / 10u * 9u;
                budget.residentBudgetBytes = (budget.deviceBudgetBytes - budget.otherUsageBytes) / 100u * kResidentBudgetPercent;
                d3d11_test::photoBudget = &budget;
                int asked = 0;
                const uint64_t token = registerGpuMemoryYieldCallback([&] {
                    budget = withoutOtherUsage(budget);
                    return ++asked == 1;
                });
                ImageData shown;
                const auto outcome = crowded.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, shown);
                unregisterGpuMemoryYieldCallback(token);
                d3d11_test::photoBudget = nullptr;
                rep = crowded.lastExecutionReport();
                if (worthIt)
                    require(outcome.succeeded() && asked == 1 && rep.tier == GpuExecutionTier::Banded && rep.retries == 0,
                        "a plan that fits once an idle AI model gave way must ask for the memory and render");
                else
                    require(outcome.failure == GpuFailureKind::Unsupported && outcome.fault == GpuBackendFault::VramBudget && asked == 0,
                        "a plan that does not fit an otherwise empty card must leave the AI model alone");
            }
        }
        require(outT0.pixels.size() == outT1.pixels.size() && outT0.pixels.size() == outT2.pixels.size(),
            "step-down tiers must preserve output dimensions");
        for (size_t i = 0; i < outT0.pixels.size(); ++i) {
            require(std::abs(outT0.pixels[i].r - outT1.pixels[i].r) <= 1e-4f &&
                    std::abs(outT0.pixels[i].g - outT1.pixels[i].g) <= 1e-4f &&
                    std::abs(outT0.pixels[i].b - outT1.pixels[i].b) <= 1e-4f &&
                    std::abs(outT0.pixels[i].r - outT2.pixels[i].r) <= 1e-4f &&
                    std::abs(outT0.pixels[i].g - outT2.pixels[i].g) <= 1e-4f &&
                    std::abs(outT0.pixels[i].b - outT2.pixels[i].b) <= 1e-4f,
                "step-down T1/T2 pixels must match T0");
        }
        {
            ScopedOomTiers oom("012");
            const auto oomOut = renderer.renderWithOutcome(
                input, ColorSpace::sRGB, makeParams(), 17, 19, 0, outExhausted);
            require(oomOut.failure == GpuFailureKind::Unsupported &&
                    oomOut.fault == GpuBackendFault::VramBudget && !oomOut.message.empty(),
                "OOM on T0/T1/T2 must fail with Unsupported / VramBudget");
            rep = renderer.lastExecutionReport();
            require(rep.planned && rep.tier == GpuExecutionTier::Unsupported &&
                    rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 2 && rep.bandRows == 0,
                "exhausted OOM report must record T3, planned T0, 2 retries");
        }
    }

    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output).succeeded(),
        "healthy WARP render must succeed before device removal check");
    require(!renderer.isHardwareAdapter(),
        "WARP device must not be reported as hardware even when DXGI_ADAPTER_FLAG_SOFTWARE is omitted");
    d3d11_test::deviceStatus = DXGI_ERROR_DEVICE_REMOVED;
    const auto lostOutcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
    require(lostOutcome.failure == GpuFailureKind::ProcessingError &&
            lostOutcome.fault == GpuBackendFault::DeviceError &&
            !lostOutcome.message.empty(),
        "device removal must return ProcessingError / DeviceError with diagnostic message");
    d3d11_test::deviceStatus = S_OK;
    const auto cooldownOutcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, makeParams(), 17, 19, 0, output);
    require(cooldownOutcome.failure == GpuFailureKind::ProcessingError &&
            cooldownOutcome.fault == GpuBackendFault::Cooldown &&
            !cooldownOutcome.message.empty(),
        "cooldown after device removal must return ProcessingError / Cooldown with diagnostic message");
}
}
int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected a test case");
        const std::string name = argv[1];
        if (name == "recovery") recovery();
        else if (name == "filter-recovery") filterRecovery();
        else if (name == "first-render-error") firstRenderError();
        else if (name == "first-filter-error") firstFilterError();
        else if (name == "diagnostics") diagnostics();
        else require(false, "unknown test case");
        std::cout << "PASS: D3D11 " << argv[1] << " (WARP software adapter; no hardware GPU claim)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
