#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {

using namespace gles_photo_detail;

void GlesPhotoContext::ensureSpotHealProgram() {
    if (spotHealProgram) return;
    spotHealProgram = makeProgram("photo_spot_heal", kPhotoSpotHealShader, &programCacheStats);
    if (!spotHealBuffers[0]) {
        glGenBuffers(2, spotHealBuffers);
        checkGL();
    }
}

void GlesPhotoContext::allocateSpotHealBuf(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES Spot Heal SSBO exceeds device limit");
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, spotHealBuffers[idx]);
    if (spotHealCapacities[idx] != bytes) {
        spotHealCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        spotHealCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::dispatchSpotHeal(uint32_t passKind, uint32_t itemIdx, uint32_t w, uint32_t h,
                                               uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                               int srcIdx, int dstIdx, size_t dispatchElems) {
    if (dispatchElems == 0) return;
    if (dispatchElems > dispatchLimit) throw GpuCapabilityLimitError("Spot Heal dispatch exceeds device limit");
    checkProcessingCancellation();
    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    glUseProgram(spotHealProgram);
    glUniform1ui(glGetUniformLocation(spotHealProgram, "shPassKind"), passKind);
    glUniform1ui(glGetUniformLocation(spotHealProgram, "shActiveItemIdx"), itemIdx);
    glUniform2ui(glGetUniformLocation(spotHealProgram, "shSize"), w, h);
    glUniform2ui(glGetUniformLocation(spotHealProgram, "shBboxMin"), x0, y0);
    glUniform2ui(glGetUniformLocation(spotHealProgram, "shBboxMax"), x1, y1);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, spotHealBuffers[0]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, spotHealBuffers[1]);
    glDispatchCompute(static_cast<GLuint>((dispatchElems + kWorkgroup - 1u) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runSpotHealBanded(ImageData& host, const GpuSourceSpan& input,
                                                const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWb,
                                                const RenderParams& params) {
    if (host.width <= 0 || host.height <= 0 || !params.spotHeal.active()) return;
    std::vector<ResolvedSpotHealItem> localResolved;
    const auto* resolvedPtr = prelook_bands::resolveSpotHealItems(
        input, toSrgb, exposureWb, params, localResolved);
    if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) return;
    ensureSpotHealProgram();
    struct BandGuard {
        GlesPhotoContext& impl;
        ~BandGuard() noexcept {
            impl.shrinkSsbo(impl.buffers[0], impl.capacities[0]);
            impl.shrinkSsbo(impl.buffers[2], impl.capacities[2]);
            impl.shrinkSsbo(impl.spotHealBuffers[0], impl.spotHealCapacities[0]);
            impl.shrinkSsbo(impl.spotHealBuffers[1], impl.spotHealCapacities[1]);
            impl.spotHealCacheKey = 0u;
            while (glGetError() != GL_NO_ERROR) {}
        }
    } guard{*this};
    prelook_bands::BandLimits limits{
        std::min(activeBandLimit, blockLimit), std::min(activeMaxBufferLimit, blockLimit), dispatchLimit, "GLES"};
    prelook_bands::runSpotHealBanded(host, *resolvedPtr, params, limits,
        [&](const prelook_bands::SpotHealBandJob& job) {
            const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
            upload(job.source, bandPixels * sizeof(RGB));
            const auto& packed = *job.packed;
            const size_t descBytes = packed.descWords.size() * sizeof(uint32_t);
            const size_t auxBytes = std::max<size_t>(sizeof(float), packed.auxPixels.size() * sizeof(float));
            allocateSpotHealBuf(0, descBytes);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes),
                            packed.descWords.data());
            allocateSpotHealBuf(1, auxBytes);
            if (!packed.auxPixels.empty()) {
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                                static_cast<GLsizeiptr>(packed.auxPixels.size() * sizeof(float)),
                                packed.auxPixels.data());
            } else {
                const float dummyZero = 0.0f;
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float), &dummyZero);
            }
            checkGL();
            spotHealCacheKey = 0u;
            dispatchSpotHeal(3u, 0u, job.width, job.bandRows,
                             job.item->bboxX0, job.item->bboxY0, job.item->bboxX1, job.item->bboxY1,
                             0, 2, bandPixels);
            readBufferRange(2, static_cast<size_t>(job.outRowOffset) * job.width,
                            job.out, static_cast<size_t>(job.outRows) * job.width);
        });
}

