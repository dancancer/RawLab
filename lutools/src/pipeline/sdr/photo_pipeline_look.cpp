#include "pipeline/sdr/photo_pipeline_stages_internal.h"

#include "domain/color/lut_compatibility.h"
#include "backends/cpu_hwy/lut_hwy.h"
#include "domain/color/lut_interpolation.h"
#include "base/parallel_pixels.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/color/photo_lut.h"
#include "domain/color/photo_rendering.h"
#include "base/processing_cancellation.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace sony2fuji {
namespace pipeline_stages_detail {

bool isLutDiagnosticsEnabled() {
    const char* value = std::getenv("SONY2FUJI_LUT_DIAG");
    return value != nullptr && value[0] != '\0';
}

void logFLog2Diagnostics(const GammaConverter::FLog2Diagnostics& diagnostics) {
    std::fprintf(stderr,
        "F-Log2 diagnostics: min=%f max=%f scale=%f offset=%f neg=%zu over=%zu\n",
        diagnostics.min_linear, diagnostics.max_linear, diagnostics.scale, diagnostics.offset,
        diagnostics.negative_pixels, diagnostics.over_pixels);
}

void applyFLog2Encoding(ImageData& image, bool clampOnly,
    GammaConverter::FLog2Diagnostics* total) {
    GammaConverter::FLog2Options options;
    options.normalizeToRange = !clampOnly;
    options.clampOnly = clampOnly;
    options.enableDiagnostics = isLutDiagnosticsEnabled();

    GammaConverter::FLog2Diagnostics diagnostics =
        GammaConverter::applyFLog2ToImage(image, options);
    if (options.enableDiagnostics) {
        if (total) {
            total->min_linear = std::min(total->min_linear, diagnostics.min_linear);
            total->max_linear = std::max(total->max_linear, diagnostics.max_linear);
            total->negative_pixels += diagnostics.negative_pixels;
            total->over_pixels += diagnostics.over_pixels;
        } else logFLog2Diagnostics(diagnostics);
    }
}

RenderStatus PreparedPhotoLook::create(
    const std::shared_ptr<LUT3D>& inLut,
    const std::shared_ptr<const DcpLook>& inDcp,
    float inStrength,
    bool inDisplayInput,
    const GpuConfig& config,
    PreparedPhotoLook& out,
    bool inSceneGamutCompress,
    TargetGamut inTargetGamut
) {
    out.lut = inLut;
    out.dcp = inDcp;
    out.strength = inStrength;
    out.displayInput = inDisplayInput;
    out.sceneGamutCompress = inSceneGamutCompress;
    out.targetGamut = inTargetGamut;
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES)
    out.gpuLookTransaction = config.mode != GpuMode::Off && inLut && !inDcp && !inLut->requiresCPU();
#else
    (void)config;
    out.gpuLookTransaction = false;
#endif
    if (inLut && inLut->hasColorContract()) {
        out.contract = std::make_unique<ContractLUTEvaluator>(inLut, inSceneGamutCompress, inTargetGamut);
        if (!out.contract->supportsInput(inDisplayInput)) return RenderStatus::Unsupported;
    }
    out.srgbLookInput = inLut && !inDcp && !out.contract &&
        inLut->inputTransfer() == LUTTransfer::SRGB;
    out.diagnosticBlocks = !out.gpuLookTransaction && inLut && !inDcp && !out.contract &&
        inLut->inputTransfer() == LUTTransfer::FLog2 && isLutDiagnosticsEnabled();
    if (inLut && !inDcp && !out.contract) {
        out.isVlt = inLut->isVLT();
        out.tetrahedral = inLut->hasColorContract() &&
            inLut->colorContract().interpolation == LUTInterpolation::Tetrahedral;
        out.lutSize = inLut->getSize();
        out.table = lutTableData(*inLut);
        out.low = inLut->domainMin();
        out.high = inLut->domainMax();
        out.inputTransfer = inLut->inputTransfer();
        out.outputTransfer = inLut->outputTransfer();
        if (!out.srgbLookInput) {
            const auto m = photoLUTInputMatrix(out.inputTransfer);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    out.inputMatrixFlat[r * 3 + c] = m[r][c];
                }
            }
        }
    }
    return RenderStatus::Ok;
}

