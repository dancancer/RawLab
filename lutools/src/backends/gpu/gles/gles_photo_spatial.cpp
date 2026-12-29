#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {

using namespace gles_photo_detail;

void GlesPhotoContext::dispatchSpatial(const SpatialGpuParams& sp, int srcIndex, int dstIndex, int auxIndex) {
    checkProcessingCancellation();
    const size_t count = static_cast<size_t>(sp.width) * static_cast<size_t>(sp.rows);
    if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
    glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(SpatialGpuParams), &sp);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, spatialUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIndex]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIndex]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[auxIndex]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[3]);
    glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runSpatialResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                 SpatialGpuParams sp, const std::vector<float>* fieldData) {
    glUseProgram(spatialProgram);
    uploadField(fieldData);
    ensureDummyAux();
    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    dispatchSpatial(sp, srcIdx, dstIdx, 5);
}

void GlesPhotoContext::runSpatialResidentWithBuffer(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                           SpatialGpuParams sp, GLuint fieldBuf) {
    glUseProgram(spatialProgram);
    ensureDummyAux();
    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    const size_t count = static_cast<size_t>(sp.width) * static_cast<size_t>(sp.rows);
    if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
    glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(SpatialGpuParams), &sp);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, spatialUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[5]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, fieldBuf);
    glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runTextureResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                 float sigma, float strength) {
    glUseProgram(spatialProgram);
    uploadField(nullptr);
    const size_t bytes = static_cast<size_t>(w) * h * sizeof(RGB);
    allocate(5, bytes);
    allocate(dstIdx, bytes);
    SpatialGpuParams sp{};
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    sp.strength = strength;
    fillSpatialGaussianWeights(sigma, 12, sp);
    sp.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
    dispatchSpatial(sp, srcIdx, 5, srcIdx);
    sp.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
    dispatchSpatial(sp, srcIdx, dstIdx, 5);
}

void GlesPhotoContext::runSharpenV2Resident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                   float amount, const SharpenV2Options& opts, bool unbounded) {
    glUseProgram(spatialProgram);
    uploadField(nullptr);
    const size_t bytes = static_cast<size_t>(w) * h * sizeof(RGB);
    allocate(5, bytes);
    allocate(6, bytes);
    allocate(dstIdx, bytes);
    const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
    SpatialGpuParams sp{};
    sp.width = w; sp.height = h;
    sp.rowOffset = 0u; sp.rows = h;
    sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
    sp.bandDims[0] = h; sp.bandDims[1] = h;
    fillSpatialSharpenV2Params(amount, opts, sp, unbounded);
    fillSpatialGaussianWeights(radius, 9, sp);
    const uint32_t rMask = opts.masking > 0.0f
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
        : 0u;
    sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
    dispatchSpatial(sp, srcIdx, 5, srcIdx);
    sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
    dispatchSpatial(sp, 5, 6, 5);
    int auxSlot = 6;
    auto spApply = sp;
    if (rMask > 0u) {
        auto spMask = sp;
        fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
        spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
        dispatchSpatial(spMask, 6, 5, 6);
        auxSlot = 5;
        spApply = spMask;
    }
    spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
    dispatchSpatial(spApply, srcIdx, dstIdx, auxSlot);
}

void GlesPhotoContext::spatialBands(const ImageData& input, ImageData& output,
                                           SpatialGpuParams spTemplate, uint32_t halo,
                                           const std::vector<float>* fieldData) {
    glUseProgram(spatialProgram);
    uploadField(fieldData);
    ensureDummyAux();
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
    const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        upload(input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * rowBytes);
        const size_t dstBytes = size_t(band.rows) * rowBytes;
        allocate(2, dstBytes);
        auto sp = spTemplate;
        sp.width = w; sp.height = h;
        sp.rowOffset = row; sp.rows = band.rows;
        sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
        dispatchSpatial(sp, 0, 2, 5);
        read(output.pixels.data() + size_t(row) * w, dstBytes);
        row += band.rows;
    }
}

