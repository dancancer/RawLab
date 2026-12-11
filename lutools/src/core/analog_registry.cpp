#include "core/analog_internal.h"
#include "core/analog_loader.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace {

struct AnalogRegistry {
    std::recursive_mutex mutex;
    bool registered = false;
    bool engineResolved = false;
    rawlab_analog_v1 provider{};
    // 只属于加载来的引擎；外部注册的提供者没有对应的设置函数。
    rawlab_analog_set_assets_dir_fn setAssetsDir = nullptr;
};

AnalogRegistry& registry() {
    static auto* instance = new AnalogRegistry();
    return *instance;
}

void logEngineLoadFailure(const std::string& reason) {
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_WARN, "RawLabAnalog", "RawLab Analog: %s", reason.c_str());
#else
    std::fprintf(stderr, "RawLab Analog: %s\n", reason.c_str());
#endif
}

// 只解析一次，之后不再重试；先注册的提供者已把 engineResolved 置位，加载器不会覆盖它。
void ensureEngineResolvedLocked(AnalogRegistry& r) {
    if (r.engineResolved) return;
    r.engineResolved = true;
    const sony2fuji::AnalogEngineLoad load = sony2fuji::loadAnalogEngine();
    if (load.loaded) {
        r.provider = load.provider;
        r.setAssetsDir = load.setAssetsDir;
        r.registered = true;
    } else if (!load.libraryMissing) {
        logEngineLoadFailure(load.reason);
    }
}

bool copyActiveProvider(rawlab_analog_v1& out) {
    auto& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    ensureEngineResolvedLocked(r);
    if (!r.registered) return false;
    out = r.provider;
    return true;
}

// 不触发引擎解析：引擎还没解析说明从未运行过，不会有绑在任何设备上的对象。
bool copyResolvedProvider(rawlab_analog_v1& out) {
    auto& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    if (!r.engineResolved || !r.registered) return false;
    out = r.provider;
    return true;
}

sony2fuji::RenderStatus mapAnalogStatus(int32_t code) noexcept {
    switch (code) {
        case RAWLAB_ANALOG_OK: return sony2fuji::RenderStatus::Ok;
        case RAWLAB_ANALOG_INVALID_ARGUMENT: return sony2fuji::RenderStatus::InvalidArgument;
        case RAWLAB_ANALOG_UNAVAILABLE: return sony2fuji::RenderStatus::Unsupported;
        case RAWLAB_ANALOG_OUT_OF_MEMORY: return sony2fuji::RenderStatus::OutOfMemory;
        case RAWLAB_ANALOG_CANCELLED: return sony2fuji::RenderStatus::Cancelled;
        case RAWLAB_ANALOG_LICENSE_REQUIRED: return sony2fuji::RenderStatus::LicenseRequired;
        default: return sony2fuji::RenderStatus::ProcessingError;
    }
}

char* duplicateProviderString(const rawlab_analog_v1& p, char* providerOwned) {
    if (!providerOwned) return nullptr;
    const size_t len = std::strlen(providerOwned);
    char* copy = static_cast<char*>(std::malloc(len + 1u));
    if (copy) std::memcpy(copy, providerOwned, len + 1u);
    if (p.free_string) p.free_string(providerOwned);
    return copy;
}

} // namespace

extern "C" int32_t sony2fuji_register_analog_extension(const rawlab_analog_v1* provider) {
    if (!provider || sony2fuji::validateAnalogProvider(*provider) != nullptr) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    auto& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    r.engineResolved = true;
    r.provider = *provider;
    r.setAssetsDir = nullptr;
    r.registered = true;
    return RAWLAB_ANALOG_OK;
}

extern "C" void sony2fuji_unregister_analog_extension(void) {
    auto& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    r.engineResolved = true;
    r.provider = {};
    r.setAssetsDir = nullptr;
    r.registered = false;
}

extern "C" int32_t sony2fuji_analog_available(uint32_t* out_capabilities) {
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p)) {
        if (out_capabilities) *out_capabilities = RAWLAB_ANALOG_CAP_NONE;
        return 0;
    }
    if (out_capabilities) *out_capabilities = p.capabilities;
    return 1;
}

extern "C" int32_t sony2fuji_analog_set_assets_dir(const char* dir) {
    rawlab_analog_set_assets_dir_fn setAssetsDir = nullptr;
    {
        auto& r = registry();
        std::lock_guard<std::recursive_mutex> lock(r.mutex);
        ensureEngineResolvedLocked(r);
        setAssetsDir = r.setAssetsDir;
    }
    if (!dir || !*dir) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!setAssetsDir) return RAWLAB_ANALOG_UNAVAILABLE;
    setAssetsDir(dir);
    return RAWLAB_ANALOG_OK;
}