void PreparedPhotoLook::convertDisplaySrgbBufferToTarget(RGB* buf, size_t count) const noexcept {
    if (targetGamut == TargetGamut::sRGB) return;
    const auto& toTarget = srgbToTargetMatrix(targetGamut);
    for (size_t i = 0; i < count; ++i) {
        const RGB lin(
            decodeSrgbWorkingTrc(buf[i].r),
            decodeSrgbWorkingTrc(buf[i].g),
            decodeSrgbWorkingTrc(buf[i].b));
        const RGB mapped = preEncodeGamutMap(applyGamutMat3(lin, toTarget), targetGamut);
        buf[i] = RGB(
            encodeSrgbWorkingTrc(mapped.r),
            encodeSrgbWorkingTrc(mapped.g),
            encodeSrgbWorkingTrc(mapped.b));
    }
}

void PreparedPhotoLook::encodeDisplaySrgbOnly(const RGB* src, RGB* dst, size_t count) const noexcept {
    if (displayInput) {
        photo_color_hwy::applySrgbEncode(src, dst, count);
    } else {
        photo_color_hwy::applyNeutralDisplay(src, dst, count, sceneGamutCompress, TargetGamut::sRGB);
    }
}

void PreparedPhotoLook::encodeDisplay(const RGB* src, RGB* dst, size_t count) const noexcept {
    if (displayInput) {
        if (targetGamut == TargetGamut::sRGB) {
            photo_color_hwy::applySrgbEncode(src, dst, count);
        } else {
            const auto& toTarget = srgbToTargetMatrix(targetGamut);
            for (size_t i = 0; i < count; ++i) {
                const RGB tgt = applyGamutMat3(src[i], toTarget);
                dst[i] = RGB(
                    GammaConverter::applySRGBGamma(tgt.r),
                    GammaConverter::applySRGBGamma(tgt.g),
                    GammaConverter::applySRGBGamma(tgt.b));
            }
        }
    } else {
        photo_color_hwy::applyNeutralDisplay(src, dst, count, sceneGamutCompress, targetGamut);
    }
}

void PreparedPhotoLook::applyCpuChunk(
    const RGB* src,
    RGB* dst,
    size_t count,
    RGB* workBuf,
    RGB* baseBuf,
    GammaConverter::FLog2Diagnostics* localDiag,
    std::atomic<bool>& nonFinite
) const noexcept {
    if (count == 0) return;
    if (!lut && !dcp) {
        encodeDisplay(src, dst, count);
        return;
    }
    const bool exactOne = (strength == 1.0f);
    if (srgbLookInput && !contract && !dcp && outputTransfer == LUTTransfer::Display) {
        if (targetGamut == TargetGamut::sRGB) {
            encodeDisplay(src, baseBuf, count);
            if (exactOne) {
                lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, baseBuf, dst, count);
            } else {
                lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, baseBuf, workBuf, count);
                photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
            }
            return;
        }
        encodeDisplaySrgbOnly(src, workBuf, count);
        lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, workBuf, workBuf, count);
        convertDisplaySrgbBufferToTarget(workBuf, count);
        if (exactOne) {
            if (workBuf != dst) std::memcpy(dst, workBuf, count * sizeof(RGB));
        } else {
            encodeDisplay(src, baseBuf, count);
            photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
        }
        return;
    }
    if (!exactOne) {
        encodeDisplay(src, baseBuf, count);
    }
    if (dcp) {
        for (size_t i = 0; i < count; ++i) {
            workBuf[i] = dcp->apply(src[i], targetGamut);
        }
    } else if (contract) {
        if (nonFinite.load(std::memory_order_acquire)) return;
        for (size_t i = 0; i < count; ++i) {
            const RGB out = contract->apply(src[i]);
            if (!std::isfinite(out.r) || !std::isfinite(out.g) || !std::isfinite(out.b)) {
                nonFinite.store(true, std::memory_order_release);
                return;
            }
            workBuf[i] = out;
        }
    } else {
        if (srgbLookInput) {
            if (targetGamut == TargetGamut::sRGB && !exactOne) {
                std::memcpy(workBuf, baseBuf, count * sizeof(RGB));
            } else {
                encodeDisplaySrgbOnly(src, workBuf, count);
            }
        } else {
            if (localDiag) {
                const auto fgMat = ColorConverter::getConversionMatrix(
                    ColorSpace::sRGB, ColorSpace::FujiFilm_FGamut);
                for (size_t i = 0; i < count; ++i) {
                    const RGB fg = ColorConverter::applyMatrix(src[i], fgMat);
                    const float lowVal = std::min({fg.r, fg.g, fg.b});
                    const float highVal = std::max({fg.r, fg.g, fg.b});
                    localDiag->min_linear = std::min(localDiag->min_linear, lowVal);
                    localDiag->max_linear = std::max(localDiag->max_linear, highVal);
                    localDiag->negative_pixels += lowVal < 0;
                    localDiag->over_pixels += highVal > 1;
                }
            }
            photo_color_hwy::applyMatrixAndLogEncode(
                src, workBuf, count, inputMatrixFlat, inputTransfer == LUTTransfer::FLog);
        }
        lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, workBuf, workBuf, count);
        if (outputTransfer != LUTTransfer::Display) {
            photo_color_hwy::applyLogDecodeAndNeutralDisplay(
                workBuf, count, outputTransfer == LUTTransfer::FLog, sceneGamutCompress, targetGamut);
        } else if (targetGamut != TargetGamut::sRGB) {
            convertDisplaySrgbBufferToTarget(workBuf, count);
        }
    }
    if (exactOne) {
        if (workBuf != dst) std::memcpy(dst, workBuf, count * sizeof(RGB));
    } else {
        photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
    }
}

} // namespace pipeline_stages_detail