void GlesPhotoContext::ensureLocalMaskPrograms() {
    if (!lmMasksProgram) {
        lmMasksProgram = makeProgram("photo_local_masks", kPhotoLocalMasksShader, &programCacheStats);
    }
    if (!lmBlurProgram) {
        lmBlurProgram = makeProgram("photo_local_blur", kPhotoLocalBlurShader, &programCacheStats);
    }
    if (!lmUbo) {
        glGenBuffers(1, &lmUbo);
        glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(GlesLocalMaskUbo), nullptr, GL_DYNAMIC_DRAW);
    }
    if (!lmBuffers[0]) {
        glGenBuffers(5, lmBuffers);
    }
    if (!lmBuildDescBuf) {
        glGenBuffers(1, &lmBuildDescBuf);
    }
    checkGL();
}

bool GlesPhotoContext::ensureLmPrefixBuffer(size_t bytes) {
    if (bytes == 0u) return true;
    if (bytes > blockLimit) return false;
    ensureLocalMaskPrograms();
    if (lmCapacities[4] >= bytes) return true;
    GLuint grown = 0;
    glGenBuffers(1, &grown);
    glBindBuffer(GL_COPY_WRITE_BUFFER, grown);
    glBufferData(GL_COPY_WRITE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
    if (glGetError() != GL_NO_ERROR) {
        glDeleteBuffers(1, &grown);
        return false;
    }
    if (lmCapacities[4] > 0u && lmBuffers[4] != 0u) {
        glBindBuffer(GL_COPY_READ_BUFFER, lmBuffers[4]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0,
                            static_cast<GLsizeiptr>(lmCapacities[4]));
        checkGL();
    }
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    if (lmBuffers[4]) glDeleteBuffers(1, &lmBuffers[4]);
    lmBuffers[4] = grown;
    lmCapacities[4] = bytes;
    return true;
}

void GlesPhotoContext::allocateLmBuffer(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) {
        throw GpuCapabilityLimitError("GLES local mask SSBO exceeds device limit");
    }
    ensureLocalMaskPrograms();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[idx]);
    if (lmCapacities[idx] != bytes) {
        lmCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        lmCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::dispatchLocalMask(GLuint prog, GlesLocalMaskUbo ubo, GLuint srcBuf, GLuint dstBuf,
                                                GLuint descBuf, GLuint auxBuf, size_t totalCount,
                                                GLuint prefixBuf, size_t maxChunkElems, bool flushPerChunk,
                                                GLuint basicFieldBuf) {
    if (totalCount == 0u) return;
    glUseProgram(prog);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, srcBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, dstBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, descBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, auxBuf);
    if (prog == lmMasksProgram || prog == lmBlurProgram) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, prefixBuf ? prefixBuf : descBuf);
    }
    if (prog == lmMasksProgram) {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, basicFieldBuf ? basicFieldBuf : descBuf);
    }
    size_t kChunk = dispatchLimit * static_cast<size_t>(kWorkgroup);
    if (maxChunkElems > 0u && maxChunkElems < kChunk) kChunk = maxChunkElems;
    const bool multiChunk = (kChunk < totalCount) || flushPerChunk;
    for (size_t off = 0u; off < totalCount; off += kChunk) {
        checkProcessingCancellation();
        const size_t chunk = std::min(kChunk, totalCount - off);
        ubo.dispatch[3] = static_cast<uint32_t>(off);
        glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GlesLocalMaskUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, lmUbo);
        glDispatchCompute(static_cast<GLuint>((chunk + kWorkgroup - 1u) / kWorkgroup), 1u, 1u);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        if (multiChunk) glFlush();
    }
    checkGL();
}

