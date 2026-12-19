#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace sony2fuji {

// GPU 照片路径的显存占用登记表（#933 G1）。数字取自 D3D11 照片渲染器的实际分配
// （gpu/d3d11_photo.cpp 与 analog/gpu/d3d11_analog.cpp），按“缓冲组”登记：同一组缓冲被多个阶段
// 共用时（例如纹理与锐化 v2 都用 spAux1）只计一次。改动分配时同步改这里，
// gpu_execution_plan 测试和 125 上的记账测试（实测峰值 <= 计划 x 1.1）会对不上。

// 缓冲组按哪种尺寸计像素。
enum class GpuFootprintScale : uint8_t {
    Fixed = 0,      // 与图像尺寸无关的上界
    Source,         // 上传的源图
    Work,           // 处理尺寸（预览可能提前缩小）
    Geometry,       // 几何变换后的画布
    Output,         // 输出尺寸
    Analysis,       // 去雾 / 清晰度分析图：按源图长边缩到 <= 1024
    ToneField,      // 基础色调场：按源图长边缩到 <= 768，且不超过源图
    FilmProxy,      // 胶片光学代理图：按处理尺寸长边缩到 <= 1024
    ChromaGuided,   // 色度降噪 guided 条带：每个缓冲按 chroma_gpu::guidedScratchBytes（约 16 MiB，宽图更多）
    ChromaPatches   // 色度降噪噪声估计块：min(12, w/64) x min(12, h/64) 块，每块 4096 x 9 个 float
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
    ChromaWork,
    ChromaCandidate,
    ChromaGuided,
    ChromaPatches,
    AtmosphereFields,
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
    uint32_t bytesPerPixel;         // 组内各缓冲每像素字节之和
    uint32_t largestBytesPerPixel;  // 组内最大的单个缓冲每像素字节（检查单资源上限）
    uint64_t fixedBytes;            // 与像素数无关的部分
    uint64_t largestFixedBytes;     // 固定部分里最大的单个缓冲；0 表示不由本渲染器创建、不检查
    bool deviceLocal;               // false：STAGING 读回等 CPU 可见内存，不计入独占显存
};

inline constexpr uint64_t kFootprintMiB = uint64_t(1) << 20;

