#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sony2fuji {


enum class GpuFootprintScale : uint8_t {
    Fixed = 0,
    Source,
    Work,
    Geometry,
    Output,
    Analysis,
    ToneField,
    FilmProxy,
    ChromaGuided,
    ChromaPatches,
    LocalMaskWeights,
    TextureV5Grid
};

enum class GpuBufferGroup : uint8_t {
    Source = 0,
    PingPong,
    Resized,
    GeometryOut,
    DirectUint8,
    SurfaceTarget,
    ReadbackStaging,
    SmallTables,
    SpatialAux1,
    SpatialAux2,
    LocalMaskWork,
    LocalMaskWeights,
    ChromaWork,
    ChromaCandidate,
    ChromaGuided,
    ChromaPatches,
    AtmosphereFields,
    TextureV5Field,
    ToneField,
    FilmOpticsProxy,
    FilterPool,
    AnalogFrames,
    AnalogEngine,
    Count
};

inline constexpr size_t kGpuBufferGroupCount = static_cast<size_t>(GpuBufferGroup::Count);

struct GpuBufferFootprint {
    GpuBufferGroup group;
    const char* name;
    GpuFootprintScale scale;
    uint32_t bytesPerPixel;
    uint32_t largestBytesPerPixel;
    uint64_t fixedBytes;
    uint64_t largestFixedBytes;
    bool deviceLocal;
    bool includedInLegacyLargestBuffer = true;
};

inline constexpr uint64_t kFootprintMiB = uint64_t(1) << 20;

inline constexpr std::array<GpuBufferFootprint, kGpuBufferGroupCount> kGpuBufferFootprints{{
    {GpuBufferGroup::Source, "source", GpuFootprintScale::Source, 12, 12, 0, 0, true},
    {GpuBufferGroup::PingPong, "processing[0/1]", GpuFootprintScale::Work, 24, 12, 0, 0, true},
    {GpuBufferGroup::Resized, "resized", GpuFootprintScale::Output, 12, 12, 0, 0, true},
    {GpuBufferGroup::GeometryOut, "geomOut", GpuFootprintScale::Geometry, 12, 12, 0, 0, true},
    {GpuBufferGroup::DirectUint8, "uint8Out", GpuFootprintScale::Output, 4, 4, 0, 0, true},
    {GpuBufferGroup::SurfaceTarget, "drawTex+surfaceStatsClipOut", GpuFootprintScale::Output, 8, 4, 0, 0, true},
    {GpuBufferGroup::ReadbackStaging, "readback staging", GpuFootprintScale::Output, 12, 12, 0, 0, false},
    {GpuBufferGroup::SmallTables, "lut/dcp/descriptors", GpuFootprintScale::Fixed, 0, 0, 16 * kFootprintMiB,
        4 * kFootprintMiB, true},
    {GpuBufferGroup::SpatialAux1, "spAux1", GpuFootprintScale::Work, 12, 12, 0, 0, true},
    {GpuBufferGroup::SpatialAux2, "spAux2", GpuFootprintScale::Work, 12, 12, 0, 0, true},
    {GpuBufferGroup::LocalMaskWork, "localMaskWork0/1+Aux", GpuFootprintScale::Work, 36, 12, 0, 0, true},
    {GpuBufferGroup::LocalMaskWeights, "localMaskWeights", GpuFootprintScale::LocalMaskWeights, 4, 4, 0, 0, true},
    {GpuBufferGroup::ChromaWork, "chroma Lab/Ab/Delta/Tmp2/Tmp3/ScA/ScB", GpuFootprintScale::Work, 56, 12, 0, 0,
        true},
    {GpuBufferGroup::ChromaCandidate, "chromaCand", GpuFootprintScale::Work, 8, 8, 0, 0, true},
    {GpuBufferGroup::ChromaGuided, "chromaGuidedA/B", GpuFootprintScale::ChromaGuided, 0, 0, 0, 0, true, false},
    {GpuBufferGroup::ChromaPatches, "chromaPatchWork", GpuFootprintScale::ChromaPatches, 0, 0, 0, 0, true},
    {GpuBufferGroup::AtmosphereFields, "atmosphere analysis + fields", GpuFootprintScale::Analysis, 88, 16,
        64 * 1024, 16 * 1024, true},
    {GpuBufferGroup::TextureV5Field, "texture v5 field + scratch", GpuFootprintScale::TextureV5Grid, 60, 20, 4, 4,
        true},
    {GpuBufferGroup::ToneField, "basic tone field", GpuFootprintScale::ToneField, 32, 8, 0, 0, true},
    {GpuBufferGroup::FilmOpticsProxy, "film optics proxies", GpuFootprintScale::FilmProxy, 64, 16, 0, 0, true},
    {GpuBufferGroup::FilterPool, "filter buffer pool", GpuFootprintScale::Fixed, 0, 0, 64 * kFootprintMiB, 0, true},
    {GpuBufferGroup::AnalogFrames, "analogLinear+analogDisplay", GpuFootprintScale::Work, 24, 12, 0, 0, true},
    {GpuBufferGroup::AnalogEngine, "analog engine textures", GpuFootprintScale::Work, 96, 16, 0, 0, true},
}};