extern "C" int32_t sony2fuji_analog_copy_catalog_json(char** out_json) {
    if (!out_json) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    *out_json = nullptr;
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.query_catalog_json) return RAWLAB_ANALOG_UNAVAILABLE;
    char* raw = nullptr;
    const int32_t rc = p.query_catalog_json(p.context, &raw);
    if (rc != RAWLAB_ANALOG_OK) {
        if (raw && p.free_string) p.free_string(raw);
        return rc;
    }
    *out_json = duplicateProviderString(p, raw);
    return *out_json ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_OUT_OF_MEMORY;
}

extern "C" int32_t sony2fuji_analog_copy_license_status_json(char** out_json) {
    if (!out_json) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    *out_json = nullptr;
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.get_license_status_json) return RAWLAB_ANALOG_UNAVAILABLE;
    char* raw = nullptr;
    const int32_t rc = p.get_license_status_json(p.context, &raw);
    if (rc != RAWLAB_ANALOG_OK) {
        if (raw && p.free_string) p.free_string(raw);
        return rc;
    }
    *out_json = duplicateProviderString(p, raw);
    return *out_json ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_OUT_OF_MEMORY;
}

extern "C" int32_t sony2fuji_analog_activate_license(const char* token, char** out_status_json) {
    if (out_status_json) *out_status_json = nullptr;
    if (!token || !*token) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.activate_license_token) return RAWLAB_ANALOG_UNAVAILABLE;
    char* raw = nullptr;
    const int32_t rc = p.activate_license_token(p.context, token, out_status_json ? &raw : nullptr);
    if (out_status_json && raw) {
        *out_status_json = duplicateProviderString(p, raw);
    } else if (raw && p.free_string) {
        p.free_string(raw);
    }
    return rc;
}

extern "C" int32_t sony2fuji_analog_clear_license(void) {
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.clear_license_token) return RAWLAB_ANALOG_UNAVAILABLE;
    return p.clear_license_token(p.context);
}

extern "C" void sony2fuji_analog_trim_memory(void) {
    rawlab_analog_v1 p{};
    if (copyActiveProvider(p) && p.trim_memory) {
        p.trim_memory(p.context);
    }
}

extern "C" void sony2fuji_analog_free_string(char* ptr) {
    std::free(ptr);
}

namespace sony2fuji {

AnalogOptions analogOptionsForRender(const AnalogOptions& options) {
    AnalogOptions out = options;
    if (out.active() && sony2fuji_analog_available(nullptr) == 0) {
        out.diffusionEnabled = false;
        out.filmEnabled = false;
    }
    return out;
}

uint32_t analogProviderCapabilities() noexcept {
    uint32_t caps = RAWLAB_ANALOG_CAP_NONE;
    (void)sony2fuji_analog_available(&caps);
    return caps;
}

bool analogSupportsMetalGpu() noexcept {
    return (analogProviderCapabilities() & RAWLAB_ANALOG_CAP_METAL) != 0u;
}

bool analogSupportsGlesGpu() noexcept {
    return (analogProviderCapabilities() & RAWLAB_ANALOG_CAP_GLES) != 0u;
}

bool analogSupportsD3d11Gpu() noexcept {
    return (analogProviderCapabilities() & RAWLAB_ANALOG_CAP_D3D11) != 0u;
}

int analogRoiHaloPx(const AnalogOptions& options, int fullWidth, int fullHeight, float exifFocal35mm, uint32_t purpose) {
    const bool diffusion = options.diffusionEnabled && !options.diffusionJson.empty();
    const bool film = options.filmEnabled && !options.filmJson.empty();
    if ((!diffusion && !film) || fullWidth <= 0 || fullHeight <= 0) return 0;
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.query_roi_halo_px) return 0;

    rawlab_analog_halo_query_v1 query{};
    query.struct_size = sizeof(query);
    query.purpose = purpose;
    query.diffusion_json = diffusion ? options.diffusionJson.c_str() : nullptr;
    query.film_json = film ? options.filmJson.c_str() : nullptr;
    query.full_width = fullWidth;
    query.full_height = fullHeight;
    query.exif_focal_35mm = exifFocal35mm;