void GlesPhotoContext::spatialTextureBands(const ImageData& input, ImageData& output,
                                                  float sigma, float strength) {
    glUseProgram(spatialProgram);
    uploadField(nullptr);
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    SpatialGpuParams spBase{};
    spBase.strength = strength;
    fillSpatialGaussianWeights(sigma, 12, spBase);
    const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
    const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, spBase.radius);
        const uint32_t bandRows = band.last - band.first + 1u;
        const size_t bandBytes = size_t(bandRows) * rowBytes;
        upload(input.pixels.data() + size_t(band.first) * w, bandBytes);
        allocate(5, bandBytes);
        auto spH = spBase;
        spH.width = w; spH.height = h;
        spH.rowOffset = band.first; spH.rows = bandRows;
        spH.srcRowOffset = band.first; spH.auxRowOffset = band.first;
        spH.bandDims[0] = bandRows; spH.bandDims[1] = bandRows;
        spH.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
        dispatchSpatial(spH, 0, 5, 0);

        const size_t dstBytes = size_t(band.rows) * rowBytes;
        allocate(2, dstBytes);
        auto spV = spH;
        spV.rowOffset = row; spV.rows = band.rows;
        spV.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
        dispatchSpatial(spV, 0, 2, 5);
        read(output.pixels.data() + size_t(row) * w, dstBytes);
        row += band.rows;
    }
}

void GlesPhotoContext::spatialSharpenV2Bands(const ImageData& input, ImageData& output,
                                                    float amount, const SharpenV2Options& opts, bool unbounded) {
    glUseProgram(spatialProgram);
    uploadField(nullptr);
    const uint32_t w = static_cast<uint32_t>(input.width);
    const uint32_t h = static_cast<uint32_t>(input.height);
    const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
    SpatialGpuParams spSharp{};
    fillSpatialSharpenV2Params(amount, opts, spSharp, unbounded);
    fillSpatialGaussianWeights(radius, 9, spSharp);
    const uint32_t rMask = opts.masking > 0.0f
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
        : 0u;
    const uint32_t halo = rMask + std::max(spSharp.radius, 1u) + 1u;
    const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
    const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
    for (uint32_t row = 0; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        const size_t bandBytes = size_t(bandRows) * rowBytes;
        upload(input.pixels.data() + size_t(band.first) * w, bandBytes);
        allocate(5, bandBytes);
        allocate(6, bandBytes);
        auto sp = spSharp;
        sp.width = w; sp.height = h;
        sp.rowOffset = band.first; sp.rows = bandRows;
        sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
        sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;

        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
        dispatchSpatial(sp, 0, 5, 0);
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
        dispatchSpatial(sp, 5, 6, 5);
        int auxSlot = 6;
        auto spApply = sp;
        if (rMask > 0u) {
            auto spMask = sp;
            fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
            spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
            dispatchSpatial(spMask, 6, 5, 6);
            auxSlot = 5;
            spApply = spMask;
        }
        const size_t dstBytes = size_t(band.rows) * rowBytes;
        allocate(2, dstBytes);
        spApply.rowOffset = row; spApply.rows = band.rows;
        spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
        dispatchSpatial(spApply, 0, 2, auxSlot);
        read(output.pixels.data() + size_t(row) * w, dstBytes);
        row += band.rows;
    }
}