inline constexpr uint64_t kHdrFixedDeviceBytes = 4 * kFootprintMiB;

constexpr const GpuBufferFootprint& gpuBufferFootprint(GpuBufferGroup group) noexcept {
    return kGpuBufferFootprints[static_cast<size_t>(group)];
}

constexpr uint64_t gpuGroupBit(GpuBufferGroup group) noexcept {
    return uint64_t(1) << static_cast<unsigned>(group);
}

enum class GpuStage : uint8_t {
    Core = 0,
    Resize,
    DirectUint8Output,
    SurfaceOutput,
    Detail,
    Wavelet,
    ChromaDenoise,
    ChromaCandidate,
    Effects,
    FilmOptics,
    Hsl,
    ToneControls,
    Atmosphere,
    Texture,
    TextureV5,
    BasicTone,
    BasicControls,
    ColorGrading,
    Calibration,
    BwMixer,
    PointColor,
    SelectiveColor,
    Geometry,
    MasterCurve,
    ChannelCurves,
    Defringe,
    SharpenV2Luminance,
    Analog,
    SpotHeal,
    LocalMasks,
    LocalMaskSpatial,
    LocalMaskWeights,
    Count
};

inline constexpr size_t kGpuStageCount = static_cast<size_t>(GpuStage::Count);
static_assert(kGpuStageCount <= 64, "GpuStageSet stores stages in a 64-bit mask");

struct GpuStageFootprint {
    GpuStage stage;
    const char* name;
    uint64_t residentGroups;
    uint64_t partialResidentGroups;
    uint64_t bandedGroups;
    bool bandable;
    bool partialResidentSupported;
    uint32_t haloRows;
    bool globalPrecompute;
};

namespace footprint_detail {
constexpr uint64_t g(GpuBufferGroup group) noexcept { return gpuGroupBit(group); }
}

