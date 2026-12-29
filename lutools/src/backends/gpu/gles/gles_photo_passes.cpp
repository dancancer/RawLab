#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {
namespace gles_photo_detail {

GlesGeomCanvas buildGlesGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (opt.quarter_turns % 2) ? static_cast<int>(srcH) : static_cast<int>(srcW);
    const int rotH = (opt.quarter_turns % 2) ? static_cast<int>(srcW) : static_cast<int>(srcH);
    const double cosine = std::cos(static_cast<double>(opt.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(opt.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(opt.perspective_horizontal) +
        0.25 * std::abs(opt.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * cosine + h * absSin), h / (w * absSin + h * cosine));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int left = static_cast<int>(std::floor(static_cast<double>(opt.crop_x) * cw));
    const int top = static_cast<int>(std::floor(static_cast<double>(opt.crop_y) * ch));
    const int right = std::min(cw, std::max(left + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_x) + opt.crop_width) * cw))));
    const int bottom = std::min(ch, std::max(top + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_y) + opt.crop_height) * ch))));

    GlesGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.dims[0] = srcW;
    res.params.dims[1] = srcH;
    res.params.dims[2] = res.outWidth;
    res.params.dims[3] = res.outHeight;
    res.params.canvas[0] = left;
    res.params.canvas[1] = top;
    res.params.canvas[2] = cw;
    res.params.canvas[3] = ch;
    res.params.rotFlags[0] = rotW;
    res.params.rotFlags[1] = rotH;
    res.params.rotFlags[2] = opt.quarter_turns;
    res.params.rotFlags[3] = (opt.flip_horizontal ? 1 : 0) | (opt.flip_vertical ? 2 : 0);
    res.params.mode[0] = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.dfTrig[0] = static_cast<float>(cosine);
    res.params.dfTrig[1] = static_cast<float>(cosine - static_cast<double>(res.params.dfTrig[0]));
    res.params.dfTrig[2] = static_cast<float>(sine);
    res.params.dfTrig[3] = static_cast<float>(sine - static_cast<double>(res.params.dfTrig[2]));
    res.params.persp[0] = opt.perspective_horizontal;
    res.params.persp[1] = opt.perspective_vertical;
    return res;
}

}

using namespace gles_photo_detail;

void GlesPhotoContext::setAuxAndDcp(const RenderParams& params, bool useDcp) {
    checkProcessingCancellation();
    std::vector<float> packed;
    if (renderParamsNeedBasicToneField(params) && params.basicToneField && !params.basicToneField->empty()) {
        const auto& f = *params.basicToneField;
        const size_t n = f.slope.size();
        packed.resize(n * 2u);
        for (size_t i = 0; i < n; ++i) {
            packed[i * 2u] = f.slope[i];
            packed[i * 2u + 1u] = f.intercept[i];
        }
    } else {
        packed = {0.0f, 0.0f};
    }
    DcpGpuUniforms dcpUniforms{};
    if (useDcp && params.dcp) {
        std::vector<float> dcpData;
        if (!packDcpLookGpuData(*params.dcp, dcpUniforms, dcpData)) {
            throw std::runtime_error("Invalid DCP look data");
        }
        dcpUniforms.offsets[2] = static_cast<uint32_t>(packed.size());
        packed.insert(packed.end(), dcpData.begin(), dcpData.end());
    }
    const size_t bytes = packed.size() * sizeof(float);
    allocate(3, bytes);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), packed.data());
    glBindBuffer(GL_UNIFORM_BUFFER, dcpUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(DcpGpuUniforms), &dcpUniforms);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);

    const uint32_t zero = 0u;
    allocate(4, sizeof(uint32_t));
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &zero);
    checkGL();
}

bool GlesPhotoContext::hasDcpInvalid() {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[4]);
    auto mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), GL_MAP_READ_BIT);
    if (!mapped) {
        checkGL();
        throw std::runtime_error("GPU DCP status readback failed");
    }
    uint32_t flag = 0u;
    std::memcpy(&flag, mapped, sizeof(uint32_t));
    if (!glUnmapBuffer(GL_SHADER_STORAGE_BUFFER)) {
        checkGL();
        throw std::runtime_error("GPU DCP status buffer lost");
    }
    checkGL();
    return flag != 0u;
}

void GlesPhotoContext::uploadField(const std::vector<float>* data) {
    if (data && !data->empty()) {
        const size_t bytes = data->size() * sizeof(float);
        allocate(3, bytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data->data());
    } else {
        const float dummy[1]{0.0f};
        allocate(3, sizeof(dummy));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(dummy), dummy);
    }
    checkGL();
}