// 每一行的依据写在行尾，行号以 feature/gpu-budget-planner 分支的 d3d11_photo.cpp 为准。
inline constexpr std::array<GpuBufferFootprint, kGpuBufferGroupCount> kGpuBufferFootprints{{
    // source：RGB float 整幅源图，命中修订号时跨渲染复用（renderImpl 里 allocate(c.source, inputCount)）。
    {GpuBufferGroup::Source, "source", GpuFootprintScale::Source, 12, 12, 0, 0, true},
    // processing[0/1]：乒乓槽，各 12 B；色度降噪 scratch、污点修复、蒙版合成、Analog 胶片输出都落在这两个槽里。
    {GpuBufferGroup::PingPong, "processing[0/1]", GpuFootprintScale::Work, 24, 12, 0, 0, true},
    // resized：处理尺寸与输出尺寸不同时的缩放目标。
    {GpuBufferGroup::Resized, "resized", GpuFootprintScale::Output, 12, 12, 0, 0, true},
    // geomOut：几何输出恰好轮到 processing[1] 时才另开，按总在登记取上界。
    {GpuBufferGroup::GeometryOut, "geomOut", GpuFootprintScale::Geometry, 12, 12, 0, 0, true},
    // uint8Out：直接输出 8 位缓冲，RGB8 为 3 B、RGBA8 为 4 B，取 4。
    {GpuBufferGroup::DirectUint8, "uint8Out", GpuFootprintScale::Output, 4, 4, 0, 0, true},
    // 共享纹理输出：RT 不可绑定时的 drawTex（4 B）+ surfaceStatsClipOut（4 B）。
    {GpuBufferGroup::SurfaceTarget, "drawTex+surfaceStatsClipOut", GpuFootprintScale::Output, 8, 4, 0, 0, true},
    // 读回：withMappedRead 的 STAGING 缓冲，float 读回 12 B，8 位读回为通道数；在主机内存，不计独占显存。
    {GpuBufferGroup::ReadbackStaging, "readback staging", GpuFootprintScale::Output, 12, 12, 0, 0, false},
    // 小表：3D LUT（<= 65^3 x 12 B = 3.3 MB）、DCP 表、污点修复描述符和源图块、蒙版描述符、常量缓冲，取 16 MiB 上界。
    {GpuBufferGroup::SmallTables, "lut/dcp/descriptors", GpuFootprintScale::Fixed, 0, 0, 16 * kFootprintMiB,
        4 * kFootprintMiB, true},
    // spAux1：纹理（runTextureResident）与锐化 v2（runSharpenV2Resident）共用。
    {GpuBufferGroup::SpatialAux1, "spAux1", GpuFootprintScale::Work, 12, 12, 0, 0, true},
    // spAux2：仅锐化 v2。
    {GpuBufferGroup::SpatialAux2, "spAux2", GpuFootprintScale::Work, 12, 12, 0, 0, true},
    // localMaskWork0/1 + localMaskAux：只在某个蒙版层带空间操作（去雾/降噪/清晰度/纹理/锐化）时分配。
    {GpuBufferGroup::LocalMaskWork, "localMaskWork0/1+Aux", GpuFootprintScale::Work, 36, 12, 0, 0, true},
    // 常驻色度降噪：Lab 12 + Ab 8 + Delta 8 + Tmp2 8 + Tmp3 12 + ScA 4 + ScB 4 = 56 B。
    {GpuBufferGroup::ChromaWork, "chroma Lab/Ab/Delta/Tmp2/Tmp3/ScA/ScB", GpuFootprintScale::Work, 56, 12, 0, 0,
        true},
    // 色度降噪模式 2 的候选缓冲 chromaCand。
    {GpuBufferGroup::ChromaCandidate, "chromaCand", GpuFootprintScale::Work, 8, 8, 0, 0, true},
    // chromaGuidedA/B：两块，各按 chroma_gpu::guidedScratchBytes（目标 16 MiB，宽图至少 4 x 半径 + 32 行）。
    {GpuBufferGroup::ChromaGuided, "chromaGuidedA/B", GpuFootprintScale::ChromaGuided, 0, 0, 0, 0, true},
    // chromaPatchWork + chromaTileNoise + chromaProfile。
    {GpuBufferGroup::ChromaPatches, "chromaPatchWork", GpuFootprintScale::ChromaPatches, 0, 0, 0, 0, true},
    // 分析图：atmoAnalysis 12 + Dark 4 + Luma 4 + Tmp1 4 + Tmp4A 16 + Tmp4B 16 + dehazeField 12 + clarityField 8
    // + CPU 预计算场上传 spField 12 = 88 B；atmoHist/State/Partials 取 64 KiB。
    {GpuBufferGroup::AtmosphereFields, "atmosphere analysis + fields", GpuFootprintScale::Analysis, 88, 16,
        64 * 1024, 16 * 1024, true},
    // basicBaseField / basicField / basicTmpField / basicScratchField，各 2 个 float。
    {GpuBufferGroup::ToneField, "basic tone field", GpuFootprintScale::ToneField, 32, 8, 0, 0, true},
    // filterProxyA/Tmp/Core/Tail（泛光 3 通道 x 4 B）+ filterGlowCombined（晕光 1 + 泛光 3 通道 x 4 B）。
    {GpuBufferGroup::FilmOpticsProxy, "film optics proxies", GpuFootprintScale::FilmProxy, 64, 16, 0, 0, true},
    // 滤镜设备的空闲池（FilterBufferPool 默认 16M 个 float = 64 MiB）：小波和分带色度降噪的滤镜图用完后留在同一设备上。
    {GpuBufferGroup::FilterPool, "filter buffer pool", GpuFootprintScale::Fixed, 0, 0, 64 * kFootprintMiB, 0, true},
    // 分带路径里 Analog 的整幅 analogLinear + analogDisplay，各 12 B。
    {GpuBufferGroup::AnalogFrames, "analogLinear+analogDisplay", GpuFootprintScale::Work, 24, 12, 0, 0, true},
    // Analog 引擎内部纹理（函数返回即释放）：胶片阶段 A2 路径分配最多 3 张全尺寸 RGBA32F 纹理
    // （每张 16 B/px，见 d3d11_analog.cpp 的 makeFloat4Tex2D），其余金字塔/晕光/半分辨率为 RGBA16F（8 B/px），
    // 总量上界 96 B/px，单张上界取 16 B/px。
    {GpuBufferGroup::AnalogEngine, "analog engine textures", GpuFootprintScale::Work, 96, 16, 0, 0, true},
}};

