#pragma once

#include "backends/gpu/common/denoise.h"
#include "sony2fuji/raw_processor.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sony2fuji {

enum class FilterStage : uint32_t {
    SwtRows, SwtColumns, EnergyRows, Threshold, IswtColumns, IswtRows,
    GuideProducts, MeanRows, MeanColumns, GuideCoefficients, GuideReconstruct,
    PhotoEffects, Detail,
    FilmOpticsDownsample, FilmOpticsBlurH, FilmOpticsBlurV, FilmOpticsComposite,
    CaptureGaussH, CaptureGaussV, CaptureMaskAndOps, CaptureGainAndSum
};

struct FilterParams {
    uint32_t width = 0, height = 0, step = 0, level = 0;
    uint32_t channels = 0, radius = 0, stage = 0, count = 0;
    float sigma = 0, strength = 0, epsilon = 0;
    uint32_t direction = 0;
    uint32_t sourceRow = 0, outputRow = 0, baseIndex = 0, firmThreshold = 0;
    float vignette[4]{}, grain[4]{};
    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    uint32_t roiFullSize[4]{};
};
static_assert(sizeof(FilterParams) == 128 && offsetof(FilterParams, firmThreshold) == 60,
              "Native compute parameter layout");

struct FilterBuffer {
    virtual ~FilterBuffer() = default;
    virtual FilterBuffer& underlying() { return *this; }
    virtual const FilterBuffer& underlying() const { return *this; }
};
struct FilterContext { virtual ~FilterContext() = default; };
using FilterBufferPtr = std::unique_ptr<FilterBuffer>;

class FilterDevice {
public:
    virtual ~FilterDevice() = default;
    virtual std::unique_ptr<FilterContext> activate() = 0;
    virtual FilterBufferPtr allocate(size_t count, const float* input = nullptr) = 0;
    virtual void write(FilterBuffer& buffer, size_t count, const float* input) = 0;
    virtual void dispatch(FilterParams params, FilterBuffer& source, FilterBuffer* other,
                          FilterBuffer& output, FilterBuffer* secondOutput = nullptr) = 0;
    virtual void read(FilterBuffer& buffer, size_t count, float* output) = 0;
    virtual void trimPool() {}
    virtual void releaseIdleBuffers() {}
    virtual bool deviceLost() const { return false; }
    virtual void clearErrors() {}
};

class EawDevice;

struct FilterExecutionContext {
    void* nativeDevice = nullptr;
    void* nativeQueue = nullptr;
    void* nativeSurface = nullptr;
    std::unique_ptr<FilterDevice> device;
    std::shared_ptr<EawDevice> eawDevice;
};

class ScopedFilterContext {
public:
    explicit ScopedFilterContext(FilterExecutionContext* ctx) noexcept;
    ~ScopedFilterContext();
    ScopedFilterContext(const ScopedFilterContext&) = delete;
    ScopedFilterContext& operator=(const ScopedFilterContext&) = delete;
    static FilterExecutionContext* current() noexcept;
private:
    FilterExecutionContext* previous_ = nullptr;
};

void releaseIdleFilterBuffers(FilterExecutionContext& context) noexcept;

void beginFilterRender() noexcept;
bool endFilterRender() noexcept;
bool otherFilterRendersActive() noexcept;

std::unique_ptr<FilterDevice> createMetalFilterDevice(void* nativeDevice = nullptr, void* nativeQueue = nullptr);
std::unique_ptr<FilterDevice> createGlesFilterDevice(
    void* nativeDisplay = nullptr, void* nativeContext = nullptr, void* nativeSurface = nullptr);
std::unique_ptr<FilterDevice> createD3D11FilterDevice(void* nativeDevice = nullptr, void* nativeContext = nullptr);
bool computeWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                          const WaveletFilterSettings& settings, float* output);
bool computeGuidedFilter(FilterDevice& device, const float* guide, const float* input,
                         int width, int height, int radius, float epsilon, float* output);
bool computePhotoEffects(FilterDevice& device, ImageData& image, const PhotoEffectsOptions& settings,
                         const SubRectMap& roiMap = {}, bool unbounded = false);
bool computeDetailFilter(FilterDevice& device, ImageData& image, float noiseReduction, float sharpening,
                         bool unbounded = false);
bool computeFilmOptics(FilterDevice& device, ImageData& image, const FilmOpticsOptions& options,
                       const FilmOpticsField* precomputedField = nullptr,
                       const SubRectMap& roiMap = {}, bool unbounded = false);
int captureSharpeningHaloRows(float sigma, float cornerBoost, int iterations, int clipGuardRadius) noexcept;
size_t countCaptureClipRows(const uint8_t* clipBits, size_t clipRowBytes, int width, int height,
                            std::vector<uint8_t>& outRowHasClip);
void buildCaptureClipGuardBand(const uint8_t* clipBits, size_t clipRowBytes, int width, int height,
                               const std::vector<uint8_t>& rowHasClip, int clipGuardRadius,
                               int firstRow, int lastRow,
                               std::vector<uint8_t>& dilatedScratch,
                               std::vector<float>& outGuard);
bool validateCaptureSharpeningGpuRequest(const CaptureSharpeningGpuRequest& request) noexcept;
bool computeCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                              CaptureSharpeningGpuResult* result = nullptr);

bool gpuWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                      const WaveletFilterSettings& settings, float* output);
bool gpuGuidedFilter(FilterDevice& device, const float* guide, const float* input, int width, int height,
                     int radius, float epsilon, float* output);
bool gpuPhotoEffects(FilterDevice& device, ImageData& image, const PhotoEffectsOptions& settings,
                     const SubRectMap& roiMap = {}, bool unbounded = false);
bool gpuDetailFilter(FilterDevice& device, ImageData& image, float noiseReduction, float sharpening,
                     bool unbounded = false);
bool gpuFilmOptics(FilterDevice& device, ImageData& image, const FilmOpticsOptions& options,
                   const FilmOpticsField* precomputedField = nullptr,
                   const SubRectMap& roiMap = {}, bool unbounded = false);
bool gpuCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                          CaptureSharpeningGpuResult* result = nullptr);

}