void GlesPhotoContext::ensureDummyAux() {
    if (capacities[5] == 0) {
        const float dummy[3]{0.0f, 0.0f, 0.0f};
        allocate(5, sizeof(dummy));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(dummy), dummy);
        checkGL();
    }
}

void GlesPhotoContext::dispatch(int source, int destination, size_t count, uint32_t inputRow,
                                       uint32_t outputRow, uint32_t offset, int stage, int evalPhase) {
    checkProcessingCancellation();
    if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[source]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[destination]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[3]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[4]);
    glUniform1ui(uniform("sourceStartRow"), inputRow);
    glUniform1ui(uniform("destinationStartRow"), outputRow);
    glUniform1ui(uniform("pixelCount"), static_cast<GLuint>(count));
    glUniform1ui(uniform("outputOffset"), offset);
    glUniform1i(uniform("stage"), stage);
    glUniform1i(uniform("evalPhase"), evalPhase);
    glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runPhotoResident(int srcIdx, int dstIdx, uint32_t sw, uint32_t sh,
                                               uint32_t dw, uint32_t dh, int stage, int evalPhase) {
    glUseProgram(program);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, curveUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, colorScienceUbo);
    const size_t dstCount = static_cast<size_t>(dw) * dh;
    allocate(dstIdx, dstCount * sizeof(RGB));
    sizeUniform("sourceSize", sw, sh);
    sizeUniform("destinationSize", dw, dh);
    dispatch(srcIdx, dstIdx, dstCount, 0u, 0u, 0u, stage, evalPhase);
}

void GlesPhotoContext::setLut(const std::shared_ptr<LUT3D>& lut) {
    glActiveTexture(GL_TEXTURE0);
    if (lut && cachedLut != lut) {
        cachedLut.reset();
        if (lut->getSize() > textureLimit) throw GpuCapabilityLimitError("LUT exceeds device texture limit");
        if (!texture) glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_3D, texture);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
        const auto data = buildLutTextureDataRGBA(*lut);
        const int size = lut->getSize();
        if (!validGlesLut3DContract(*lut, textureLimit, data.size())) {
            throw std::runtime_error("LUT texture contract invalid");
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, GlesPhotoPixelContract::kLutUnpackAlignment);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA32F, size, size, size, 0, GL_RGBA, GL_FLOAT, data.data());
        checkGL(); cachedLut = lut;
    }
    glBindTexture(GL_TEXTURE_3D, texture);
    glUniform1i(uniform("useLut"), lut ? 1 : 0);
    if (lut) {
        glUniform1i(uniform("inputIsSRGB"), lut->inputTransfer() == LUTTransfer::SRGB);
        glUniform1i(uniform("inputIsFLog"), lut->inputTransfer() == LUTTransfer::FLog);
        glUniform1i(uniform("outputIsLog"), lut->outputTransfer() != LUTTransfer::Display);
        glUniform1i(uniform("outputIsFLog"), lut->outputTransfer() == LUTTransfer::FLog);
        glUniform1i(uniform("lutSize"), lut->getSize());
        auto low = lut->domainMin(), high = lut->domainMax();
        glUniform3f(uniform("domainMin"), low.r, low.g, low.b);
        glUniform3f(uniform("domainMax"), high.r, high.g, high.b);
    }
}

void GlesPhotoContext::bands(const GpuSourceSpan& input, uint32_t width, uint32_t height,
                                    int stage, ImageData* output, int evalPhase, bool areaDownscale) {
    glUseProgram(program);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, curveUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 2, colorScienceUbo);
    const PhotoBands plan(input.width, input.height, width, height, std::min(activeBandLimit, blockLimit), dispatchLimit, areaDownscale);
    const size_t sourceRowBytes = static_cast<size_t>(input.width) * sizeof(RGB);
    const size_t outputRowBytes = static_cast<size_t>(width) * sizeof(RGB);
    sizeUniform("sourceSize", input.width, input.height);
    sizeUniform("destinationSize", width, height);
    for (uint32_t row = 0; row < height;) {
        const auto band = plan.at(row);
        const auto rows = band.rows, first = band.first, last = band.last;
        upload(input.pixels + size_t(first) * input.width, size_t(last - first + 1) * sourceRowBytes);
        const auto bytes = size_t(rows) * outputRowBytes;
        if (output) allocate(2, bytes);
        dispatch(0, output ? 2 : 1, size_t(rows) * width, first, row, output ? 0 : row * width, stage, evalPhase);
        if (output) read(output->pixels.data() + size_t(row) * width, bytes);
        row += rows;
    }
}