void GlesPhotoContext::executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
                                             uint32_t w, uint32_t h, uint32_t totalPoints, int& curIdx,
                                             GLuint prefixBuf, GLuint basicFieldBuf,
                                             LocalMaskGpuPassMode postLookMode, GLuint weightBuf, bool bandedWeightSlot0) {
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const size_t workBytes = totalPixels * sizeof(RGB);
    const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints));
    const bool isPostLook = (postLookMode == LocalMaskGpuPassMode::PostLookDehaze ||
                             postLookMode == LocalMaskGpuPassMode::PostLookContrast);
    GlesLocalMaskUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = li;
    ubo.dispatch[2] = totalPoints;
    if (!isPostLook && meta.savedWeightSlot >= 0 && weightBuf != 0u) {
        GlesLocalMaskUbo wUbo = ubo;
        wUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SaveWeight);
        wUbo.dispatch[1] = static_cast<uint32_t>(bandedWeightSlot0 ? 0 : meta.savedWeightSlot) * static_cast<uint32_t>(totalPixels);
        dispatchLocalMask(lmMasksProgram, wUbo, buffers[curIdx], weightBuf, lmBuffers[0], buffers[curIdx],
                          totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
    }
    if (!isPostLook && !meta.hasStage6Work) return;
    if (!meta.hasSpatialOps) {
        const int dstIdx = nextPingPongSlot(curIdx);
        allocate(dstIdx, workBytes);
        ubo.dims[3] = static_cast<uint32_t>(postLookMode);
        const GLuint boundAux = (isPostLook && meta.savedWeightSlot >= 0 && weightBuf != 0u) ? weightBuf : buffers[curIdx];
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], boundAux,
                          totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
        curIdx = dstIdx;
        return;
    }
    ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::PrepSrgb);
    dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], lmBuffers[1], lmBuffers[0], buffers[curIdx],
                      totalPixels, 0u, 0u, false, basicFieldBuf);
    GLuint curW = lmBuffers[1];
    GLuint altW = lmBuffers[2];
    if (meta.hasDehaze) {
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
        ubo.dispatch[0] = static_cast<uint32_t>(LocalMaskGpuBlurKind::DehazeMin);
        ubo.dispatch[1] = meta.dehazeRadius;
        ubo.blurCfg[0] = 1.0f;
        dispatchLocalMask(lmBlurProgram, ubo, curW, lmBuffers[3], lmBuffers[0], curW, totalPixels);
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
        dispatchLocalMask(lmBlurProgram, ubo, curW, altW, lmBuffers[0], lmBuffers[3], totalPixels);
        std::swap(curW, altW);
    }
    if (meta.hasDenoise) {
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::Denoise5x5);
        dispatchLocalMask(lmMasksProgram, ubo, curW, altW, lmBuffers[0], curW, totalPixels);
        std::swap(curW, altW);
    }
    auto runGauss = [&](LocalMaskGpuBlurKind kind, uint32_t rad, float sigma) {
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
        ubo.dispatch[0] = static_cast<uint32_t>(kind);
        ubo.dispatch[1] = rad;
        ubo.blurCfg[0] = sigma;
        dispatchLocalMask(lmBlurProgram, ubo, curW, lmBuffers[3], lmBuffers[0], curW, totalPixels);
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
        dispatchLocalMask(lmBlurProgram, ubo, curW, altW, lmBuffers[0], lmBuffers[3], totalPixels);
        std::swap(curW, altW);
    };
    if (meta.hasClarity) runGauss(LocalMaskGpuBlurKind::ClarityGaussian, meta.clarityRadius, meta.claritySigma);
    if (meta.hasTexture) runGauss(LocalMaskGpuBlurKind::TextureGaussian, meta.textureRadius, meta.textureSigma);
    if (meta.hasSharpening) runGauss(LocalMaskGpuBlurKind::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma);

    const int dstIdx = nextPingPongSlot(curIdx);
    allocate(dstIdx, workBytes);
    ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SpatialBlend);
    dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], curW,
                      totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
    curIdx = dstIdx;
}

