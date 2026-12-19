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

// #933 G4（GLES T2 分带污点修复）：复用既有着色器与 prelook_bands 编排，退出作用域释放带 SSBO。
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
        glGenBuffers(4, lmBuffers);
    }
    checkGL();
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
                                                GLuint descBuf, GLuint auxBuf, size_t totalCount) {
    if (totalCount == 0u) return;
    glUseProgram(prog);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, srcBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, dstBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, descBuf);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, auxBuf);
    const size_t kChunk = dispatchLimit * static_cast<size_t>(kWorkgroup);
    for (size_t off = 0u; off < totalCount; off += kChunk) {
        checkProcessingCancellation();
        const size_t chunk = std::min(kChunk, totalCount - off);
        ubo.dispatch[3] = static_cast<uint32_t>(off);
        glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GlesLocalMaskUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, lmUbo);
        glDispatchCompute(static_cast<GLuint>((chunk + kWorkgroup - 1u) / kWorkgroup), 1u, 1u);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    }
    checkGL();
}

void GlesPhotoContext::executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
                                                    uint32_t w, uint32_t h, uint32_t totalPoints, int& curIdx) {
    const size_t totalPixels = static_cast<size_t>(w) * h;
    const size_t workBytes = totalPixels * sizeof(RGB);
    GlesLocalMaskUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = li;
    ubo.dispatch[2] = totalPoints;
    if (!meta.hasSpatialOps) {
        const int dstIdx = nextPingPongSlot(curIdx);
        allocate(dstIdx, workBytes);
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::NonSpatial);
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], buffers[curIdx], totalPixels);
        curIdx = dstIdx;
        return;
    }
    ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::PrepSrgb);
    dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], lmBuffers[1], lmBuffers[0], buffers[curIdx], totalPixels);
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
    dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], curW, totalPixels);
    curIdx = dstIdx;
}

void GlesPhotoContext::runLocalMasksResident(int& curIdx, uint32_t w, uint32_t h, const RenderParams& params) {
    ensureLocalMaskPrograms();
    float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, lmRoiRect);
    LocalMaskGpuPackResult pack;
    if (!packLocalMasksGpuDescriptor(
            params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(w), static_cast<int>(h), lmRoiRect, pack,
            usesSceneGamutCompression(params.processingVersion))) {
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
    for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
        executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curIdx);
    }
}

// #933 G4（GLES T2 分带局部蒙版）：复用既有着色器与 prelook_bands 编排，退出作用域释放带 SSBO。
void GlesPhotoContext::runLocalMasksBanded(ImageData& host, const RenderParams& params) {
    ensureLocalMaskPrograms();
    struct BandGuard {
        GlesPhotoContext& impl;
        ~BandGuard() noexcept {
            impl.shrinkSsbo(impl.buffers[0], impl.capacities[0]);
            impl.shrinkSsbo(impl.buffers[2], impl.capacities[2]);
            for (int idx = 0; idx < 4; ++idx) impl.shrinkSsbo(impl.lmBuffers[idx], impl.lmCapacities[idx]);
            impl.lmDescHash = 0u;
            impl.lmDescNeedsSample = false;
            while (glGetError() != GL_NO_ERROR) {}
        }
    } guard{*this};
    prelook_bands::BandLimits limits{
        std::min(activeBandLimit, blockLimit), std::min(activeMaxBufferLimit, blockLimit), dispatchLimit, "GLES"};
    prelook_bands::runLocalMasksBanded(host, params, limits, [&](const prelook_bands::LocalMaskBandJob& job) {
        const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
        const size_t bandBytes = bandPixels * sizeof(RGB);
        upload(job.source, bandBytes);
        allocate(2, bandBytes);
        if (job.spatial) {
            allocateLmBuffer(1, bandBytes);
            allocateLmBuffer(2, bandBytes);
            allocateLmBuffer(3, bandBytes);
        } else {
            for (int idx = 1; idx < 4; ++idx) shrinkSsbo(lmBuffers[idx], lmCapacities[idx]);
        }
        const size_t descBytes = job.pack->words.size() * sizeof(uint32_t);
        allocateLmBuffer(0, descBytes);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), job.pack->words.data());
        checkGL();
        lmDescHash = 0u;
        lmDescNeedsSample = false;
        int curIdx = 0;
        for (uint32_t gi = job.layerBegin; gi < job.layerEnd; ++gi) {
            executeLocalMaskLayer(gi, job.pack->layers[gi], job.width, job.bandRows,
                                  job.pack->totalPoints, curIdx);
        }
        readBufferRange(curIdx, static_cast<size_t>(job.outRowOffset) * job.width,
                        job.out, static_cast<size_t>(job.outRows) * job.width);
    });
}

} // namespace sony2fuji