RenderStatus applyPhotoLook(
    ImageData& image,
    const std::shared_ptr<LUT3D>& lut,
    const std::shared_ptr<const DcpLook>& dcp,
    float strength,
    bool displayInput,
    const GpuConfig& config,
    bool sceneGamutCompress,
    TargetGamut targetGamut
) {
    using pipeline_stages_detail::PreparedPhotoLook;
    using pipeline_stages_detail::applyFLog2Encoding;
    using pipeline_stages_detail::lerpRGB;
    using pipeline_stages_detail::logFLog2Diagnostics;

    PreparedPhotoLook prep;
    const RenderStatus prepStatus = PreparedPhotoLook::create(
        lut, dcp, strength, displayInput, config, prep, sceneGamutCompress, targetGamut);
    if (prepStatus != RenderStatus::Ok) return prepStatus;

    if (!prep.gpuLookTransaction) {
        checkProcessingCancellation();
        std::atomic<bool> nonFinite{false};
        GammaConverter::FLog2Diagnostics diagnostics;
        diagnostics.min_linear = std::numeric_limits<float>::max();
        diagnostics.max_linear = std::numeric_limits<float>::lowest();
        std::mutex diagMutex;

        parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
            constexpr size_t kBlock = 4096;
            std::vector<RGB> workBuf;
            std::vector<RGB> baseBuf;
            if (lut || dcp) {
                workBuf.resize(kBlock);
                baseBuf.resize(kBlock);
            }
            GammaConverter::FLog2Diagnostics localDiag;
            localDiag.min_linear = std::numeric_limits<float>::max();
            localDiag.max_linear = std::numeric_limits<float>::lowest();

            for (size_t begin = first; begin < last; begin += kBlock) {
                if (nonFinite.load(std::memory_order_acquire)) return;
                const size_t count = std::min(kBlock, last - begin);
                RGB* chunk = image.pixels.data() + begin;
                prep.applyCpuChunk(
                    chunk,
                    chunk,
                    count,
                    workBuf.data(),
                    baseBuf.data(),
                    prep.diagnosticBlocks ? &localDiag : nullptr,
                    nonFinite);
            }
            if (prep.diagnosticBlocks) {
                std::lock_guard<std::mutex> lock(diagMutex);
                diagnostics.min_linear = std::min(diagnostics.min_linear, localDiag.min_linear);
                diagnostics.max_linear = std::max(diagnostics.max_linear, localDiag.max_linear);
                diagnostics.negative_pixels += localDiag.negative_pixels;
                diagnostics.over_pixels += localDiag.over_pixels;
            }
        });
        if (nonFinite.load(std::memory_order_acquire)) return RenderStatus::ProcessingError;
        if (prep.diagnosticBlocks) logFLog2Diagnostics(diagnostics);
        return RenderStatus::Ok;
    }

    const bool srgbLookInput = prep.srgbLookInput;
    const auto& contract = prep.contract;
    const bool diagnosticBlocks = prep.diagnosticBlocks;
    const auto toTarget = srgbToTargetMatrix(targetGamut);
    GammaConverter::FLog2Diagnostics diagnostics;
    diagnostics.min_linear = std::numeric_limits<float>::max();
    diagnostics.max_linear = std::numeric_limits<float>::lowest();

    auto convertWorkingSrgbToTarget = [&](ImageData& buf) {
        if (targetGamut == TargetGamut::sRGB) return;
        parallelPixelRanges(buf.pixels.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                RGB& p = buf.pixels[i];
                const RGB lin(decodeSrgbWorkingTrc(p.r), decodeSrgbWorkingTrc(p.g), decodeSrgbWorkingTrc(p.b));
                const RGB mapped = preEncodeGamutMap(applyGamutMat3(lin, toTarget), targetGamut);
                p = RGB(encodeSrgbWorkingTrc(mapped.r), encodeSrgbWorkingTrc(mapped.g), encodeSrgbWorkingTrc(mapped.b));
            }
        });
    };

    auto render = [&](ImageData& working) {
        checkProcessingCancellation();
        auto encodeInPlace = [&](std::vector<RGB>& pixels, TargetGamut encGamut) {
            const auto& encMat = srgbToTargetMatrix(encGamut);
            parallelPixelRanges(pixels.size(), [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    auto& p = pixels[i];
                    if (displayInput) {
                        const RGB tgt = (encGamut == TargetGamut::sRGB) ? p : applyGamutMat3(p, encMat);
                        p = RGB(
                            GammaConverter::applySRGBGamma(tgt.r),
                            GammaConverter::applySRGBGamma(tgt.g),
                            GammaConverter::applySRGBGamma(tgt.b));
                    } else {
                        p = (encGamut == TargetGamut::sRGB)
                            ? neutralDisplayRgb(p, sceneGamutCompress)
                            : neutralDisplayFromLinearSrgb(p, sceneGamutCompress, encGamut);
                    }
                }
            });
        };
        ImageData base;
        if (srgbLookInput) {
            if (targetGamut == TargetGamut::sRGB) {
                // sRGB 输入 LUT 直接编码工作像素，编码后再取混合基准，省一次整幅回拷。
                encodeInPlace(working.pixels, TargetGamut::sRGB);
                base = working;
            } else {
                base = working;
                encodeInPlace(base.pixels, targetGamut);
                encodeInPlace(working.pixels, TargetGamut::sRGB);
            }
        } else {
            base = working;
            encodeInPlace(base.pixels, targetGamut);
        }
        if (dcp) {
            parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    working.pixels[i] = dcp->apply(working.pixels[i], targetGamut);
                }
            });
        } else if (contract) {
            std::atomic<bool> nonFinite{false};
            parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
                if (nonFinite.load(std::memory_order_acquire)) return;
                for (size_t i = first; i < last; ++i) {
                    auto& pixel = working.pixels[i];
                    pixel = contract->apply(pixel);
                    if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                        nonFinite.store(true, std::memory_order_release);
                        return;
                    }
                }
            });
            if (nonFinite.load(std::memory_order_acquire)) return RenderStatus::ProcessingError;
        } else {
            if (!srgbLookInput) {
                if (lut->inputTransfer() == LUTTransfer::FLog2) {
                    ColorConverter().convertImage(working, ColorSpace::sRGB, ColorSpace::FujiFilm_FGamut);
                    applyFLog2Encoding(working, false, diagnosticBlocks ? &diagnostics : nullptr);
                } else {
                    encodePhotoLUTInput(working, lut->inputTransfer());
                }
            }
            const auto result = applyLUTWithConfig(lut, working, config);
            checkProcessingCancellation();
            if (result != ErrorCode::Success) return mapErrorCode(result);
            if (lut->outputTransfer() != LUTTransfer::Display) {
                renderPhotoLUTOutput(working, lut->outputTransfer(), sceneGamutCompress, targetGamut);
            } else {
                convertWorkingSrgbToTarget(working);
            }
        }
        parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                working.pixels[i] = lerpRGB(base.pixels[i], working.pixels[i], strength);
            }
        });
        return RenderStatus::Ok;
    };
    return render(image);
}

} // namespace sony2fuji