inline constexpr std::array<GpuStageFootprint, kGpuStageCount> kGpuStageFootprints = [] {
    using footprint_detail::g;
    using G = GpuBufferGroup;
    using S = GpuStage;
    return std::array<GpuStageFootprint, kGpuStageCount>{{
        {S::Core, "core", g(G::Source) | g(G::PingPong) | g(G::ReadbackStaging) | g(G::SmallTables),
            g(G::PingPong) | g(G::SmallTables), g(G::SmallTables), true, true, 0, false},
        {S::Resize, "resize", g(G::Resized), 0, 0, true, true, 2, false},
        {S::DirectUint8Output, "direct uint8 output", g(G::DirectUint8), 0, 0, true, true, 0, false},
        {S::SurfaceOutput, "gpu surface output", g(G::SurfaceTarget), g(G::SurfaceTarget), 0, false, false, 0, false},
        {S::Detail, "detail", 0, 0, 0, true, true, 16, false},
        {S::Wavelet, "wavelet", g(G::FilterPool), g(G::FilterPool), g(G::FilterPool), true, true, 268, false},
        {S::ChromaDenoise, "chroma denoise", g(G::ChromaWork) | g(G::ChromaGuided) | g(G::ChromaPatches),
            0, g(G::FilterPool), true, true, 32, true},
        {S::ChromaCandidate, "chroma candidate", g(G::ChromaCandidate), 0, 0, true, true, 32, true},
        {S::Effects, "effects", 0, 0, 0, true, true, 0, false},
        {S::FilmOptics, "film optics", g(G::FilmOpticsProxy), 0, g(G::FilmOpticsProxy), true, true, 0, true},
        {S::Hsl, "hsl", 0, 0, 0, true, true, 0, false},
        {S::ToneControls, "tone controls", 0, 0, 0, true, true, 0, false},
        {S::Atmosphere, "dehaze/clarity", g(G::AtmosphereFields), 0, g(G::AtmosphereFields), true, true, 0, true},
        {S::Texture, "texture", g(G::SpatialAux1), 0, 0, true, true, 33, false},
        {S::TextureV5, "texture v5", g(G::TextureV5Field), 0, 0, true, true, 36, false},
        {S::BasicTone, "basic tone", g(G::ToneField), g(G::ToneField), g(G::ToneField), true, true, 0, true},
        {S::BasicControls, "basic controls", 0, 0, 0, true, true, 0, false},
        {S::ColorGrading, "color grading", 0, 0, 0, true, true, 0, false},
        {S::Calibration, "calibration", 0, 0, 0, true, true, 0, false},
        {S::BwMixer, "bw mixer", 0, 0, 0, true, true, 0, false},
        {S::PointColor, "point color", 0, 0, 0, true, true, 0, false},
        {S::SelectiveColor, "selective color", 0, 0, 0, true, true, 0, false},
        {S::Geometry, "geometry", g(G::GeometryOut), 0, 0, true, true, 4, false},
        {S::MasterCurve, "master curve", 0, 0, 0, true, true, 0, false},
        {S::ChannelCurves, "channel curves", 0, 0, 0, true, true, 0, false},
        {S::Defringe, "defringe", 0, 0, 0, true, true, 4, false},
        {S::SharpenV2Luminance, "sharpen v2", g(G::SpatialAux1) | g(G::SpatialAux2), 0, 0, true, true, 12, false},
        {S::Analog, "analog", g(G::AnalogEngine), g(G::AnalogEngine), g(G::AnalogEngine) | g(G::AnalogFrames),
            true, true, 0, true},
        {S::SpotHeal, "spot heal", 0, 0, 0, true, true, 68, false},
        {S::LocalMasks, "local masks", 0, 0, 0, true, true, 0, false},
        {S::LocalMaskSpatial, "local mask spatial ops", g(G::LocalMaskWork), g(G::LocalMaskWork), 0,
            true, true, 155, false},
        {S::LocalMaskWeights, "local mask saved weights", g(G::LocalMaskWeights), g(G::LocalMaskWeights), 0,
            true, true, 0, false},
    }};
}();

constexpr const GpuStageFootprint& gpuStageFootprint(GpuStage stage) noexcept {
    return kGpuStageFootprints[static_cast<size_t>(stage)];
}

constexpr bool gpuFootprintTablesOrdered() noexcept {
    for (size_t i = 0; i < kGpuBufferGroupCount; ++i) {
        if (static_cast<size_t>(kGpuBufferFootprints[i].group) != i) return false;
    }
    for (size_t i = 0; i < kGpuStageCount; ++i) {
        if (static_cast<size_t>(kGpuStageFootprints[i].stage) != i) return false;
    }
    return true;
}
static_assert(gpuFootprintTablesOrdered(), "footprint tables must be indexed by their enum");

struct GpuStageSet {
    uint64_t bits = 0;

    static constexpr GpuStageSet core() noexcept { return GpuStageSet{}.with(GpuStage::Core); }
    constexpr GpuStageSet with(GpuStage stage) const noexcept {
        return GpuStageSet{bits | (uint64_t(1) << static_cast<unsigned>(stage))};
    }
    constexpr GpuStageSet with(GpuStageSet other) const noexcept { return GpuStageSet{bits | other.bits}; }
    constexpr bool has(GpuStage stage) const noexcept {
        return (bits & (uint64_t(1) << static_cast<unsigned>(stage))) != 0;
    }
    void add(GpuStage stage) noexcept { bits |= uint64_t(1) << static_cast<unsigned>(stage); }
    constexpr bool operator==(GpuStageSet other) const noexcept { return bits == other.bits; }
};

}