void GlesPhotoContext::bands(const ImageData& input, uint32_t width, uint32_t height,
                                    int stage, ImageData* output, int evalPhase, bool areaDownscale) {
    bands(GpuSourceSpan::fromImageData(input), width, height, stage, output, evalPhase, areaDownscale);
}

void GlesPhotoContext::ensureWorkBuffers() {
    if (!workBuffers[0]) {
        glGenBuffers(10, workBuffers);
        checkGL();
    }
}

void GlesPhotoContext::allocateWork(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES work SSBO exceeds device limit");
    ensureWorkBuffers();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, workBuffers[idx]);
    if (workCapacities[idx] != bytes) {
        workCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        workCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::allocateMaskClarityField(size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES mask clarity SSBO exceeds device limit");
    if (!maskClarityFieldBuf) glGenBuffers(1, &maskClarityFieldBuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, maskClarityFieldBuf);
    if (maskClarityFieldCap != bytes) {
        maskClarityFieldCap = 0u;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        maskClarityFieldCap = bytes;
    }
}

void GlesPhotoContext::ensureBasicFieldProgram() {
    if (basicFieldProgram) return;
    const GLuint compiled = makeProgram("photo_basic_field", kPhotoBasicFieldShader, &programCacheStats);
    try {
        if (!basicFieldUbo) {
            glGenBuffers(1, &basicFieldUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, basicFieldUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(BasicFieldUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        checkGL();
        basicFieldProgram = compiled;
    } catch (...) {
        glDeleteProgram(compiled);
        throw;
    }
}

void GlesPhotoContext::computeBasicToneFieldGpu(const RenderParams& params, int srcIdx,
                                                       uint32_t srcW, uint32_t srcH,
                                                       const ColorConverter::Matrix3x3& toSrgb, uint64_t revision,
                                                       uint32_t& outGw, uint32_t& outGh, bool applyMatrixAndExp) {
    ensureBasicFieldProgram();
    const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(srcW);
    const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(srcH);
    const double scale = std::min(1.0, 768.0 / std::max(diagW, diagH));
    outGw = static_cast<uint32_t>(std::max(1, std::min(static_cast<int>(srcW), static_cast<int>(std::lround(diagW * scale)))));
    outGh = static_cast<uint32_t>(std::max(1, std::min(static_cast<int>(srcH), static_cast<int>(std::lround(diagH * scale)))));
    const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(outGw, outGh) * 0.025))));
    const size_t fieldElems = static_cast<size_t>(outGw) * outGh;
    const size_t fieldBytes = fieldElems * 2u * sizeof(float);
    const bool hasMatrix = applyMatrixAndExp && !params.basicToneGpuAfterCalibration;
    allocateWork(0, fieldBytes);
    allocateWork(1, fieldBytes);

    const float varianceEps = basicToneFieldVarianceEps(params.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
    const RGB effectiveWb = (hasMatrix && unrollLuma)
        ? RGB(params.basicToneGpuUnitWB.r * params.basicToneGpuScalarExposure,
              params.basicToneGpuUnitWB.g * params.basicToneGpuScalarExposure,
              params.basicToneGpuUnitWB.b * params.basicToneGpuScalarExposure)
        : params.basicToneGpuUnitWB;
    const uint32_t unrollFlag = unrollLuma ? 1u : 0u;
    uint64_t key = 0u;
    if (revision != 0u && hasMatrix && !params.spotHeal.active() && !params.basicToneGpuAfterCalibration) {
        key = 14695981039346656037ull;
        key = fnvHashVal(key, revision);
        key = fnvHashVal(key, srcW);
        key = fnvHashVal(key, srcH);
        key = fnvHashVal(key, outGw);
        key = fnvHashVal(key, outGh);
        key = fnvHashVal(key, toSrgb);
        key = fnvHashVal(key, effectiveWb);
        key = fnvHashVal(key, varianceEps);
        key = fnvHashVal(key, unrollFlag);
        key = fnvHashVal(key, sony2fuji::fnvHashSpotHeal(params.spotHeal));
    }
    const bool cacheHit = hasMatrix && key != 0u && basicFieldCacheKey == key &&
        basicFieldCacheW == outGw && basicFieldCacheH == outGh && workCapacities[2] >= fieldBytes;

    BasicFieldUbo ubo{};
    ubo.dims[0] = srcW; ubo.dims[1] = srcH; ubo.dims[2] = outGw; ubo.dims[3] = outGh;
    ubo.flags[0] = radius; ubo.flags[2] = (hasMatrix ? 1u : 0u) | (unrollLuma ? 2u : 0u);
    ubo.row0[0] = toSrgb[0][0]; ubo.row0[1] = toSrgb[0][1]; ubo.row0[2] = toSrgb[0][2]; ubo.row0[3] = varianceEps;
    ubo.row1[0] = toSrgb[1][0]; ubo.row1[1] = toSrgb[1][1]; ubo.row1[2] = toSrgb[1][2];
    ubo.row2[0] = toSrgb[2][0]; ubo.row2[1] = toSrgb[2][1]; ubo.row2[2] = toSrgb[2][2];
    ubo.wb[0] = effectiveWb.r;
    ubo.wb[1] = effectiveWb.g;
    ubo.wb[2] = effectiveWb.b;
    ubo.wb[3] = (hasMatrix && !unrollLuma) ? std::log2(std::max(params.basicToneGpuScalarExposure, 1e-7f)) : 0.0f;

    glUseProgram(basicFieldProgram);
    const GLuint groups = static_cast<GLuint>((fieldElems + kWorkgroup - 1u) / kWorkgroup);
    auto runStage = [&](uint32_t stage, GLuint b0, GLuint b1, GLuint b2) {
        checkProcessingCancellation();
        ubo.flags[1] = stage;
        glBindBuffer(GL_UNIFORM_BUFFER, basicFieldUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(BasicFieldUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, basicFieldUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
        glDispatchCompute(groups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    };

    if (!cacheHit) {
        for (uint32_t s = 0u; s <= 4u; ++s) {
            runStage(s, buffers[srcIdx], workBuffers[0], workBuffers[1]);
        }
        if (params.basicToneFieldBuildCounter) {
            ++(*params.basicToneFieldBuildCounter);
        }
        if (hasMatrix && key != 0u) {
            allocateWork(2, fieldBytes);
            glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[0]);
            glBindBuffer(GL_COPY_WRITE_BUFFER, workBuffers[2]);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(fieldBytes));
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            basicFieldCacheKey = key;
            basicFieldCacheW = outGw;
            basicFieldCacheH = outGh;
        }
    }
    ubo.flags[3] = (hasMatrix && cacheHit) ? 0u : 1u;
    runStage(5u, buffers[srcIdx], workBuffers[0], (hasMatrix && cacheHit) ? workBuffers[2] : workBuffers[1]);
}

void GlesPhotoContext::setAuxFromGpuBasicField(const RenderParams& params, bool useDcp,
                                                      uint32_t gw, uint32_t gh) {
    checkProcessingCancellation();
    const size_t fieldFloats = static_cast<size_t>(gw) * gh * 2u;
    const size_t fieldBytes = fieldFloats * sizeof(float);
    DcpGpuUniforms dcpUniforms{};
    std::vector<float> dcpData;
    if (useDcp && params.dcp) {
        if (!packDcpLookGpuData(*params.dcp, dcpUniforms, dcpData)) {
            throw std::runtime_error("Invalid DCP look data");
        }
        dcpUniforms.offsets[2] = static_cast<uint32_t>(fieldFloats);
    }
    const size_t dcpBytes = dcpData.size() * sizeof(float);
    allocate(3, fieldBytes + dcpBytes);
    glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[0]);
    glBindBuffer(GL_COPY_WRITE_BUFFER, buffers[3]);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(fieldBytes));
    glBindBuffer(GL_COPY_READ_BUFFER, 0);
    glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
    if (!dcpData.empty()) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[3]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(fieldBytes),
            static_cast<GLsizeiptr>(dcpBytes), dcpData.data());
    }
    glBindBuffer(GL_UNIFORM_BUFFER, dcpUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(DcpGpuUniforms), &dcpUniforms);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
    const uint32_t zero = 0u;
    allocate(4, sizeof(uint32_t));
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &zero);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::ensureGeometryProgram() {
    if (geometryProgram) return;
    const GLuint compiled = makeProgram("photo_geometry", kPhotoGeometryShader, &programCacheStats);
    try {
        if (!geometryUbo) {
            glGenBuffers(1, &geometryUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, geometryUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(GeometryUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        checkGL();
        geometryProgram = compiled;
    } catch (...) {
        glDeleteProgram(compiled);
        throw;
    }
}

void GlesPhotoContext::runGeometryResident(int srcIdx, int dstIdx, uint32_t srcW, uint32_t srcH,
                                                  const GeometryOptions& opt, uint32_t& outW, uint32_t& outH) {
    ensureGeometryProgram();
    const GlesGeomCanvas canvas = buildGlesGeomCanvas(srcW, srcH, opt);
    outW = canvas.outWidth;
    outH = canvas.outHeight;
    const size_t outCount = static_cast<size_t>(outW) * outH;
    if (outCount > dispatchLimit) throw GpuCapabilityLimitError("Geometry dispatch exceeds device limit");
    allocate(dstIdx, outCount * sizeof(RGB));
    glUseProgram(geometryProgram);
    glBindBuffer(GL_UNIFORM_BUFFER, geometryUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GeometryUbo), &canvas.params);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, geometryUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
    glDispatchCompute(static_cast<GLuint>((outCount + kWorkgroup - 1u) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::ensureOutputPostProgram() {
    if (outputPostProgram) return;
    const GLuint compiled = makeProgram("photo_output_post", kPhotoOutputPostShader, &programCacheStats);
    try {
        if (!outputPostUbo) {
            glGenBuffers(1, &outputPostUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(OutputPostUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        checkGL();
        outputPostProgram = compiled;
    } catch (...) {
        glDeleteProgram(compiled);
        throw;
    }
}

void GlesPhotoContext::runOutputSharpenResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                       OutputSharpening level, bool unbounded, uint32_t targetGamut) {
    ensureOutputPostProgram();
    float strength = 0.0f;
    switch (level) {
        case OutputSharpening::Low: strength = 0.20f; break;
        case OutputSharpening::Standard: strength = 0.40f; break;
        case OutputSharpening::High: strength = 0.70f; break;
        case OutputSharpening::Off: strength = 0.0f; break;
    }
    const size_t count = static_cast<size_t>(w) * h;
    if (count > dispatchLimit) throw GpuCapabilityLimitError("Output sharpen dispatch exceeds device limit");
    allocate(dstIdx, count * sizeof(RGB));
    OutputPostUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = 3u | ((targetGamut & 3u) << 28u); ubo.dims[3] = 0u;
    ubo.cfg[0] = strength;
    ubo.cfg[1] = unbounded ? 1.0f : 0.0f;
    glUseProgram(outputPostProgram);
    glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OutputPostUbo), &ubo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, outputPostUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
    glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1u) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runQuantizeTpdfToWork9(int srcIdx, uint32_t w, uint32_t h, uint32_t channels,
                                                     uint32_t targetGamut) {
    ensureOutputPostProgram();
    const size_t totalBytes = static_cast<size_t>(w) * h * channels;
    const size_t wordCount = (totalBytes + 3u) >> 2u;
    if (wordCount > dispatchLimit) throw GpuCapabilityLimitError("Quantize dispatch exceeds device limit");
    const size_t allocBytes = wordCount * sizeof(uint32_t);
    allocateWork(9, allocBytes);
    OutputPostUbo ubo{};
    ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = channels | ((targetGamut & 3u) << 28u); ubo.dims[3] = 1u;
    glUseProgram(outputPostProgram);
    glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OutputPostUbo), &ubo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, outputPostUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, workBuffers[9]);
    glDispatchCompute(static_cast<GLuint>((wordCount + kWorkgroup - 1u) / kWorkgroup), 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

void GlesPhotoContext::runQuantizeTpdfResident(int srcIdx, uint32_t w, uint32_t h, uint32_t channels,
                                                     OwnedPixelBuffer& outBuffer, uint32_t targetGamut) {
    runQuantizeTpdfToWork9(srcIdx, w, h, channels, targetGamut);
    const size_t totalBytes = static_cast<size_t>(w) * h * channels;
    checkProcessingCancellation();
    ScopedSsboReadMap map(workBuffers[9], totalBytes);
    std::unique_ptr<void, decltype(&std::free)> hostBytes(std::malloc(totalBytes), std::free);
    if (!hostBytes) throw std::bad_alloc();
    std::memcpy(hostBytes.get(), map.ptr, totalBytes);
    map.finish();
    ++readbacks;
    checkProcessingCancellation();
    outBuffer.reset();
    outBuffer.data = hostBytes.release();
    outBuffer.sizeBytes = totalBytes;
    outBuffer.width = w;
    outBuffer.height = h;
    outBuffer.strideBytes = static_cast<uint32_t>(static_cast<size_t>(w) * channels);
    outBuffer.format = (channels == 4u) ? PixelBufferFormat::RGBA8 : PixelBufferFormat::RGB8;
}

void GlesPhotoContext::runDetailResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                uint32_t direction, float amount, bool unbounded) {
    ensureFilterProgram();
    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    FilterParams fp{};
    fp.width = w; fp.height = h;
    fp.stage = static_cast<uint32_t>(FilterStage::Detail);
    fp.direction = direction;
    fp.strength = direction == 0u ? std::clamp(amount, 0.f, 1.f) : std::clamp(amount, 0.f, 2.f);
    fp.sourceRow = 0u; fp.outputRow = 0u;
    fp.count = w * h;
    fp.roiFullSize[2] = unbounded ? 1u : 0u;
    dispatchFilter(fp, buffers[srcIdx], 0u, buffers[dstIdx]);
}

void GlesPhotoContext::runPhotoEffectsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                      const PhotoEffectsOptions& settings,
                                                      const SubRectMap& roiMap, bool unbounded) {
    ensureFilterProgram();
    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    FilterParams fp{};
    fp.width = w; fp.height = h;
    fp.stage = static_cast<uint32_t>(FilterStage::PhotoEffects);
    fp.direction = static_cast<uint32_t>(settings.grainToneCurve);
    fp.firmThreshold = static_cast<uint32_t>(settings.grainFormatPreset);
    fp.vignette[0] = settings.vignetteAmount; fp.vignette[1] = settings.vignetteMidpoint;
    fp.vignette[2] = settings.vignetteRoundness; fp.vignette[3] = settings.vignetteFeather;
    fp.grain[0] = settings.vignetteHighlights; fp.grain[1] = settings.grainAmount;
    fp.grain[2] = settings.grainSize; fp.grain[3] = settings.grainRoughness;
    fillRoiNormalizedRect(roiMap, fp.roiRect);
    if (roiMap.active()) {
        fp.roiFullSize[0] = static_cast<uint32_t>(roiMap.fullWidth);
        fp.roiFullSize[1] = static_cast<uint32_t>(roiMap.fullHeight);
    }
    fp.roiFullSize[2] = unbounded ? 1u : 0u;
    fp.sourceRow = 0u; fp.outputRow = 0u;
    fp.count = w * h;
    dispatchFilter(fp, buffers[srcIdx], 0u, buffers[dstIdx]);
}

void GlesPhotoContext::buildFilmOpticsProxy(int srcIdx, uint32_t w, uint32_t h, bool isBloom,
                                                   float thresh, float radiusParam,
                                                   uint32_t& outW, uint32_t& outH, size_t& outFloats) {
    const auto geom = computeFilmOpticsProxyGeometry(
        static_cast<int>(w), static_cast<int>(h), radiusParam, isBloom, 1024);
    outW = static_cast<uint32_t>(geom.proxyWidth);
    outH = static_cast<uint32_t>(geom.proxyHeight);
    const uint32_t ch = isBloom ? 3u : 1u;
    const size_t totalPixels = static_cast<size_t>(outW) * outH;
    outFloats = totalPixels * ch;
    const size_t bytes = outFloats * sizeof(float);
    allocateFilter(1, bytes);
    allocateFilter(2, bytes);
    allocateFilter(3, bytes);
    allocateFilter(4, bytes);

    FilterParams ds{};
    ds.width = w; ds.height = h;
    ds.step = outW; ds.level = outH;
    ds.channels = isBloom ? 1u : 0u;
    ds.radius = h;
    ds.sourceRow = 0u; ds.outputRow = 0u;
    ds.count = static_cast<uint32_t>(totalPixels);
    ds.epsilon = thresh;
    ds.stage = static_cast<uint32_t>(FilterStage::FilmOpticsDownsample);
    dispatchFilter(ds, buffers[srcIdx], 0u, filterBuffers[1]);

    FilterParams blur{};
    blur.width = outW; blur.height = outH;
    blur.channels = ch;
    blur.count = static_cast<uint32_t>(totalPixels);
    blur.radius = static_cast<uint32_t>(geom.coreRadiusPx);
    blur.sigma = geom.coreSigma;
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
    dispatchFilter(blur, filterBuffers[1], 0u, filterBuffers[2]);
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
    dispatchFilter(blur, filterBuffers[2], 0u, filterBuffers[3]);

    blur.radius = static_cast<uint32_t>(geom.tailRadiusPx);
    blur.sigma = geom.tailSigma;
    blur.direction = 1u;
    blur.strength = 0.40f;
    blur.epsilon = 0.60f;
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
    dispatchFilter(blur, filterBuffers[3], 0u, filterBuffers[2]);
    blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
    dispatchFilter(blur, filterBuffers[2], filterBuffers[3], filterBuffers[4]);
}

bool GlesPhotoContext::runFilmOpticsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                                    const FilmOpticsOptions& options,
                                                    const FilmOpticsField* precomputedField,
                                                    const SubRectMap& roiMap, bool unbounded) {
    ensureFilterProgram();
    const bool usePrecomputed = precomputedField && !precomputedField->empty();
    const bool hasHal = options.halationAmount > 0.0f &&
        (!usePrecomputed || (precomputedField->halWidth > 0 && precomputedField->halHeight > 0 &&
                             !precomputedField->halGlow.empty()));
    const bool hasBloom = options.bloomAmount > 0.0f &&
        (!usePrecomputed || (precomputedField->bloomWidth > 0 && precomputedField->bloomHeight > 0 &&
                             !precomputedField->bloomGlow.empty()));
    if (!hasHal && !hasBloom) return false;

    uint32_t halW = 0, halH = 0, bloomW = 0, bloomH = 0;
    size_t halFloats = 0, bloomFloats = 0;
    GLuint glowBuf = filterBuffers[4];
    uint32_t bloomOffsetFloats = 0u;
    if (usePrecomputed) {
        std::vector<float> packedGlow;
        packedGlow.reserve((hasHal ? precomputedField->halGlow.size() : 0u) +
                           (hasBloom ? precomputedField->bloomGlow.size() : 0u));
        if (hasHal) {
            halW = static_cast<uint32_t>(precomputedField->halWidth);
            halH = static_cast<uint32_t>(precomputedField->halHeight);
            packedGlow.insert(packedGlow.end(), precomputedField->halGlow.begin(), precomputedField->halGlow.end());
        }
        bloomOffsetFloats = static_cast<uint32_t>(packedGlow.size());
        if (hasBloom) {
            bloomW = static_cast<uint32_t>(precomputedField->bloomWidth);
            bloomH = static_cast<uint32_t>(precomputedField->bloomHeight);
            packedGlow.insert(packedGlow.end(), precomputedField->bloomGlow.begin(), precomputedField->bloomGlow.end());
        }
        if (packedGlow.empty()) return false;
        const size_t glowBytes = packedGlow.size() * sizeof(float);
        allocateFilter(5, glowBytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(glowBytes), packedGlow.data());
        checkGL();
        glowBuf = filterBuffers[5];
    } else if (hasHal && hasBloom) {
        const auto bloomGeomPre = computeFilmOpticsProxyGeometry(
            static_cast<int>(w), static_cast<int>(h), options.bloomRadius, true, 1024);
        const size_t expectedBloomFloats =
            static_cast<size_t>(bloomGeomPre.proxyWidth) * static_cast<size_t>(bloomGeomPre.proxyHeight) * 3u;
        buildFilmOpticsProxy(srcIdx, w, h, false, filmOpticsThresholdNorm(options.halationThreshold),
                             options.halationRadius, halW, halH, halFloats);
        allocateFilter(5, (halFloats + expectedBloomFloats) * sizeof(float));
        auto copyGlow = [&](size_t dstOffsetBytes, size_t copyBytes) {
            glBindBuffer(GL_COPY_READ_BUFFER, filterBuffers[4]);
            glBindBuffer(GL_COPY_WRITE_BUFFER, filterBuffers[5]);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0,
                                static_cast<GLintptr>(dstOffsetBytes), static_cast<GLsizeiptr>(copyBytes));
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
        };
        copyGlow(0, halFloats * sizeof(float));
        buildFilmOpticsProxy(srcIdx, w, h, true, filmOpticsThresholdNorm(options.bloomThreshold),
                             options.bloomRadius, bloomW, bloomH, bloomFloats);
        copyGlow(halFloats * sizeof(float), bloomFloats * sizeof(float));
        glowBuf = filterBuffers[5];
        bloomOffsetFloats = static_cast<uint32_t>(halFloats);
    } else if (hasHal) {
        buildFilmOpticsProxy(srcIdx, w, h, false, filmOpticsThresholdNorm(options.halationThreshold),
                             options.halationRadius, halW, halH, halFloats);
    } else {
        buildFilmOpticsProxy(srcIdx, w, h, true, filmOpticsThresholdNorm(options.bloomThreshold),
                             options.bloomRadius, bloomW, bloomH, bloomFloats);
    }

    allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
    FilterParams comp{};
    comp.width = w; comp.height = h;
    comp.step = halW; comp.level = halH;
    comp.channels = bloomOffsetFloats;
    comp.direction = bloomW; comp.firmThreshold = bloomH;
    comp.strength = filmOpticsAmountNorm(options.halationAmount);
    comp.epsilon = filmOpticsHueNorm(options.halationHue);
    comp.vignette[0] = filmOpticsAmountNorm(options.bloomAmount);
    comp.vignette[1] = hasHal ? 1.0f : 0.0f;
    comp.vignette[2] = hasBloom ? 1.0f : 0.0f;
    fillRoiNormalizedRect(roiMap, comp.roiRect);
    comp.roiFullSize[2] = unbounded ? 1u : 0u;
    comp.sourceRow = 0u; comp.outputRow = 0u;
    comp.count = w * h;
    comp.stage = static_cast<uint32_t>(FilterStage::FilmOpticsComposite);
    dispatchFilter(comp, buffers[srcIdx], glowBuf, buffers[dstIdx]);
    return true;
}

namespace gles_photo_detail {

uint64_t computeResidentAtmoKey(const PhotoRenderSetup& setup) noexcept {
    if (setup.sourceFingerprint == 0u || (!setup.dehazeActive && !setup.clarityActive && !setup.textureActive)) {
        return 0u;
    }
    const auto& params = setup.params;
    uint64_t key = 14695981039346656037ull;
    key = fnvHashVal(key, setup.sourceFingerprint);
    key = fnvHashVal(key, setup.upw);
    key = fnvHashVal(key, setup.uph);
    key = fnvHashVal(key, setup.diagSrcW);
    key = fnvHashVal(key, setup.diagSrcH);
    key = fnvHashVal(key, params.processingVersion);
    key = fnvHashVal(key, setup.toSrgb);
    key = fnvHashVal(key, setup.exposure);
    key = fnvHashVal(key, params.relativeWB);
    key = fnvHashVal(key, params.displayV5ExpWb.hash());
    key = fnvHashVal(key, params.displayInput);
    key = fnvHashVal(key, params.calibration);
    key = fnvHashVal(key, params.basicV3);
    key = fnvHashVal(fnvHashVal(key, params.basicTone), params.basicToneGuideQuantiles.hash());
    key = fnvHashVal(key, params.defringe);
    key = fnvHashVal(key, hashLocalMaskStackPreLook(params.localMasks, usesBasicV5Controls(params.processingVersion)));
    key = fnvHashVal(key, fnvHashSpotHeal(params.spotHeal));
    key = fnvHashVal(key, params.roiMap);
    key = fnvHashVal(key, setup.csUbo);
    key = fnvHashVal(key, params.lutStrength);
    const uintptr_t lutPtr = reinterpret_cast<uintptr_t>(params.lut.get());
    const uintptr_t dcpPtr = reinterpret_cast<uintptr_t>(params.dcp.get());
    key = fnvHashVal(key, lutPtr);
    key = fnvHashVal(key, dcpPtr);
    key = fnvHashVal(key, params.analog.diffusionEnabled);
    key = fnvHashVal(key, params.analog.filmEnabled);
    key = fnvHashVal(key, setup.targetGamut);
    if (setup.analogActive) {
        key = fnvHashVal(key, params.exifFocal35mm);
        for (unsigned char ch : params.analog.diffusionJson) key = fnvHashVal(key, ch);
        for (unsigned char ch : params.analog.filmJson) key = fnvHashVal(key, ch);
    }
    return key;
}

void buildGlesCpuFallbackBasicField(PhotoRenderSetup& setup) {
    const auto& params = setup.params;
    const RGB expWB = params.displayV5ExpWb.active
        ? RGB(1.0f, 1.0f, 1.0f)
        : RGB(params.basicToneGpuUnitWB.r * params.basicToneGpuScalarExposure,
              params.basicToneGpuUnitWB.g * params.basicToneGpuScalarExposure,
              params.basicToneGpuUnitWB.b * params.basicToneGpuScalarExposure);
    const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : setup.pw;
    const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : setup.ph;
    const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
    const float varianceEps = basicToneFieldVarianceEps(params.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
    const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*> postCtx{
        params.displayV5ExpWb.active ? &params.displayV5ExpWb : nullptr,
        (params.basicToneGpuAfterCalibration && prepCal.active) ? &prepCal : nullptr
    };
    auto applyPost = +[](const RGB& linear, const void* ctx) -> RGB {
        const auto& c = *static_cast<const std::pair<const DisplayV5ExposureWbParams*, const PreparedCameraCalibration*>*>(ctx);
        RGB r = c.first ? applyDisplayV5ExposureWb(linear, *c.first) : linear;
        return c.second ? applyCameraCalibrationPixel(r, *c.second) : r;
    };
    setup.fallbackBasicFieldPtr = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
        setup.input.pixels, setup.pw, setup.ph, setup.toSrgb, expWB,
        (postCtx.first || postCtx.second) ? applyPost : nullptr, &postCtx,
        diagW, diagH, varianceEps, unrollLuma));
    setup.effectiveParams.basicToneField = setup.fallbackBasicFieldPtr;
    if (params.basicToneFieldBuildCounter) ++(*params.basicToneFieldBuildCounter);
}

} // namespace gles_photo_detail

}