void GlesPhotoContext::runLocalMasksResident(int& curIdx, uint32_t w, uint32_t h, const RenderParams& params,
                                             const LocalMaskBasicV5GpuContext* basicV5Ctx, GLuint basicFieldBuf,
                                             const LocalMaskDehazeV5GpuContext* dehazeV5Ctx,
                                             GLuint* savedWeightBufOut, GLuint savedWeightBufIn) {
    ensureLocalMaskPrograms();
    float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, lmRoiRect);
    const size_t poolBudget = std::min({kDefaultGpuBrushPrefixPoolBytes, blockLimit,
                                        std::max<size_t>(16u * 1024u * 1024u, activeResidentLimit / 2u)});
    lmBrushPool.setBudgetBytes(poolBudget);
    GpuBrushPrefixFramePlan brushPlan = lmBrushPool.planFrame(
        params.localMasks, static_cast<int>(w), static_cast<int>(h), lmRoiRect, true);
    const GpuBrushPrefixFramePlan* brushPlanPtr = &brushPlan;
    GLuint prefixBuf = 0u;
    const size_t needPrefixBytes = static_cast<size_t>(brushPlan.requiredPoolFloats) * sizeof(float);
    if (needPrefixBytes > 0u) {
        if (!ensureLmPrefixBuffer(needPrefixBytes)) {
            lmBrushPool.clear();
            shrinkSsbo(lmBuffers[4], lmCapacities[4]);
            brushPlanPtr = nullptr;
        } else {
            prefixBuf = lmBuffers[4];
        }
    }
    if (brushPlanPtr && !brushPlan.buildDispatches.empty()) {
        const size_t buildBytes = brushPlan.buildDescWords.size() * sizeof(uint32_t);
        if (buildBytes > blockLimit) {
            throw GpuCapabilityLimitError("GLES brush prefix build descriptor exceeds device limit");
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuildDescBuf);
        if (lmBuildDescCap < buildBytes) {
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(buildBytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            lmBuildDescCap = buildBytes;
        }
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(buildBytes),
                        brushPlan.buildDescWords.data());
        checkGL();
        glUseProgram(lmBlurProgram);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[curIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[curIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, lmBuildDescBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[curIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, prefixBuf);
        for (const auto& d : brushPlan.buildDispatches) {
            checkProcessingCancellation();
            GlesLocalMaskUbo bp{};
            bp.dims[0] = w; bp.dims[1] = h;
            bp.dims[2] = d.jobIndex;
            bp.dims[3] = 7u;
            bp.dispatch[2] = d.pixelOffset + d.pixelCount;
            bp.dispatch[3] = d.pixelOffset;
            glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GlesLocalMaskUbo), &bp);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, lmUbo);
            glDispatchCompute(static_cast<GLuint>((d.pixelCount + kWorkgroup - 1u) / kWorkgroup), 1u, 1u);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            glFlush();
        }
        checkGL();
    }
    LocalMaskGpuPackResult pack;
    if (!packLocalMasksGpuDescriptor(
            params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(w), static_cast<int>(h), lmRoiRect, pack,
            usesSceneGamutCompression(params.processingVersion), brushPlanPtr,
            usesBasicV5Controls(params.processingVersion), basicV5Ctx, dehazeV5Ctx)) {
        throw GpuCapabilityLimitError("Local masks descriptor packing failed for GLES");
    }
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const size_t workBytes = totalPixels * sizeof(RGB);
    if (workBytes > activeResidentLimit) {
        throw GpuCapabilityLimitError("Local masks workspace exceeds GLES resident budget");
    }
    const size_t descBytes = pack.words.size() * sizeof(uint32_t);
    const bool needAnchorSample = pack.anyAutoMask && (params.precomputedLocalMaskAnchors == nullptr);
    const bool reuseDesc = !needAnchorSample && !lmDescNeedsSample &&
        lmDescHash == pack.descriptorHash && lmCapacities[0] >= descBytes;
    allocateLmBuffer(0, descBytes);
    if (!reuseDesc) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), pack.words.data());
        checkGL();
        lmDescHash = pack.descriptorHash;
        lmDescNeedsSample = needAnchorSample;
    }
    if (needAnchorSample && pack.totalPoints > 0u) {
        allocateLmBuffer(3, sizeof(float) * 4u);
        GlesLocalMaskUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SampleAnchors);
        ubo.dispatch[2] = pack.totalPoints;
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], lmBuffers[3], lmBuffers[0], buffers[curIdx], pack.totalPoints);
    }
    if (pack.anySpatialOps) {
        allocateLmBuffer(1, workBytes);
        allocateLmBuffer(2, workBytes);
        allocateLmBuffer(3, workBytes);
    }
    GLuint weightBuf = savedWeightBufIn;
    if (dehazeV5Ctx == nullptr && pack.savedWeightLayerCount > 0u && savedWeightBufOut != nullptr) {
        const size_t wBytes = static_cast<size_t>(pack.savedWeightLayerCount) * totalPixels * sizeof(float);
        if (wBytes > activeResidentLimit) {
            throw GpuCapabilityLimitError("Local masks saved weights exceed GLES resident budget");
        }
        glGenBuffers(1, savedWeightBufOut);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, *savedWeightBufOut);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(wBytes), nullptr, GL_DYNAMIC_DRAW);
        checkGL();
        weightBuf = *savedWeightBufOut;
    }
    const LocalMaskGpuPassMode postMode = dehazeV5Ctx
        ? (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)
        : LocalMaskGpuPassMode::NonSpatial;
    for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
        executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curIdx, prefixBuf, basicFieldBuf, postMode, weightBuf, false);
    }
}