// HDR GPU 路径（#933 G6）没有阶段登记表：各入口按 gpu/hdr_gpu_bands.h 的 hdr*ResidentBytes / hdr*Footprint
// 现算整幅常驻与分带占用（与 d3d11_hdr.cpp 的分配一一对应），交给 planGpuFootprint。这里只登记与图像尺寸
// 无关的固定部分：look 表（<= 65^3 x 12 B = 3.3 MB）、常量缓冲、错误标志、直方图与去雾采样网格，取 4 MiB 上界。
inline constexpr uint64_t kHdrFixedDeviceBytes = 4 * kFootprintMiB;

constexpr const GpuBufferFootprint& gpuBufferFootprint(GpuBufferGroup group) noexcept {
    return kGpuBufferFootprints[static_cast<size_t>(group)];
}

constexpr uint64_t gpuGroupBit(GpuBufferGroup group) noexcept {
    return uint64_t(1) << static_cast<unsigned>(group);
}

// 渲染阶段。ActiveFeatures 的每个标志都映射到至少一个阶段（gpu_admission.cpp 的映射表），
// 另有不对应开关的阶段：Core、输出方式、经典降噪锐化、以及把某个开关拆细的阶段
// （纹理、蒙版空间操作、色度模式 2）。
enum class GpuStage : uint8_t {
    Core = 0,            // 上传、逐像素调色与查找表、读回
    Resize,
    DirectUint8Output,
    SurfaceOutput,
    Detail,              // 经典降噪 / 锐化
    Wavelet,
    ChromaDenoise,
    ChromaCandidate,
    Effects,
    FilmOptics,
    Hsl,
    ToneControls,
    Atmosphere,          // 去雾 / 清晰度
    Texture,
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
    Count
};

inline constexpr size_t kGpuStageCount = static_cast<size_t>(GpuStage::Count);
static_assert(kGpuStageCount <= 64, "GpuStageSet stores stages in a 64-bit mask");

struct GpuStageFootprint {
    GpuStage stage;
    const char* name;
    uint64_t residentGroups;        // 整幅常驻（T0）时需要的缓冲组
    uint64_t partialResidentGroups; // 部分常驻（T1）前段线性期常驻的缓冲组
    uint64_t bandedGroups;          // 走分带路径（T2 或 T1 后段）时额外常驻的整幅或固定缓冲组
    bool bandable;                  // 现有分带路径（T2）能否执行
    bool partialResidentSupported;  // 能否在 T1（前段常驻 + 后段分带）执行；共享纹理输出不支持
    uint32_t haloRows;              // 分带时上下各需多读的行数（pipeline_roi.cpp 的 halo 上界）
    bool globalPrecompute;          // 需要先看整幅图（分析图、噪声估计、色调场等）
};

