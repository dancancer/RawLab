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
                                             LocalMaskGpuPassMode postLookMode, GLuint weightBuf,
                                             bool bandedWeightSlot0, bool preSavedWeights) {
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const size_t workBytes = totalPixels * sizeof(RGB);
    const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints));
    const bool isPostLook = (postLookMode == LocalMaskGpuPassMode::PostLookDehaze ||
                             postLookMode == LocalMaskGpuPassMode::PostLookContrast ||
                             postLookMode == LocalMaskGpuPassMode::PostLookClarity ||
                             postLookMode == LocalMaskGpuPassMode::PostLookTexture);
    GlesLocalMaskUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = li;
    ubo.dispatch[2] = totalPoints;
    if (!isPostLook && !preSavedWeights && meta.savedWeightSlot >= 0 && weightBuf != 0u) {
        GlesLocalMaskUbo wUbo = ubo;
        wUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SaveWeight);
        wUbo.dispatch[1] = static_cast<uint32_t>(bandedWeightSlot0 ? 0 : meta.savedWeightSlot) * static_cast<uint32_t>(totalPixels);
        dispatchLocalMask(lmMasksProgram, wUbo, buffers[curIdx], weightBuf, lmBuffers[0], buffers[curIdx],
                          totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
    }
    if (!isPostLook && !meta.hasStage6Work) return;
    const GLuint blendPrefixBuf = ((isPostLook || preSavedWeights) && meta.savedWeightSlot >= 0 && weightBuf != 0u)
        ? weightBuf : prefixBuf;
    if (!meta.hasSpatialOps) {
        const int dstIdx = nextPingPongSlot(curIdx);
        allocate(dstIdx, workBytes);
        ubo.dims[3] = static_cast<uint32_t>(postLookMode);
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], buffers[curIdx],
                          totalPixels, blendPrefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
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
                      totalPixels, blendPrefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
    curIdx = dstIdx;
}

struct ScopedGlTempBuf {
    GLuint id = 0u;
    ~ScopedGlTempBuf() noexcept { if (id != 0u) { glDeleteBuffers(1, &id); id = 0u; } }
};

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
            usesBasicV5Controls(params.processingVersion), basicV5Ctx, dehazeV5Ctx,
            params.displayInput)) {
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
    ScopedGlTempBuf tempWeightBuf;
    if (dehazeV5Ctx == nullptr && pack.savedWeightLayerCount > 0u) {
        const size_t wBytes = static_cast<size_t>(pack.savedWeightLayerCount) * totalPixels * sizeof(float);
        if (wBytes > activeResidentLimit) {
            throw GpuCapabilityLimitError("Local masks saved weights exceed GLES resident budget");
        }
        GLuint* dstW = savedWeightBufOut ? savedWeightBufOut : &tempWeightBuf.id;
        glGenBuffers(1, dstW);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, *dstW);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(wBytes), nullptr, GL_DYNAMIC_DRAW);
        checkGL();
        weightBuf = *dstW;
    }
    const LocalMaskGpuPassMode postMode = dehazeV5Ctx
        ? (dehazeV5Ctx->isPostLookTexture() ? LocalMaskGpuPassMode::PostLookTexture
            : (dehazeV5Ctx->isPostLookClarity() ? LocalMaskGpuPassMode::PostLookClarity
                : (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)))
        : LocalMaskGpuPassMode::NonSpatial;
    if (dehazeV5Ctx == nullptr && pack.hasDisplayV5ExpWb) {
        if (weightBuf != 0u) {
            for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
                const auto& meta = pack.layers[li];
                if (meta.savedWeightSlot < 0) continue;
                const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(meta.directBrushPoints));
                GlesLocalMaskUbo wUbo{};
                wUbo.dims[0] = w; wUbo.dims[1] = h; wUbo.dims[2] = li;
                wUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SaveWeight);
                wUbo.dispatch[1] = static_cast<uint32_t>(meta.savedWeightSlot) * static_cast<uint32_t>(totalPixels);
                wUbo.dispatch[2] = pack.totalPoints;
                dispatchLocalMask(lmMasksProgram, wUbo, buffers[curIdx], weightBuf, lmBuffers[0], buffers[curIdx],
                                  totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, basicFieldBuf);
            }
        }
        const int dstIdx = nextPingPongSlot(curIdx);
        allocate(dstIdx, workBytes);
        const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(pack.displayV5ExpWbDirectBrushPoints));
        GlesLocalMaskUbo eUbo{};
        eUbo.dims[0] = w; eUbo.dims[1] = h; eUbo.dims[2] = 0u;
        eUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::DisplayV5ExpWb);
        eUbo.dispatch[2] = pack.totalPoints;
        dispatchLocalMask(lmBlurProgram, eUbo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], buffers[curIdx],
                          totalPixels, prefixBuf, brushChunk, brushChunk < totalPixels, 0u);
        curIdx = dstIdx;
    }
    const bool preSavedStage6 = (dehazeV5Ctx == nullptr && pack.hasDisplayV5ExpWb);
    for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
        executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curIdx, prefixBuf, basicFieldBuf,
                              postMode, weightBuf, false, preSavedStage6);
    }
}