    int32_t halo = 0;
    if (p.query_roi_halo_px(p.context, &query, &halo) != RAWLAB_ANALOG_OK || halo <= 0) return 0;
    return static_cast<int>(std::min<int32_t>(halo, std::max(fullWidth, fullHeight)));
}

void analogReleaseGpuDevice(uint32_t backend, void* device) {
    if (!device) return;
    rawlab_analog_v1 p{};
    if (!copyResolvedProvider(p) || !p.release_gpu_device) return;
    p.release_gpu_device(p.context, backend, device);
}

RenderStatus runAnalogDiffusionCpu(
    ImageData& image,
    const AnalogOptions& options,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
) {
    if (!options.diffusionEnabled) return RenderStatus::Ok;
    if (options.diffusionJson.empty()) return RenderStatus::InvalidArgument;
    if (image.width <= 0 || image.height <= 0 || image.pixels.empty()) return RenderStatus::InvalidArgument;

    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_diffusion_cpu) return RenderStatus::Unsupported;

    rawlab_analog_linear_view_v1 view{};
    view.struct_size = sizeof(view);
    view.rgb = &image.pixels[0].r;
    view.width = image.width;
    view.height = image.height;
    view.full_width = fullWidth > 0 ? fullWidth : image.width;
    view.full_height = fullHeight > 0 ? fullHeight : image.height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_diffusion_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.diffusionJson.c_str();
    exec.exif_focal_35mm = exifFocal35mm;
    exec.is_display_input = displayInput ? 1 : 0;

    static_assert(sizeof(RGB) == 3 * sizeof(float), "RGB must remain tightly packed float3");
    return mapAnalogStatus(p.run_diffusion_cpu(p.context, &view, &exec));
}

RenderStatus runAnalogFilmCpu(
    ImageData& image,
    const AnalogOptions& options,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
) {
    if (!options.filmEnabled) return RenderStatus::Ok;
    if (options.filmJson.empty()) return RenderStatus::InvalidArgument;
    if (image.width <= 0 || image.height <= 0 || image.pixels.empty()) return RenderStatus::InvalidArgument;

    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_film_cpu) return RenderStatus::Unsupported;

    ImageData output(image.width, image.height);
    rawlab_analog_linear_view_v1 inView{};
    inView.struct_size = sizeof(inView);
    inView.rgb = &image.pixels[0].r;
    inView.width = image.width;
    inView.height = image.height;
    inView.full_width = fullWidth > 0 ? fullWidth : image.width;
    inView.full_height = fullHeight > 0 ? fullHeight : image.height;
    fillAnalogRoi(inView, roiMap);

    rawlab_analog_linear_view_v1 outView = inView;
    outView.rgb = &output.pixels[0].r;

    rawlab_analog_film_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.filmJson.c_str();
    exec.strength_override = -1.0f;
    exec.is_display_input = displayInput ? 1 : 0;
    exec.seed = seed;

    const RenderStatus st = mapAnalogStatus(p.run_film_cpu(p.context, &inView, &outView, &exec));
    if (st == RenderStatus::Ok) {
        image = std::move(output);
    }
    return st;
}

RenderStatus runAnalogDiffusionMetal(
    void* mtlDevice,
    void* mtlCommandQueue,
    void* linearBuffer,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
) {
    if (!options.diffusionEnabled) return RenderStatus::Ok;
    if (options.diffusionJson.empty() || !mtlDevice || !mtlCommandQueue || !linearBuffer) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_diffusion_metal) return RenderStatus::Unsupported;

    rawlab_analog_metal_view_v1 view{};
    view.struct_size = sizeof(view);
    view.mtl_device = mtlDevice;
    view.mtl_command_queue = mtlCommandQueue;
    view.linear_in_buffer = linearBuffer;
    view.output_buffer = linearBuffer;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_diffusion_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.diffusionJson.c_str();
    exec.exif_focal_35mm = exifFocal35mm;
    exec.is_display_input = displayInput ? 1 : 0;

    return mapAnalogStatus(p.run_diffusion_metal(p.context, &view, &exec));
}

RenderStatus runAnalogFilmMetal(
    void* mtlDevice,
    void* mtlCommandQueue,
    void* linearInBuffer,
    void* displayOutBuffer,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
) {
    if (!options.filmEnabled) return RenderStatus::Ok;
    if (options.filmJson.empty() || !mtlDevice || !mtlCommandQueue || !linearInBuffer || !displayOutBuffer) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_film_metal) return RenderStatus::Unsupported;

    rawlab_analog_metal_view_v1 view{};
    view.struct_size = sizeof(view);
    view.mtl_device = mtlDevice;
    view.mtl_command_queue = mtlCommandQueue;
    view.linear_in_buffer = linearInBuffer;
    view.output_buffer = displayOutBuffer;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_film_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.filmJson.c_str();
    exec.strength_override = -1.0f;
    exec.is_display_input = displayInput ? 1 : 0;
    exec.seed = seed;

    return mapAnalogStatus(p.run_film_metal(p.context, &view, &exec));
}