void GlesPhotoContext::runLocalMasksBanded(ImageData& host, const RenderParams& params,
                                          const LocalMaskBasicV5GpuContext* basicV5Ctx, GLuint basicFieldBuf,
                                          const LocalMaskDehazeV5GpuContext* dehazeV5Ctx,
                                          LocalMaskSavedWeights* savedWeightsOut,
                                          const LocalMaskSavedWeights* savedWeightsIn) {
    ensureLocalMaskPrograms();
    GLuint bandWeightBuf = 0u;
    size_t bandWeightCap = 0u;
    struct BandGuard {
        GlesPhotoContext& impl;
        GLuint& wBuf;
        ~BandGuard() noexcept {
            if (wBuf != 0u) { glDeleteBuffers(1, &wBuf); wBuf = 0u; }
            impl.shrinkSsbo(impl.buffers[0], impl.capacities[0]);
            impl.shrinkSsbo(impl.buffers[2], impl.capacities[2]);
            for (int idx = 0; idx < 4; ++idx) impl.shrinkSsbo(impl.lmBuffers[idx], impl.lmCapacities[idx]);
            impl.lmDescHash = 0u;
            impl.lmDescNeedsSample = false;
            while (glGetError() != GL_NO_ERROR) {}
        }
    } guard{*this, bandWeightBuf};
    const LocalMaskGpuPassMode postMode = dehazeV5Ctx
        ? (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)
        : LocalMaskGpuPassMode::NonSpatial;
    std::vector<float> weightStage;
    prelook_bands::BandLimits limits{
        std::min(activeBandLimit, blockLimit), std::min(activeMaxBufferLimit, blockLimit), dispatchLimit, "GLES"};
    prelook_bands::runLocalMasksBanded(host, params, limits, [&](const prelook_bands::LocalMaskBandJob& job) {
        const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
        const size_t bandBytes = bandPixels * sizeof(RGB);
        upload(job.source, bandBytes);
        allocate(2, bandBytes);
        if (job.spatial) {
            allocateLmBuffer(1, bandBytes); allocateLmBuffer(2, bandBytes); allocateLmBuffer(3, bandBytes);
        } else {
            for (int idx = 1; idx < 4; ++idx) shrinkSsbo(lmBuffers[idx], lmCapacities[idx]);
        }
        GLuint wBuf = 0u;
        if (job.savedWeightOut != nullptr || job.savedWeightIn != nullptr) {
            const size_t wBytes = bandPixels * sizeof(float);
            if (bandWeightBuf == 0u) glGenBuffers(1, &bandWeightBuf);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, bandWeightBuf);
            if (bandWeightCap < wBytes) {
                glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(wBytes), nullptr, GL_DYNAMIC_DRAW);
                checkGL();
                bandWeightCap = wBytes;
            }
            if (job.savedWeightIn != nullptr) {
                weightStage.resize(bandPixels);
                for (size_t i = 0; i < bandPixels; ++i) weightStage[i] = static_cast<float>(job.savedWeightIn[i]) * (1.0f / 65535.0f);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(wBytes), weightStage.data());
                checkGL();
            }
            wBuf = bandWeightBuf;
        }
        const size_t descBytes = job.pack->words.size() * sizeof(uint32_t);
        allocateLmBuffer(0, descBytes);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), job.pack->words.data());
        checkGL();
        lmDescHash = 0u; lmDescNeedsSample = false;
        int curIdx = 0;
        for (uint32_t gi = job.layerBegin; gi < job.layerEnd; ++gi) {
            executeLocalMaskLayer(gi, job.pack->layers[gi], job.width, job.bandRows,
                                  job.pack->totalPoints, curIdx, 0u, basicFieldBuf, postMode, wBuf, true);
        }
        if (job.savedWeightOut != nullptr && wBuf != 0u) {
            const size_t outCount = static_cast<size_t>(job.outRows) * job.width;
            const size_t offBytes = static_cast<size_t>(job.outRowOffset) * job.width * sizeof(float);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, wBuf);
            const auto* mapped = static_cast<const float*>(glMapBufferRange(
                GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(offBytes),
                static_cast<GLsizeiptr>(outCount * sizeof(float)), GL_MAP_READ_BIT));
            if (mapped) {
                for (size_t i = 0; i < outCount; ++i)
                    job.savedWeightOut[i] = static_cast<uint16_t>(std::lround(std::clamp(mapped[i], 0.0f, 1.0f) * 65535.0f));
                glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
            }
            checkGL();
        }
        if (job.modifiesImage && job.out != nullptr) {
            readBufferRange(curIdx, static_cast<size_t>(job.outRowOffset) * job.width,
                            job.out, static_cast<size_t>(job.outRows) * job.width);
        }
    }, basicV5Ctx, dehazeV5Ctx, savedWeightsOut, savedWeightsIn);
}

}
