#include "pipeline/sdr/analog_loader.h"

#include "domain/recipe/analog_internal.h"

#include <string>

#if defined(RAWLAB_ANALOG_LINKED)
extern "C" int32_t rawlab_analog_get_provider_v1(rawlab_analog_v1* out_provider);
extern "C" void rawlab_analog_set_assets_dir(const char* dir);
#endif

namespace sony2fuji {

const char* validateAnalogProvider(const rawlab_analog_v1& provider) {
    if (provider.abi_version != RAWLAB_ANALOG_ABI_VERSION) return "abi_version mismatch";
    if (provider.struct_size != sizeof(rawlab_analog_v1)) return "struct_size mismatch";
    const uint32_t caps = provider.capabilities;
    if ((caps & RAWLAB_ANALOG_CAP_CPU) != 0u && (!provider.run_diffusion_cpu || !provider.run_film_cpu)) {
        return "CPU capability declared without CPU callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_METAL) != 0u && (!provider.run_diffusion_metal || !provider.run_film_metal)) {
        return "Metal capability declared without Metal callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_GLES) != 0u && (!provider.run_diffusion_gles || !provider.run_film_gles)) {
        return "GLES capability declared without GLES callbacks";
    }
    if ((caps & RAWLAB_ANALOG_CAP_D3D11) != 0u && (!provider.run_diffusion_d3d11 || !provider.run_film_d3d11)) {
        return "D3D11 capability declared without D3D11 callbacks";
    }
    // 放大预览按引擎报告的预留边多渲染一圈；有渲染回调却不报，视口边缘会被截断。
    const bool hasRunCallback = provider.run_diffusion_cpu || provider.run_film_cpu ||
        provider.run_diffusion_metal || provider.run_film_metal ||
        provider.run_diffusion_gles || provider.run_film_gles ||
        provider.run_diffusion_d3d11 || provider.run_film_d3d11;
    if (hasRunCallback && !provider.query_roi_halo_px) {
        return "render callbacks without query_roi_halo_px";
    }
    // 会话销毁设备前只释放绑在该设备上的引擎缓存，不能退回进程级 trim。
    const uint32_t gpuCaps = RAWLAB_ANALOG_CAP_METAL | RAWLAB_ANALOG_CAP_GLES | RAWLAB_ANALOG_CAP_D3D11;
    if ((caps & gpuCaps) != 0u && !provider.release_gpu_device) {
        return "GPU capability declared without release_gpu_device";
    }
    return nullptr;
}

AnalogEngineLoad loadAnalogEngine() {
#if defined(RAWLAB_ANALOG_LINKED)
    AnalogEngineLoad out;
    rawlab_analog_v1 provider{};
    const int32_t status = rawlab_analog_get_provider_v1(&provider);
    if (status != RAWLAB_ANALOG_OK) {
        out.reason = "rawlab_analog_get_provider_v1 returned status " + std::to_string(status);
        return out;
    }
    if (const char* failure = validateAnalogProvider(provider)) {
        out.reason = failure;
        return out;
    }
    out.loaded = true;
    out.provider = provider;
    out.setAssetsDir = &rawlab_analog_set_assets_dir;
    return out;
#else
    AnalogEngineLoad out;
    out.engineMissing = true;
    return out;
#endif
}

} // namespace sony2fuji