RenderStatus runAnalogDiffusionGles(
    uint32_t linearTex,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
) {
    if (!options.diffusionEnabled) return RenderStatus::Ok;
    if (options.diffusionJson.empty() || linearTex == 0u || width <= 0 || height <= 0) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_diffusion_gles) return RenderStatus::Unsupported;

    rawlab_analog_gles_view_v1 view{};
    view.struct_size = sizeof(view);
    view.linear_in_tex = linearTex;
    view.output_tex = linearTex;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_diffusion_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.diffusionJson.c_str();
    exec.exif_focal_35mm = exifFocal35mm;
    exec.is_display_input = displayInput ? 1 : 0;

    return mapAnalogStatus(p.run_diffusion_gles(p.context, &view, &exec));
}

RenderStatus runAnalogFilmGles(
    uint32_t linearInTex,
    uint32_t displayOutTex,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
) {
    if (!options.filmEnabled) return RenderStatus::Ok;
    if (options.filmJson.empty() || linearInTex == 0u || displayOutTex == 0u || width <= 0 || height <= 0) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_film_gles) return RenderStatus::Unsupported;

    rawlab_analog_gles_view_v1 view{};
    view.struct_size = sizeof(view);
    view.linear_in_tex = linearInTex;
    view.output_tex = displayOutTex;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_film_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.filmJson.c_str();
    exec.strength_override = -1.0f;
    exec.is_display_input = displayInput ? 1 : 0;
    exec.seed = seed;

    return mapAnalogStatus(p.run_film_gles(p.context, &view, &exec));
}

RenderStatus runAnalogDiffusionD3d11(
    void* d3dDevice,
    void* d3dContext,
    void* linearInSrv,
    void* linearInUav,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
) {
    if (!options.diffusionEnabled) return RenderStatus::Ok;
    if (options.diffusionJson.empty() || !d3dDevice || !d3dContext || !linearInSrv || !linearInUav ||
        width <= 0 || height <= 0) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_diffusion_d3d11) return RenderStatus::Unsupported;

    rawlab_analog_d3d11_view_v1 view{};
    view.struct_size = sizeof(view);
    view.d3d_device = d3dDevice;
    view.d3d_context = d3dContext;
    view.linear_in_srv = linearInSrv;
    view.linear_in_uav = linearInUav;
    view.output_uav = linearInUav;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_diffusion_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.diffusionJson.c_str();
    exec.exif_focal_35mm = exifFocal35mm;
    exec.is_display_input = displayInput ? 1 : 0;

    return mapAnalogStatus(p.run_diffusion_d3d11(p.context, &view, &exec));
}

RenderStatus runAnalogFilmD3d11(
    void* d3dDevice,
    void* d3dContext,
    void* linearInSrv,
    void* displayOutUav,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
) {
    if (!options.filmEnabled) return RenderStatus::Ok;
    if (options.filmJson.empty() || !d3dDevice || !d3dContext || !linearInSrv || !displayOutUav ||
        width <= 0 || height <= 0) {
        return RenderStatus::InvalidArgument;
    }
    rawlab_analog_v1 p{};
    if (!copyActiveProvider(p) || !p.run_film_d3d11) return RenderStatus::Unsupported;

    rawlab_analog_d3d11_view_v1 view{};
    view.struct_size = sizeof(view);
    view.d3d_device = d3dDevice;
    view.d3d_context = d3dContext;
    view.linear_in_srv = linearInSrv;
    view.linear_in_uav = nullptr;
    view.output_uav = displayOutUav;
    view.width = width;
    view.height = height;
    view.full_width = fullWidth > 0 ? fullWidth : width;
    view.full_height = fullHeight > 0 ? fullHeight : height;
    fillAnalogRoi(view, roiMap);

    rawlab_analog_film_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = purpose;
    exec.params_json = options.filmJson.c_str();
    exec.strength_override = -1.0f;
    exec.is_display_input = displayInput ? 1 : 0;
    exec.seed = seed;

    return mapAnalogStatus(p.run_film_d3d11(p.context, &view, &exec));
}

} // namespace sony2fuji