void GlesPhotoContext::ensureAtmoProgram() {
    if (atmoProgram) return;
    if (maxSharedMem < 12288) {
        throw GpuCapabilityLimitError("GLES compute shared memory insufficient for atmosphere analysis");
    }
    const GLuint compiled = makeProgram("photo_atmo", kPhotoAtmoShader, &programCacheStats);
    try {
        if (!atmoUbo) {
            glGenBuffers(1, &atmoUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(AtmoUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        checkGL();
        atmoProgram = compiled;
    } catch (...) {
        glDeleteProgram(compiled);
        throw;
    }
}

void GlesPhotoContext::runDehazeGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                                           ProcessingVersion version, uint32_t targetGamut, uint64_t cacheKey,
                                           DehazeAnalysis* cachePtr, bool syncCache,
                                           SpatialGpuParams& spDehaze, GLuint& outFieldBuf) {
    ensureAtmoProgram();
    const int sw = diagSrcW > 0 ? diagSrcW : static_cast<int>(w);
    const int sh = diagSrcH > 0 ? diagSrcH : static_cast<int>(h);
    const double scale = std::min(1.0, 1024.0 / std::max(sw, sh));
    const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sw * scale))));
    const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sh * scale))));
    const size_t plane = static_cast<size_t>(aw) * ah;
    const size_t outBytes = (((plane * 3u + 4u) + 1u) & ~size_t(1u)) * sizeof(float);
    const bool basicV3 = usesBasicV3Controls(version);
    const bool basicV5 = usesBasicV5Controls(version);
    const float minTrans = basicV5 ? 0.06f : (basicV3 ? 0.2f : 0.5f);
    const uint32_t flags0 = (basicV3 ? 1u : 0u) | (basicV5 ? (2u | ((targetGamut & 3u) << 2u)) : 0u);

    if (cacheKey != 0u && dehazeCacheKey == cacheKey && dehazeCacheAw == aw && dehazeCacheAh == ah &&
        workCapacities[5] >= outBytes) {
        spDehaze.flags[0] = flags0;
        spDehaze.flags[1] = aw;
        spDehaze.flags[2] = ah;
        spDehaze.flags[3] = 0u;
        spDehaze.airlight[3] = -minTrans;
        outFieldBuf = workBuffers[5];
        return;
    }
    if (cachePtr && cacheKey != 0u && cachePtr->fingerprint == cacheKey &&
        cachePtr->processingVersion == version &&
        cachePtr->targetGamut == static_cast<TargetGamut>(targetGamut) &&
        cachePtr->width == static_cast<int>(aw) && cachePtr->height == static_cast<int>(ah) &&
        cachePtr->slope.size() == plane && cachePtr->intercept.size() == plane &&
        (basicV5 || cachePtr->variance.size() == plane)) {
        std::vector<float> dehazeData;
        packDehazeAnalysisBuffer(*cachePtr, dehazeData, spDehaze);
        allocateWork(5, dehazeData.size() * sizeof(float));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(dehazeData.size() * sizeof(float)), dehazeData.data());
        checkGL();
        dehazeCacheKey = cacheKey; dehazeCacheAw = aw; dehazeCacheAh = ah;
        outFieldBuf = workBuffers[5];
        return;
    }

    const int longEdge = static_cast<int>(std::max(aw, ah));
    const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.0075))));
    const uint32_t r2 = basicV5 ? static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.03)))) : radius;
    const uint32_t gRadius = basicV5 ? static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(longEdge * 0.06)))) : (radius * 2u);
    const uint32_t topCount = static_cast<uint32_t>(std::max<size_t>(1u, plane / (basicV5 ? 200u : 500u)));
    const uint32_t airOffset = static_cast<uint32_t>(std::max<size_t>(plane * 4u, 2048u));
    allocateWork(3, plane * 4u * sizeof(float));
    allocateWork(4, plane * 4u * sizeof(float));
    allocateWork(5, outBytes);
    allocateWork(7, (static_cast<size_t>(airOffset) + 4u) * sizeof(uint32_t));

    const uint32_t baseCfg = (basicV3 ? 1u : 0u) | (basicV5 ? 2u : 0u);
    AtmoUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = aw; ubo.dims[3] = ah;
    ubo.cfg[2] = baseCfg;
    ubo.cfg[3] = topCount;
    ubo.extra[0] = airOffset;
    ubo.extra[1] = 2056u;
    ubo.extra[2] = targetGamut & 3u;
    ubo.scalars[0] = 0.001f;
    ubo.scalars[1] = minTrans;

    glUseProgram(atmoProgram);
    const GLuint planeGroups = static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup);
    auto runStage = [&](uint32_t stage, uint32_t r, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
        ubo.cfg[0] = r;
        ubo.cfg[1] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(AtmoUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, atmoUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };
    runStage(0u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(1u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(2u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(15u, radius, (2056u + kWorkgroup - 1u) / kWorkgroup, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(3u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(4u, radius, 1u, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(5u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(1u, r2, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(2u, r2, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
    if (basicV5) {
        ubo.cfg[2] = baseCfg | 4u;
        runStage(1u, r2, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(2u, r2, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        ubo.cfg[2] = baseCfg;
    }
    runStage(6u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(7u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(8u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
    runStage(9u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);

    dehazeCacheKey = cacheKey;
    dehazeCacheAw = aw;
    dehazeCacheAh = ah;
    dehazeCacheMinTrans = minTrans;
    spDehaze.flags[0] = flags0;
    spDehaze.flags[1] = aw;
    spDehaze.flags[2] = ah;
    spDehaze.flags[3] = 0u;
    spDehaze.airlight[3] = -minTrans;
    outFieldBuf = workBuffers[5];

    if (cachePtr) {
        ++cachePtr->builds;
        if (syncCache) {
            ScopedSsboReadMap map(workBuffers[5], (plane * 3u + 3u) * sizeof(float));
            const auto* ptr = static_cast<const float*>(map.ptr);
            cachePtr->processingVersion = version;
            cachePtr->targetGamut = static_cast<TargetGamut>(targetGamut);
            cachePtr->fingerprint = cacheKey;
            cachePtr->sourceWidth = sw;
            cachePtr->sourceHeight = sh;
            cachePtr->workingWidth = static_cast<int>(w);
            cachePtr->workingHeight = static_cast<int>(h);
            cachePtr->width = static_cast<int>(aw);
            cachePtr->height = static_cast<int>(ah);
            cachePtr->slope.assign(ptr, ptr + plane);
            cachePtr->intercept.assign(ptr + plane, ptr + plane * 2u);
            if (basicV5) cachePtr->variance.clear();
            else cachePtr->variance.assign(ptr + plane * 2u, ptr + plane * 3u);
            cachePtr->airlight = RGB(ptr[plane * 3u], ptr[plane * 3u + 1u], ptr[plane * 3u + 2u]);
            map.finish();
            ++readbacks;
        }
    }
}

void GlesPhotoContext::runClarityV5Gpu(int curIdx, uint32_t w, uint32_t h, int sw, int sh,
                                       uint32_t targetGamut, uint64_t cacheKey, ClarityField* cachePtr,
                                       bool isMaskSlot, SpatialGpuParams& spClarity, GLuint& outFieldBuf) {
    ensureAtmoProgram();
    const auto [aW, aH] = clarityV5SmallSize(static_cast<int>(w), static_cast<int>(h));
    const uint32_t aw = static_cast<uint32_t>(aW), ah = static_cast<uint32_t>(aH);
    const size_t plane = static_cast<size_t>(aw) * ah;
    const size_t outBytes = (((plane * 3u) + 1u) & ~size_t(1u)) * sizeof(float);
    uint64_t& slotKey = isMaskSlot ? maskClarityCacheKey : clarityCacheKey;
    uint32_t& slotAw = isMaskSlot ? maskClarityCacheAw : clarityCacheAw;
    uint32_t& slotAh = isMaskSlot ? maskClarityCacheAh : clarityCacheAh;
    uint32_t& slotGamut = isMaskSlot ? maskClarityCacheGamut : clarityCacheGamut;
    const size_t slotCap = isMaskSlot ? maskClarityFieldCap : workCapacities[6];
    auto uploadSlot = [&](const std::vector<float>& d) {
        const size_t bytes = d.size() * sizeof(float);
        if (isMaskSlot) allocateMaskClarityField(bytes); else allocateWork(6, bytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), d.data());
        checkGL(); outFieldBuf = isMaskSlot ? maskClarityFieldBuf : workBuffers[6];
        slotKey = cacheKey; slotAw = aw; slotAh = ah; slotGamut = targetGamut;
        if (!isMaskSlot) clarityCacheVersion = ProcessingVersion::BasicV5;
    };
    if (cacheKey != 0u && slotKey == cacheKey && slotAw == aw && slotAh == ah &&
        (isMaskSlot || clarityCacheVersion == ProcessingVersion::BasicV5) && slotGamut == targetGamut && slotCap >= outBytes) {
        spClarity.flags[0] = 3u | ((targetGamut & 3u) << 2u);
        spClarity.flags[1] = aw; spClarity.flags[2] = ah; spClarity.flags[3] = 0u;
        outFieldBuf = isMaskSlot ? maskClarityFieldBuf : workBuffers[6]; return;
    }
    if (cachePtr && cacheKey != 0u && cachePtr->fingerprint == cacheKey &&
        cachePtr->version == ProcessingVersion::BasicV5 && cachePtr->targetGamut == static_cast<TargetGamut>(targetGamut) &&
        cachePtr->width == aW && cachePtr->height == aH && !cachePtr->empty()) {
        std::vector<float> clarityData; packClarityFieldBuffer(*cachePtr, clarityData, spClarity);
        uploadSlot(clarityData); return;
    }
    allocateWork(3, plane * 2u * sizeof(float));
    if (workCapacities[4] < sizeof(float) * 4u) allocateWork(4, sizeof(float) * 4u);
    if (workCapacities[7] < sizeof(uint32_t) * 4u) allocateWork(7, sizeof(uint32_t) * 4u);
    AtmoUbo ubo{}; ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = aw; ubo.dims[3] = ah;
    ubo.cfg[1] = 0u; ubo.cfg[2] = 4u; ubo.extra[2] = targetGamut;
    glUseProgram(atmoProgram); glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(AtmoUbo), &ubo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, atmoUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[curIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, workBuffers[3]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, workBuffers[4]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, workBuffers[7]);
    glDispatchCompute(static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT); checkGL();
    std::vector<float> smallLE(plane * 2u);
    { ScopedSsboReadMap mapLE(workBuffers[3], plane * 2u * sizeof(float));
      std::memcpy(smallLE.data(), mapLE.ptr, plane * 2u * sizeof(float)); mapLE.finish(); ++readbacks; }
    ClarityField built;
    buildClarityV5FieldFromSmall(smallLE.data(), smallLE.data() + plane, aW, aH, static_cast<TargetGamut>(targetGamut), built);
    std::vector<float> clarityData; packClarityFieldBuffer(built, clarityData, spClarity);
    uploadSlot(clarityData);
    if (cachePtr) {
        const uint64_t nextBuilds = cachePtr->builds + 1u;
        *cachePtr = std::move(built); cachePtr->builds = nextBuilds; cachePtr->fingerprint = cacheKey;
        cachePtr->sourceWidth = sw; cachePtr->sourceHeight = sh;
        cachePtr->workingWidth = static_cast<int>(w); cachePtr->workingHeight = static_cast<int>(h);
    }
}

void GlesPhotoContext::runClarityGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                                            ProcessingVersion version, uint32_t targetGamut, uint64_t cacheKey,
                                            ClarityField* cachePtr, bool syncCache,
                                            SpatialGpuParams& spClarity, GLuint& outFieldBuf) {
    ensureAtmoProgram();
    const int sw = diagSrcW > 0 ? diagSrcW : static_cast<int>(w);
    const int sh = diagSrcH > 0 ? diagSrcH : static_cast<int>(h);
    if (usesBasicV5Controls(version)) {
        runClarityV5Gpu(curIdx, w, h, sw, sh, targetGamut, cacheKey, cachePtr, false, spClarity, outFieldBuf);
        return;
    }
    const double scale = std::min(1.0, 1024.0 / std::max(sw, sh));
    const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sw * scale))));
    const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sh * scale))));
    const size_t plane = static_cast<size_t>(aw) * ah;
    const size_t outBytes = plane * 2u * sizeof(float);
    if (cacheKey != 0u && clarityCacheKey == cacheKey && clarityCacheAw == aw && clarityCacheAh == ah &&
        clarityCacheVersion == version && workCapacities[6] >= outBytes) {
        spClarity.flags[0] = usesBasicV3Controls(version) ? 1u : 0u;
        spClarity.flags[1] = aw; spClarity.flags[2] = ah; spClarity.flags[3] = 0u;
        outFieldBuf = workBuffers[6]; return;
    }
    if (cachePtr && cacheKey != 0u && cachePtr->fingerprint == cacheKey && cachePtr->version == version &&
        cachePtr->width == static_cast<int>(aw) && cachePtr->height == static_cast<int>(ah) && !cachePtr->empty()) {
        std::vector<float> clarityData; packClarityFieldBuffer(*cachePtr, clarityData, spClarity);
        allocateWork(6, clarityData.size() * sizeof(float));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(clarityData.size() * sizeof(float)), clarityData.data());
        checkGL();
        clarityCacheKey = cacheKey; clarityCacheAw = aw; clarityCacheAh = ah;
        clarityCacheVersion = version; clarityCacheGamut = targetGamut;
        outFieldBuf = workBuffers[6]; return;
    }

    const bool basicV3 = usesBasicV3Controls(version);
    const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
    allocateWork(3, plane * 4u * sizeof(float));
    allocateWork(4, plane * 4u * sizeof(float));
    allocateWork(6, plane * 4u * sizeof(float));
    allocateWork(7, std::max<size_t>(plane * 4u, 2060u) * sizeof(uint32_t));

    AtmoUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = aw; ubo.dims[3] = ah;
    ubo.cfg[2] = basicV3 ? 1u : 0u;
    ubo.scalars[0] = basicV3 ? 0.02f : 0.001f;

    glUseProgram(atmoProgram);
    const GLuint planeGroups = static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup);
    auto runStage = [&](uint32_t stage, uint32_t r, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
        ubo.cfg[0] = r;
        ubo.cfg[1] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(AtmoUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, atmoUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
        glDispatchCompute(planeGroups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };
    runStage(0u, radius, buffers[curIdx], workBuffers[3], workBuffers[6], workBuffers[7]);
    runStage(10u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    if (!basicV3) {
        const uint32_t medRadius = std::max(1u, radius / 8u);
        runStage(11u, medRadius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        runStage(12u, medRadius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    }
    runStage(13u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    runStage(7u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    runStage(8u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    runStage(14u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
    glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[7]);
    glBindBuffer(GL_COPY_WRITE_BUFFER, workBuffers[6]);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(outBytes));
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();

    clarityCacheKey = cacheKey; clarityCacheAw = aw; clarityCacheAh = ah;
    clarityCacheVersion = version; clarityCacheGamut = targetGamut;
    spClarity.flags[0] = basicV3 ? 1u : 0u;
    spClarity.flags[1] = aw;
    spClarity.flags[2] = ah;
    spClarity.flags[3] = 0u;
    outFieldBuf = workBuffers[6];

    if (cachePtr) {
        ++cachePtr->builds;
        if (syncCache) {
            ScopedSsboReadMap map(workBuffers[6], outBytes);
            const auto* ptr = static_cast<const float*>(map.ptr);
            cachePtr->version = version;
            cachePtr->fingerprint = cacheKey;
            cachePtr->sourceWidth = sw;
            cachePtr->sourceHeight = sh;
            cachePtr->workingWidth = static_cast<int>(w);
            cachePtr->workingHeight = static_cast<int>(h);
            cachePtr->width = static_cast<int>(aw);
            cachePtr->height = static_cast<int>(ah);
            cachePtr->medium.assign(ptr, ptr + plane);
            cachePtr->residual.assign(ptr + plane, ptr + plane * 2u);
            map.finish();
            ++readbacks;
        }
    }
}

void GlesPhotoContext::ensureChromaBuffers() {
    if (!chromaBuffers[0]) glGenBuffers(8, chromaBuffers);
    if (!chromaCoarseBufs[0]) glGenBuffers(4, chromaCoarseBufs);
    checkGL();
}

void GlesPhotoContext::allocateChroma(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES chroma SSBO exceeds device limit");
    ensureChromaBuffers();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaBuffers[idx]);
    if (chromaCapacities[idx] != bytes) {
        chromaCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        chromaCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::allocateChromaCoarse(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES chroma coarse SSBO exceeds device limit");
    ensureChromaBuffers();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaCoarseBufs[idx]);
    if (chromaCoarseCapacities[idx] != bytes) {
        chromaCoarseCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        chromaCoarseCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::ensureChromaPrograms() {
    if (chromaPrograms[0]) return;
    if (maxSharedMem < 2048) {
        throw GpuCapabilityLimitError("GLES compute shared memory insufficient for chroma denoise");
    }
    GLuint compiled[kPhotoChromaStageCount]{};
    try {
        for (uint32_t stage = 0; stage < kPhotoChromaStageCount; ++stage) {
            compiled[stage] = makeProgram(kPhotoChromaStageNames[stage], photoChromaStageShader(stage),
                                          &programCacheStats);
        }
        if (!chromaUbo) {
            glGenBuffers(1, &chromaUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(ChromaUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        checkGL();
    } catch (...) {
        for (GLuint stageProgram : compiled) {
            if (stageProgram) glDeleteProgram(stageProgram);
        }
        throw;
    }
    std::copy(std::begin(compiled), std::end(compiled), std::begin(chromaPrograms));
}

void GlesPhotoContext::runChromaTilePass(uint32_t w, uint32_t h, uint32_t w4, uint32_t h4,
                                                int mode, ChromaUbo& ubo) {
    auto runChromaStage = [&](uint32_t stage, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
        glUseProgram(chromaPrograms[stage]);
        ubo.misc[0] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ChromaUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, chromaUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };
    const size_t maxResBytes = activeResidentLimit;
    constexpr uint32_t kHalo = 48u;
    uint32_t tileW = std::min<uint32_t>(w, 128u);
    uint32_t tileH = std::min<uint32_t>(h, 96u);
    while (true) {
        const size_t bwMax = std::min<size_t>(w, static_cast<size_t>(tileW) + 2u * kHalo);
        const size_t bhMax = std::min<size_t>(h, static_cast<size_t>(tileH) + 2u * kHalo);
        const size_t need = (bwMax * bhMax * 17u + 4u) * sizeof(float);
        if (need <= maxResBytes) break;
        if (tileW > 32u && tileW >= tileH) tileW /= 2u;
        else if (tileH > 32u) tileH /= 2u;
        else throw GpuCapabilityLimitError("GLES SSBO limit too small for chroma guided filter tile");
    }
    const size_t maxBandPx = std::min<size_t>(w, static_cast<size_t>(tileW) + 2u * kHalo) *
        std::min<size_t>(h, static_cast<size_t>(tileH) + 2u * kHalo);
    const size_t coarseMaxPx = (mode == 2) ? static_cast<size_t>(w4) * h4 : 0u;
    const size_t statsMaxPx = std::max(maxBandPx, coarseMaxPx);
    allocateChroma(5, std::max(statsMaxPx * 8u, size_t(1u)) * sizeof(float));
    allocateChroma(6, std::max(maxBandPx * 4u, size_t(1u)) * sizeof(float));
    allocateChroma(7, (statsMaxPx * 17u + 4u) * sizeof(float));

    for (uint32_t ty0 = 0u; ty0 < h; ty0 += tileH) {
        const uint32_t th = std::min(tileH, h - ty0);
        const uint32_t by0 = ty0 > kHalo ? (ty0 - kHalo) : 0u;
        const uint32_t by1 = std::min(h, ty0 + th + kHalo);
        const uint32_t bh = by1 - by0;
        for (uint32_t tx0 = 0u; tx0 < w; tx0 += tileW) {
            const uint32_t tw = std::min(tileW, w - tx0);
            const uint32_t bx0 = tx0 > kHalo ? (tx0 - kHalo) : 0u;
            const uint32_t bx1 = std::min(w, tx0 + tw + kHalo);
            const uint32_t bw = bx1 - bx0;
            const size_t bandPx = static_cast<size_t>(bw) * bh;
            const GLuint bandGroups = static_cast<GLuint>((bandPx + kWorkgroup - 1u) / kWorkgroup);
            const GLuint tileGroups = static_cast<GLuint>((static_cast<size_t>(tw) * th + kWorkgroup - 1u) / kWorkgroup);
            ubo.tile[0] = tx0; ubo.tile[1] = ty0; ubo.tile[2] = tw; ubo.tile[3] = th;
            ubo.band[0] = bx0; ubo.band[1] = by0; ubo.band[2] = bw; ubo.band[3] = bh;
            ubo.cfg[0] = 16.0f; ubo.cfg[1] = 8.0f;
            ubo.extra[2] = 0u;

            runChromaStage(3u, bandGroups, chromaBuffers[0], chromaBuffers[1], chromaBuffers[5], chromaBuffers[3]);
            runChromaStage(4u, bandGroups, chromaBuffers[0], chromaBuffers[1], chromaBuffers[5], chromaBuffers[6]);
            runChromaStage(5u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[3]);
            runChromaStage(6u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
            runChromaStage(7u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
            runChromaStage(8u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
            runChromaStage(9u, bandGroups, chromaBuffers[5], chromaBuffers[0], chromaBuffers[7], chromaBuffers[1]);
            runChromaStage(10u, tileGroups, chromaBuffers[5], chromaBuffers[7], chromaBuffers[2], chromaBuffers[3]);
        }
    }
}

void GlesPhotoContext::runChromaCoarsePass(uint32_t w, uint32_t h, uint32_t w4, uint32_t h4,
                                                  GLuint fullGroups, ChromaUbo& ubo) {
    auto runChromaStage = [&](uint32_t stage, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
        glUseProgram(chromaPrograms[stage]);
        ubo.misc[0] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ChromaUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, chromaUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };
    const uint32_t w16 = static_cast<uint32_t>(std::max<uint32_t>(4u, w / 16u));
    const uint32_t h16 = static_cast<uint32_t>(std::max<uint32_t>(4u, h / 16u));
    allocateChromaCoarse(0, static_cast<size_t>(w4) * h4 * 4u * sizeof(float));
    allocateChromaCoarse(1, static_cast<size_t>(w4) * h4 * 2u * sizeof(float));
    allocateChromaCoarse(2, static_cast<size_t>(w4) * h4 * 2u * sizeof(float));
    allocateChromaCoarse(3, static_cast<size_t>(w16) * h16 * 2u * sizeof(float));

    auto runCoarseScale = [&](uint32_t cw, uint32_t ch, bool hasPrior, uint32_t pw, uint32_t ph,
                              GLuint priorBuf, GLuint outCorrBuf) {
        const size_t cPx = static_cast<size_t>(cw) * ch;
        const GLuint cGroups = static_cast<GLuint>((cPx + kWorkgroup - 1u) / kWorkgroup);
        ubo.extra[0] = cw; ubo.extra[1] = ch; ubo.extra[2] = hasPrior ? 1u : 0u;
        ubo.tile[0] = pw; ubo.tile[1] = ph;
        runChromaStage(11u, cGroups, chromaBuffers[0], chromaBuffers[1], chromaCoarseBufs[0], chromaBuffers[3]);
        runChromaStage(12u, cGroups, chromaBuffers[2], priorBuf, chromaCoarseBufs[1], chromaBuffers[3]);
        ubo.band[0] = 0u; ubo.band[1] = 0u; ubo.band[2] = cw; ubo.band[3] = ch;
        ubo.extra[2] = 1u;
        ubo.cfg[0] = 4.0f; ubo.cfg[1] = 4.0f;
        runChromaStage(5u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[3]);
        runChromaStage(6u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[5]);
        runChromaStage(7u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[5]);
        runChromaStage(8u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], outCorrBuf);
    };
    runCoarseScale(w4, h4, false, 1u, 1u, chromaBuffers[2], chromaCoarseBufs[2]);
    runCoarseScale(w16, h16, true, w4, h4, chromaCoarseBufs[2], chromaCoarseBufs[3]);
    ubo.tile[0] = w4; ubo.tile[1] = h4;
    ubo.band[0] = w16; ubo.band[1] = h16;
    runChromaStage(13u, fullGroups, chromaBuffers[2], chromaCoarseBufs[2], chromaCoarseBufs[3], chromaBuffers[3]);
}

void GlesPhotoContext::runChromaDenoiseGpu(int srcIdx, int dstIdx, uint32_t w, uint32_t h, int mode,
                                                  uint32_t targetGamut, bool allowUnbounded) {
    ensureChromaPrograms();
    const size_t totalPx = static_cast<size_t>(w) * h;
    const size_t maxResBytes = activeResidentLimit;
    allocate(dstIdx, totalPx * sizeof(RGB));
    glBindBuffer(GL_COPY_READ_BUFFER, buffers[srcIdx]);
    glBindBuffer(GL_COPY_WRITE_BUFFER, buffers[dstIdx]);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(totalPx * sizeof(RGB)));
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();

    allocateChroma(0, (totalPx + 4u) * sizeof(float));
    allocateChroma(1, totalPx * 2u * sizeof(float));
    allocateChroma(2, totalPx * 2u * sizeof(float));
    allocateChroma(3, 1280u * sizeof(float));

    const uint32_t pCols = static_cast<uint32_t>(std::min(12, std::max(1, static_cast<int>(w) / 64)));
    const uint32_t pRows = static_cast<uint32_t>(std::min(12, std::max(1, static_cast<int>(h) / 64)));
    const uint32_t pCount = pCols * pRows;
    constexpr size_t kPatchFloats = 4096u * 9u;
    const size_t patchBudget = std::min<size_t>(maxResBytes, 1800000u);
    const uint32_t batchCap = static_cast<uint32_t>(std::max<size_t>(
        1u, std::min<size_t>(pCount, patchBudget / (kPatchFloats * sizeof(float)))));
    allocateChroma(4, static_cast<size_t>(batchCap) * kPatchFloats * sizeof(float));

    ChromaUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = pCols; ubo.dims[3] = pRows;
    ubo.extra[3] = (targetGamut & 0xFFu) | ((allowUnbounded || targetGamut != 0u) ? 0x100u : 0u);
    auto runChromaStage = [&](uint32_t stage, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
        glUseProgram(chromaPrograms[stage]);
        ubo.misc[0] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ChromaUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, chromaUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };

    const GLuint fullGroups = static_cast<GLuint>((totalPx + kWorkgroup - 1u) / kWorkgroup);
    runChromaStage(0u, fullGroups, buffers[srcIdx], chromaBuffers[0], chromaBuffers[1], chromaBuffers[2]);
    for (uint32_t bo = 0u; bo < pCount; bo += batchCap) {
        const uint32_t bc = std::min(batchCap, pCount - bo);
        ubo.misc[1] = bo;
        ubo.misc[2] = bc;
        runChromaStage(1u, bc, chromaBuffers[0], chromaBuffers[1], chromaBuffers[4], chromaBuffers[3]);
    }
    runChromaStage(2u, 1u, chromaBuffers[0], chromaBuffers[1], chromaBuffers[4], chromaBuffers[3]);

    const uint32_t w4 = static_cast<uint32_t>(std::max<uint32_t>(4u, w / 4u));
    const uint32_t h4 = static_cast<uint32_t>(std::max<uint32_t>(4u, h / 4u));
    runChromaTilePass(w, h, w4, h4, mode, ubo);
    if (mode == 2) {
        runChromaCoarsePass(w, h, w4, h4, fullGroups, ubo);
    }
    runChromaStage(14u, fullGroups, chromaBuffers[0], chromaBuffers[2], buffers[dstIdx], chromaBuffers[3]);
}

}
