#pragma once

#include "gpu/compute_denoise.h"
#include "gpu/photo_gpu.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>

#if defined(_WIN32)
#include <malloc.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "ai/ai_session.h"
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
#include "gpu/gles_photo.h"
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
#include "gpu/d3d11_photo.h"
#endif

namespace sony2fuji {

struct FilterExecutionContext;

inline size_t hostPageSizeBytes() noexcept {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize > 0 ? static_cast<size_t>(info.dwPageSize) : size_t(4096);
#else
    const long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? static_cast<size_t>(ps) : size_t(4096);
#endif
}

struct PageAlignedRgbBuffer {
    int width = 0;
    int height = 0;
    size_t pixelCount = 0;
    size_t alignedBytes = 0;
    size_t pageSize = 0;
    RGB* dataPtr = nullptr;
    std::shared_ptr<void> owner;

    bool empty() const noexcept { return !dataPtr || pixelCount == 0 || width <= 0 || height <= 0; }
    size_t size() const noexcept { return pixelCount; }
    size_t byteSize() const noexcept { return pixelCount * sizeof(RGB); }
    const RGB* data() const noexcept { return dataPtr; }
    RGB* data() noexcept { return dataPtr; }
    const RGB& at(int x, int y) const noexcept {
        return dataPtr[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
    }

    void reset() noexcept {
        width = 0;
        height = 0;
        pixelCount = 0;
        alignedBytes = 0;
        pageSize = 0;
        dataPtr = nullptr;
        owner.reset();
    }

    bool allocate(int w, int h) {
        reset();
        if (w <= 0 || h <= 0) return true;
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        if (count > SIZE_MAX / sizeof(RGB)) return false;
        const size_t rawBytes = count * sizeof(RGB);
        const size_t ps = std::max<size_t>(hostPageSizeBytes(), alignof(RGB));
        const size_t padded = ((rawBytes + ps - 1) / ps) * ps;
        void* rawPtr = nullptr;
#if defined(_WIN32)
        rawPtr = _aligned_malloc(padded, ps);
        if (!rawPtr) return false;
        std::shared_ptr<void> holder(rawPtr, [](void* p) { _aligned_free(p); });
#else
        if (posix_memalign(&rawPtr, ps, padded) != 0 || !rawPtr) return false;
        std::shared_ptr<void> holder(rawPtr, [](void* p) { std::free(p); });
#endif
        width = w;
        height = h;
        pixelCount = count;
        alignedBytes = padded;
        pageSize = ps;
        dataPtr = static_cast<RGB*>(rawPtr);
        owner = std::move(holder);
        return true;
    }

    bool assignCopy(const RGB* pixels, int w, int h) {
        if (!pixels || w <= 0 || h <= 0) {
            reset();
            return true;
        }
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t rawBytes = count * sizeof(RGB);
        if (dataPtr && alignedBytes >= rawBytes && owner.use_count() == 1) {
            width = w;
            height = h;
            pixelCount = count;
            std::memcpy(dataPtr, pixels, rawBytes);
            return true;
        }
        if (!allocate(w, h)) return false;
        std::memcpy(dataPtr, pixels, rawBytes);
        return true;
    }

    bool assignCopy(const ImageData& image) {
        if (image.width <= 0 || image.height <= 0 ||
            image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
            reset();
            return true;
        }
        return assignCopy(image.pixels.data(), image.width, image.height);
    }

    ImageData toImageData() const {
        if (empty()) return {};
        ImageData copy(width, height);
        std::memcpy(copy.pixels.data(), dataPtr, pixelCount * sizeof(RGB));
        return copy;
    }

    GpuSourceSpan sourceSpan() const noexcept {
        GpuSourceSpan span;
        span.pixels = dataPtr;
        span.width = width;
        span.height = height;
        span.pixelCount = pixelCount;
        span.alignedBytes = alignedBytes;
        span.pageSize = pageSize;
        span.owner = owner;
        return span;
    }
};

struct PipelineRuntimeState {
    PipelineRuntimeState() = default;
    ~PipelineRuntimeState() = default;
    PipelineRuntimeState(const PipelineRuntimeState&) = delete;
    PipelineRuntimeState& operator=(const PipelineRuntimeState&) = delete;

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    std::unique_ptr<ai::AISession> ai;
#endif
#if defined(SONY2FUJI_ENABLE_METAL)
    std::unique_ptr<MetalPhotoRenderer> metalRenderer;
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    std::unique_ptr<GlesPhotoRenderer> glesRenderer;
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    std::unique_ptr<D3D11PhotoRenderer> d3dRenderer;
#endif
    std::unique_ptr<FilterExecutionContext> filterContext;
    uint64_t gpuRevision = 0;
    uint64_t rawRevision = 0;

    void releaseGpuSourceCaches() noexcept;
    void releaseGpuWorkspaces() noexcept;
};

} // namespace sony2fuji