namespace footprint_detail {
constexpr uint64_t g(GpuBufferGroup group) noexcept { return gpuGroupBit(group); }
} // namespace footprint_detail

inline constexpr std::array<GpuStageFootprint, kGpuStageCount> kGpuStageFootprints = [] {
    using footprint_detail::g;
    using G = GpuBufferGroup;
    using S = GpuStage;
    return std::array<GpuStageFootprint, kGpuStageCount>{{
        // T1 前段通过分带流式上传输入到 processing[0]（不分配整幅 source），读回也用 16 MiB 分块 staging。
        {S::Core, "core", g(G::Source) | g(G::PingPong) | g(G::ReadbackStaging) | g(G::SmallTables),
            g(G::PingPong) | g(G::SmallTables), g(G::SmallTables), true, true, 0, false},
        {S::Resize, "resize", g(G::Resized), 0, 0, true, true, 2, false},
        {S::DirectUint8Output, "direct uint8 output", g(G::DirectUint8), 0, 0, true, true, 0, false},
        // 共享纹理输出只在整幅常驻路径实现（原“Image exceeds Direct3D 11 resident surface budget”）。
        {S::SurfaceOutput, "gpu surface output", g(G::SurfaceTarget), g(G::SurfaceTarget), 0, false, false, 0, false},
        {S::Detail, "detail", 0, 0, 0, true, true, 16, false},
        // 小波若在照片渲染前运行于同一设备，滤镜池（64 MiB）在 T1 前段期间仍处于设备账本上。
        {S::Wavelet, "wavelet", g(G::FilterPool), g(G::FilterPool), g(G::FilterPool), true, true, 268, false},
        // 分带及 T1 后段时色度降噪走 CPU 编排的滤镜图（applyChromaDenoiseWorking），显存在滤镜池里。
        {S::ChromaDenoise, "chroma denoise", g(G::ChromaWork) | g(G::ChromaGuided) | g(G::ChromaPatches),
            0, g(G::FilterPool), true, true, 32, true},
        {S::ChromaCandidate, "chroma candidate", g(G::ChromaCandidate), 0, 0, true, true, 32, true},
        {S::Effects, "effects", 0, 0, 0, true, true, 0, false},
        {S::FilmOptics, "film optics", g(G::FilmOpticsProxy), 0, g(G::FilmOpticsProxy), true, true, 0, true},
        {S::Hsl, "hsl", 0, 0, 0, true, true, 0, false},
        {S::ToneControls, "tone controls", 0, 0, 0, true, true, 0, false},
        {S::Atmosphere, "dehaze/clarity", g(G::AtmosphereFields), 0, g(G::AtmosphereFields), true, true, 0, true},
        {S::Texture, "texture", g(G::SpatialAux1), 0, 0, true, true, 14, false},
        // 基础色调场在 T1 前段线性阶段（污点修复之后）构建并应用。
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
        // Analog 扩散在前段运行，胶片模拟在后段运行（bandedGroups 含 AnalogEngine | AnalogFrames）。
        {S::Analog, "analog", g(G::AnalogEngine), g(G::AnalogEngine), g(G::AnalogEngine) | g(G::AnalogFrames),
            true, true, 0, true},
        // 污点修复与局部蒙版支持 T0 常驻、T1 部分常驻与 T2 分带（#933 G4）：
        // 污点修复环半径 <= 64（留 4 行余量 = 68）；非空间蒙版无 halo；
        // 空间蒙版单层顺序执行去雾(24)+降噪(2)+清晰度(96)+纹理(24)+锐化(9) = 155。
        {S::SpotHeal, "spot heal", 0, 0, 0, true, true, 68, false},
        {S::LocalMasks, "local masks", 0, 0, 0, true, true, 0, false},
        {S::LocalMaskSpatial, "local mask spatial ops", g(G::LocalMaskWork), g(G::LocalMaskWork), 0,
            true, true, 155, false},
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

} // namespace sony2fuji