void GlesPhotoContext::runClarityV5Resident(int& curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                                            const RenderParams& params, uint32_t targetGamut, uint64_t clarityKey,
                                            bool maskClarityV5Active, bool /*syncCache*/, GLuint weightBuf) {
    const int sw = diagSrcW > 0 ? diagSrcW : static_cast<int>(w);
    const int sh = diagSrcH > 0 ? diagSrcH : static_cast<int>(h);
    SpatialGpuParams spClarity{};
    spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
    fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
    GLuint fieldBuf = 0u;
    if (params.precomputedClarity && !params.precomputedClarity->empty()) {
        std::vector<float> clarityData;
        packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
        uploadField(&clarityData);
        fieldBuf = buffers[3];
    } else {
        runClarityV5Gpu(curIdx, w, h, sw, sh, targetGamut, clarityKey, params.clarityCache, false, spClarity, fieldBuf);
    }
    if (params.atmosphere.clarity != 0.0f) {
        fillSpatialClarityV5Params(params.atmosphere.clarity, static_cast<TargetGamut>(targetGamut), spClarity);
        const int dst = nextPingPongSlot(curIdx);
        runSpatialResidentWithBuffer(curIdx, dst, w, h, spClarity, fieldBuf);
        curIdx = dst;
    }
    if (maskClarityV5Active) {
        GLuint mFieldBuf = fieldBuf;
        SpatialGpuParams mSp = spClarity;
        if (params.atmosphere.clarity != 0.0f) {
            if (params.precomputedMaskClarity && !params.precomputedMaskClarity->empty()) {
                std::vector<float> mData;
                packClarityFieldBuffer(*params.precomputedMaskClarity, mData, mSp);
                uploadField(&mData);
                mFieldBuf = buffers[3];
            } else {
                uint64_t mKey = clarityKey != 0u ? fnvHashVal(clarityKey, params.atmosphere.clarity) : 0u;
                if (mKey != 0u && !mixPrecomputedClarityKey(mKey, params.precomputedClarity.get())) mKey = 0u;
                runClarityV5Gpu(curIdx, w, h, sw, sh, targetGamut, mKey, params.maskClarityCache, true, mSp, mFieldBuf);
            }
        }
        const LocalMaskDehazeV5GpuContext clCtx = LocalMaskDehazeV5GpuContext::makeClarity(
            mSp.flags[1], mSp.flags[2], static_cast<TargetGamut>(targetGamut), weightBuf != 0u, false);
        runLocalMasksResident(curIdx, w, h, params, nullptr, mFieldBuf, &clCtx, nullptr, weightBuf);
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
        ? (dehazeV5Ctx->isPostLookTexture() ? LocalMaskGpuPassMode::PostLookTexture
            : (dehazeV5Ctx->isPostLookClarity() ? LocalMaskGpuPassMode::PostLookClarity
                : (dehazeV5Ctx->isPostLookContrast() ? LocalMaskGpuPassMode::PostLookContrast : LocalMaskGpuPassMode::PostLookDehaze)))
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
        if (job.displayV5ExpWbPass) {
            const int dstIdx = nextPingPongSlot(curIdx);
            allocate(dstIdx, bandBytes);
            const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(job.pack->displayV5ExpWbDirectBrushPoints));
            GlesLocalMaskUbo eUbo{};
            eUbo.dims[0] = job.width; eUbo.dims[1] = job.bandRows; eUbo.dims[2] = 0u;
            eUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::DisplayV5ExpWb);
            eUbo.dispatch[2] = job.pack->totalPoints;
            dispatchLocalMask(lmBlurProgram, eUbo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], buffers[curIdx],
                              bandPixels, 0u, brushChunk, brushChunk < bandPixels, 0u);
            curIdx = dstIdx;
        } else if (job.saveWeightOnly) {
            if (wBuf != 0u && job.layerBegin < job.layerEnd) {
                const size_t brushChunk = static_cast<size_t>(gpuLocalMaskMaxPixelsPerDispatch(job.pack->layers[job.layerBegin].directBrushPoints));
                GlesLocalMaskUbo wUbo{};
                wUbo.dims[0] = job.width; wUbo.dims[1] = job.bandRows; wUbo.dims[2] = job.layerBegin;
                wUbo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SaveWeight);
                wUbo.dispatch[2] = job.pack->totalPoints;
                dispatchLocalMask(lmMasksProgram, wUbo, buffers[curIdx], wBuf, lmBuffers[0], buffers[curIdx],
                                  bandPixels, 0u, brushChunk, brushChunk < bandPixels, basicFieldBuf);
            }
        } else {
            const bool preSavedStage6 = (dehazeV5Ctx == nullptr && job.savedWeightIn != nullptr);
            for (uint32_t gi = job.layerBegin; gi < job.layerEnd; ++gi) {
                executeLocalMaskLayer(gi, job.pack->layers[gi], job.width, job.bandRows,
                                      job.pack->totalPoints, curIdx, 0u, basicFieldBuf, postMode, wBuf, true, preSavedStage6);
            }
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

void GlesPhotoContext::buildTextureV5FieldGpu(
    GLuint srcBuf, uint32_t srcW, uint32_t srcH,
    const TextureV5GridParams& grid, int32_t originX, int32_t originY,
    uint32_t targetGamut, bool allowCache, uint64_t cacheKey,
    uint32_t& outGw, uint32_t& outGh, int32_t& outGx0, int32_t& outGy0,
    TextureV5Field* cachePtr
) {
    ensureAtmoProgram();
    const int s = std::max(1, grid.s), q = std::max(1, grid.q);
    auto floorDiv = [](int a, int b) noexcept -> int { const int d = a / b, r = a % b; return (r != 0 && ((r < 0) != (b < 0))) ? (d - 1) : d; };
    outGx0 = floorDiv(originX, s); outGy0 = floorDiv(originY, s);
    outGw = static_cast<uint32_t>(std::max(1, floorDiv(originX + static_cast<int>(srcW) - 1, s) + 1 - outGx0));
    outGh = static_cast<uint32_t>(std::max(1, floorDiv(originY + static_cast<int>(srcH) - 1, s) + 1 - outGy0));
    const size_t plane = static_cast<size_t>(outGw) * static_cast<size_t>(outGh);
    const size_t vec4Bytes = plane * 4u * sizeof(float);
    const size_t fieldBytes = (((plane * 5u) + 1u) & ~size_t(1u)) * sizeof(float);
    if (allowCache && cacheKey != 0u && texV5CacheKey == cacheKey && texV5FieldBuf != 0u &&
        texV5FieldCap >= fieldBytes && texV5GridW == outGw && texV5GridH == outGh &&
        texV5Gx0 == outGx0 && texV5Gy0 == outGy0) return;
    if (fieldBytes > blockLimit || plane > dispatchLimit) {
        throw GpuCapabilityLimitError("GLES BasicV5 texture field exceeds device limit");
    }
    allocateWork(3, vec4Bytes);
    allocateWork(4, vec4Bytes);
    allocate(5, std::max<size_t>(plane * sizeof(float), 16u));
    allocateWork(7, plane * sizeof(uint32_t));
    if (!texV5FieldBuf) glGenBuffers(1, &texV5FieldBuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, texV5FieldBuf);
    if (texV5FieldCap < fieldBytes) {
        texV5FieldCap = 0u;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(fieldBytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        texV5FieldCap = fieldBytes;
    }
    AtmoUbo ubo{};
    ubo.dims[0] = srcW; ubo.dims[1] = srcH; ubo.dims[2] = outGw; ubo.dims[3] = outGh;
    ubo.cfg[0] = static_cast<uint32_t>(q);
    ubo.cfg[2] = (static_cast<uint32_t>(s) & 0xFFu) | ((targetGamut & 3u) << 8u);
    ubo.cfg[3] = static_cast<uint32_t>(originY);
    ubo.extra[0] = static_cast<uint32_t>(originX);
    ubo.extra[1] = static_cast<uint32_t>(outGx0);
    ubo.extra[2] = static_cast<uint32_t>(outGy0);
    glUseProgram(atmoProgram);
    const GLuint groups = static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup);
    auto runStage = [&](uint32_t stage, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
        checkProcessingCancellation();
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
    runStage(16u, srcBuf, workBuffers[3], buffers[5], workBuffers[7]);
    runStage(17u, workBuffers[3], workBuffers[4], buffers[5], workBuffers[7]);
    runStage(18u, workBuffers[4], workBuffers[3], buffers[5], workBuffers[7]);
    runStage(19u, workBuffers[3], workBuffers[4], buffers[5], workBuffers[7]);
    runStage(20u, workBuffers[4], texV5FieldBuf, buffers[5], workBuffers[7]);
    ++texV5FieldBuilds;
    if (cachePtr) ++cachePtr->builds;
    if (allowCache && cacheKey != 0u) {
        texV5CacheKey = cacheKey; texV5GridW = outGw; texV5GridH = outGh; texV5Gx0 = outGx0; texV5Gy0 = outGy0;
    } else {
        texV5CacheKey = 0u;
    }
}

void GlesPhotoContext::runTextureV5Resident(
    int& curIdx, uint32_t w, uint32_t h, const RenderParams& params,
    uint32_t targetGamut, uint64_t cacheKey, bool maskTexActive, GLuint preLookWeightBuf
) {
    const auto grid = resolveTextureV5GridParamsForImage(
        static_cast<int>(w), static_cast<int>(h),
        params.atmosphereSourceWidth, params.atmosphereSourceHeight, params.roiMap);
    if (!grid.active) return;
    const auto [roiOx, roiOy] = resolveTextureV5OriginPx(static_cast<int>(w), static_cast<int>(h), params.roiMap);
    const uint64_t fullKey = (cacheKey != 0u)
        ? fnvHashVal(fnvHashVal(fnvHashVal(fnvHashVal(fnvHashVal(cacheKey, grid.s), grid.q), roiOx), roiOy), targetGamut) : 0u;
    const bool allowCache = (params.intent == RenderIntent::Preview) && (fullKey != 0u);
    if (params.atmosphere.texture != 0.0f) {
        uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
        buildTextureV5FieldGpu(buffers[curIdx], w, h, grid, roiOx, roiOy, targetGamut, allowCache, fullKey, gw, gh, gx0, gy0, params.textureV5Cache);
        SpatialGpuParams sp{};
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureV5Apply);
        sp.strength = textureV5Gain(params.atmosphere.texture);
        sp.flags[0] = (targetGamut & 3u) | ((static_cast<uint32_t>(grid.s) & 0xFFu) << 4u);
        sp.flags[1] = gw; sp.flags[2] = gh; sp.flags[3] = 0u;
        sp.airlight[0] = static_cast<float>(roiOx); sp.airlight[1] = static_cast<float>(roiOy);
        sp.airlight[2] = static_cast<float>(gx0); sp.airlight[3] = static_cast<float>(gy0);
        const int dst = nextPingPongSlot(curIdx);
        runSpatialResidentWithBuffer(curIdx, dst, w, h, sp, texV5FieldBuf);
        curIdx = dst;
    }
    if (maskTexActive) {
        uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
        const bool allowMaskCache = allowCache && (params.atmosphere.texture == 0.0f);
        buildTextureV5FieldGpu(buffers[curIdx], w, h, grid, roiOx, roiOy, targetGamut, allowMaskCache, fullKey, gw, gh, gx0, gy0, params.textureV5Cache);
        const LocalMaskDehazeV5GpuContext texCtx = LocalMaskDehazeV5GpuContext::makeTexture(
            gw, gh, grid.s, gx0, gy0, roiOx, roiOy, static_cast<TargetGamut>(targetGamut),
            preLookWeightBuf != 0u, false);
        runLocalMasksResident(curIdx, w, h, params, nullptr, texV5FieldBuf, &texCtx, nullptr, preLookWeightBuf);
    }
}

void GlesPhotoContext::spatialTextureV5Bands(
    const ImageData& input, ImageData& output, const RenderParams& params,
    uint32_t targetGamut, bool maskTexActive, const LocalMaskSavedWeights* savedWeightsIn
) {
    const uint32_t w = static_cast<uint32_t>(input.width), h = static_cast<uint32_t>(input.height);
    const auto grid = resolveTextureV5GridParamsForImage(
        static_cast<int>(w), static_cast<int>(h),
        params.atmosphereSourceWidth, params.atmosphereSourceHeight, params.roiMap);
    if (!grid.active) { output = input; return; }
    const uint32_t halo = static_cast<uint32_t>(grid.haloPx() + grid.s);
    const auto [roiOx, roiOy] = resolveTextureV5OriginPx(static_cast<int>(w), static_cast<int>(h), params.roiMap);
    const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
    if (maskTexActive) ensureLocalMaskPrograms();
    GLuint bandWeightBuf = 0u; size_t bandWeightCap = 0u;
    struct TexBandGuard {
        GLuint& wb;
        ~TexBandGuard() noexcept { if (wb != 0u) { glDeleteBuffers(1, &wb); wb = 0u; } }
    } guard{bandWeightBuf};
    std::vector<float> weightStage;
    float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, fullRoi);
    const float invH = 1.0f / static_cast<float>(std::max(1u, h));
    for (uint32_t row = 0u; row < h;) {
        const auto band = plan.at(row, halo);
        const uint32_t bandRows = band.last - band.first + 1u;
        const size_t bandPixels = static_cast<size_t>(w) * bandRows;
        const size_t bandBytes = bandPixels * sizeof(RGB);
        const int32_t bandOy = roiOy + static_cast<int32_t>(band.first);
        upload(input.pixels.data() + size_t(band.first) * w, bandBytes);
        allocate(2, bandBytes);
        int curIdx = 0;
        if (params.atmosphere.texture != 0.0f) {
            uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
            buildTextureV5FieldGpu(buffers[curIdx], w, bandRows, grid, roiOx, bandOy, targetGamut, false, 0u, gw, gh, gx0, gy0);
            SpatialGpuParams sp{};
            sp.width = w; sp.height = h; sp.rowOffset = band.first; sp.rows = bandRows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
            sp.stage = static_cast<uint32_t>(SpatialKernel::TextureV5Apply);
            sp.strength = textureV5Gain(params.atmosphere.texture);
            sp.flags[0] = (targetGamut & 3u) | ((static_cast<uint32_t>(grid.s) & 0xFFu) << 4u);
            sp.flags[1] = gw; sp.flags[2] = gh; sp.flags[3] = 0u;
            sp.airlight[0] = static_cast<float>(roiOx); sp.airlight[1] = static_cast<float>(roiOy);
            sp.airlight[2] = static_cast<float>(gx0); sp.airlight[3] = static_cast<float>(gy0);
            const int dstIdx = nextPingPongSlot(curIdx);
            glUseProgram(spatialProgram);
            ensureDummyAux();
            glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(SpatialGpuParams), &sp);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, spatialUbo);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[curIdx]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[5]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, texV5FieldBuf);
            glDispatchCompute(static_cast<GLuint>((bandPixels + kWorkgroup - 1u) / kWorkgroup), 1u, 1u);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            curIdx = dstIdx;
        }
        if (maskTexActive) {
            uint32_t gw = 0u, gh = 0u; int32_t gx0 = 0, gy0 = 0;
            buildTextureV5FieldGpu(buffers[curIdx], w, bandRows, grid, roiOx, bandOy, targetGamut, false, 0u, gw, gh, gx0, gy0);
            float bandRoi[4]{fullRoi[0], fullRoi[1] + static_cast<float>(band.first) * invH * fullRoi[3],
                fullRoi[2], fullRoi[3] * (static_cast<float>(bandRows) * invH)};
            const bool hasWeights = savedWeightsIn != nullptr && !savedWeightsIn->empty() &&
                band.first + bandRows <= static_cast<uint32_t>(savedWeightsIn->height);
            const LocalMaskDehazeV5GpuContext texCtx = LocalMaskDehazeV5GpuContext::makeTexture(
                gw, gh, grid.s, gx0, gy0, roiOx, bandOy, static_cast<TargetGamut>(targetGamut), hasWeights, true);
            LocalMaskGpuPackResult pack;
            if (packLocalMasksGpuDescriptor(params.localMasks, params.precomputedLocalMaskAnchors,
                    static_cast<int>(w), static_cast<int>(bandRows), bandRoi, pack,
                    usesSceneGamutCompression(params.processingVersion), nullptr, true, nullptr, &texCtx, params.displayInput)) {
                const size_t descBytes = pack.words.size() * sizeof(uint32_t);
                allocateLmBuffer(0, descBytes);
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), pack.words.data());
                checkGL();
                lmDescHash = 0u; lmDescNeedsSample = false;
                for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
                    GLuint wBuf = 0u;
                    const int wSlot = pack.layers[li].savedWeightSlot;
                    if (hasWeights && wSlot >= 0 && wSlot < savedWeightsIn->layerCount) {
                        const size_t wBytes = bandPixels * sizeof(float);
                        if (bandWeightBuf == 0u) glGenBuffers(1, &bandWeightBuf);
                        glBindBuffer(GL_SHADER_STORAGE_BUFFER, bandWeightBuf);
                        if (bandWeightCap < wBytes) {
                            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(wBytes), nullptr, GL_DYNAMIC_DRAW);
                            checkGL(); bandWeightCap = wBytes;
                        }
                        weightStage.resize(bandPixels);
                        const uint16_t* srcQ = savedWeightsIn->plane(wSlot) + static_cast<size_t>(band.first) * w;
                        for (size_t i = 0; i < bandPixels; ++i) weightStage[i] = static_cast<float>(srcQ[i]) * (1.0f / 65535.0f);
                        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(wBytes), weightStage.data());
                        checkGL(); wBuf = bandWeightBuf;
                    }
                    executeLocalMaskLayer(li, pack.layers[li], w, bandRows, pack.totalPoints, curIdx,
                        0u, texV5FieldBuf, LocalMaskGpuPassMode::PostLookTexture, wBuf, true);
                }
            }
        }
        readBufferRange(curIdx, static_cast<size_t>(row - band.first) * w,
                        output.pixels.data() + size_t(row) * w, static_cast<size_t>(band.rows) * w);
        row += band.rows;
    }
}

}
