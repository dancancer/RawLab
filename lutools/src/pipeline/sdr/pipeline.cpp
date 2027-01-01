#include "pipeline/sdr/pipeline.h"
#include "base/gpu_software_filter.h"
#include "domain/effects/photo_local_masks_brush_cache.h"
#include "domain/effects/raster_mask_codec.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"

#include <atomic>

namespace sony2fuji {

namespace {
std::atomic<size_t> gLivePipelineCount{0u};
}

void PipelineRuntimeState::releaseGpuSourceCaches() noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    if (metalRenderer) metalRenderer->releaseSourceCache();
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (glesRenderer) glesRenderer->releaseSourceCache();
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (d3dRenderer) d3dRenderer->releaseSourceCache();
#endif
}

void PipelineRuntimeState::releaseGpuWorkspaces() noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    if (metalRenderer) metalRenderer->releaseWorkspace();
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (glesRenderer) glesRenderer->releaseWorkspace();
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (d3dRenderer) d3dRenderer->releaseWorkspace();
#endif
}

void PipelineRuntimeState::syncFilterContextToRenderer() noexcept {
    if (!filterContext) return;
#if defined(SONY2FUJI_ENABLE_GLES)
    if (glesRenderer) {
        void* dpy = glesRenderer->glesDisplayHandle();
        void* ctx = glesRenderer->glesContextHandle();
        void* surf = glesRenderer->glesSurfaceHandle();
        if (dpy && ctx &&
            (filterContext->nativeDevice != dpy ||
             filterContext->nativeQueue != ctx ||
             filterContext->nativeSurface != surf)) {
            filterContext->device.reset();
            filterContext->eawDevice.reset();
            filterContext->nativeDevice = dpy;
            filterContext->nativeQueue = ctx;
            filterContext->nativeSurface = surf;
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    if (d3dRenderer) {
        void* dev = d3dRenderer->d3d11DeviceHandle();
        void* ctx = d3dRenderer->d3d11ContextHandle();
        if (dev && ctx &&
            (filterContext->nativeDevice != dev ||
             filterContext->nativeQueue != ctx)) {
            filterContext->device.reset();
            filterContext->eawDevice.reset();
            filterContext->nativeDevice = dev;
            filterContext->nativeQueue = ctx;
        }
    }
#endif
}

Pipeline::Pipeline()
    : gpuConfig_(defaultGpuConfig()),
      runtime_(std::make_unique<PipelineRuntimeState>()),
      state_(std::make_shared<PipelineEditState>()),
      rawCache_(std::make_shared<PipelineRawCache>()),
      viewportCache_(std::make_shared<PipelineViewportCache>()),
      fieldCaches_(std::make_shared<PipelineFieldCaches>()) {
    gpuConfig_.mode = resolveEffectiveGpuMode(gpuConfig_.mode);
    gLivePipelineCount.fetch_add(1u, std::memory_order_relaxed);
}

Pipeline::~Pipeline() {
    // 最后一个会话销毁时清空两类进程级缓存。还有别的会话时不清，免得缩略图、导出、选区叠加等辅助会话
    // 结束时清掉正在编辑的照片；桌面端换照片会换会话，旧照片的笔画因此可能留着，占用由各自的预算封顶。
    if (gLivePipelineCount.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
        clearLocalMaskBrushPrefixCache();
        clearRasterMaskDecodeCache();
    }
}

size_t Pipeline::activeSessionCount() noexcept {
    return gLivePipelineCount.load(std::memory_order_acquire);
}

void Pipeline::copyConfigurationFrom(const Pipeline& source) {
    gpuConfig_ = source.gpuConfig_;
    *state_ = *source.state_;
}

void Pipeline::setCancellation(int32_t (*callback)(void*), void* context) {
    fieldCaches_->cancellation.callback = callback;
    fieldCaches_->cancellation.context = callback ? context : nullptr;
}

ProcessingCancellation Pipeline::getCancellation() const noexcept {
    return fieldCaches_ ? fieldCaches_->cancellation : ProcessingCancellation{};
}

void Pipeline::setHdrProgress(void (*callback)(void*, uint32_t, uint32_t), void* context) {
    fieldCaches_->hdrProgress.callback = callback;
    fieldCaches_->hdrProgress.context = callback ? context : nullptr;
}

HdrProgress Pipeline::getHdrProgress() const noexcept {
    return fieldCaches_ ? fieldCaches_->hdrProgress : HdrProgress{};
}

GpuMode Pipeline::resolveEffectiveGpuMode(GpuMode mode) noexcept {
#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    if (mode == GpuMode::Auto && !softwareGlesAllowedInAutoByEnv() && glesIsSoftwareRenderer()) {
        return GpuMode::Off;
    }
#endif
    return mode;
}

void Pipeline::setGpuConfig(GpuMode mode) {
    gpuConfig_.mode = resolveEffectiveGpuMode(mode);
#if defined(SONY2FUJI_ENABLE_METAL)
    if (gpuConfig_.mode == GpuMode::Off && runtime_) runtime_->metalRenderer.reset();
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (gpuConfig_.mode == GpuMode::Off && runtime_) runtime_->d3dRenderer.reset();
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (gpuConfig_.mode == GpuMode::Off && runtime_) runtime_->glesRenderer.reset();
#endif
}

uint64_t Pipeline::metalSourceUploads() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return (runtime_ && runtime_->metalRenderer) ? runtime_->metalRenderer->sourceUploadCount() : 0;
#else
    return 0;
#endif
}

uint64_t Pipeline::metalCommandBuffers() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return (runtime_ && runtime_->metalRenderer) ? runtime_->metalRenderer->commandBufferCount() : 0;
#else
    return 0;
#endif
}

bool Pipeline::metalLastRenderResident() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return runtime_ && runtime_->metalRenderer && runtime_->metalRenderer->lastRenderResident();
#else
    return false;
#endif
}

bool Pipeline::metalLastSourceZeroCopy() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return runtime_ && runtime_->metalRenderer && runtime_->metalRenderer->lastSourceZeroCopy();
#else
    return false;
#endif
}

bool Pipeline::metalLastUsedPrecompiledLibrary() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return runtime_ && runtime_->metalRenderer && runtime_->metalRenderer->lastUsedPrecompiledLibrary();
#else
    return false;
#endif
}

size_t Pipeline::metalSourceCacheBytes() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return (runtime_ && runtime_->metalRenderer) ? runtime_->metalRenderer->sourceCacheBytes() : 0;
#else
    return 0;
#endif
}

size_t Pipeline::metalWorkspaceBytes() const noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return (runtime_ && runtime_->metalRenderer) ? runtime_->metalRenderer->workspaceBytes() : 0;
#else
    return 0;
#endif
}

}
