#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "platform/sdr_memory_admission.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <new>

namespace sony2fuji {

void RawLabLibRaw::setXTransDemosaic(XTransDemosaicRun* run) {
    xTrans_ = run;
    callbacks.interpolate_xtrans_cb = run ? &RawLabLibRaw::interpolateXTrans : nullptr;
}

void RawLabLibRaw::interpolateXTrans(void* context) {
    auto* self = static_cast<RawLabLibRaw*>(static_cast<LibRaw*>(context));
    // 与 interpolateBayer 保持完全一致的异常转换约定。
    try {
        self->xTransInterpolate();
    } catch (const ProcessingCancelled&) {
        throw LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const LibRaw_exceptions&) {
        throw;
    } catch (...) {
        throw LIBRAW_EXCEPTION_DECODE_RAW;
    }
}

void RawLabLibRaw::xTransInterpolate() {
    if (!xTrans_) {
        xtrans_interpolate(3);
        return;
    }
    auto& run = *xTrans_;
    run.ran = true;

    const int width = imgdata.sizes.width;
    const int height = imgdata.sizes.height;
    uint8_t xtransPat[6][6]{};
    bool badColor = (imgdata.idata.colors != 3 || imgdata.idata.filters != 9);
    for (int r = 0; r < 6 && !badColor; ++r) {
        for (int c = 0; c < 6; ++c) {
            const int fc = fcol(r, c);
            if (fc < 0 || fc > 2) {
                badColor = true;
                break;
            }
            xtransPat[r][c] = static_cast<uint8_t>(fc);
        }
    }

    // 统一总兜底：排列无法识别、尺寸过小、内存不足或内部异常（取消除外），整张回退到原版 Markesteijn 并记录原因。
    if (badColor || !xtrans::isRecognizedCanonicalXTrans(xtransPat)) {
        run.fallbackReason = XTransFallbackReason::UnrecognizedPattern;
        xtrans_interpolate(3);
        return;
    }
    if (width < xtrans::kMinXTransAlignedDim || height < xtrans::kMinXTransAlignedDim) {
        run.fallbackReason = XTransFallbackReason::ImageTooSmall;
        xtrans_interpolate(3);
        return;
    }

    float channelSat[3]{1.0f, 1.0f, 1.0f};
    const float p0 = imgdata.color.pre_mul[0];
    const float p1 = imgdata.color.pre_mul[1];
    const float p2 = imgdata.color.pre_mul[2];
    const float pMax = std::max({p0, p1, p2});
    if (std::isfinite(pMax) && pMax > 0.0f) {
        if (std::isfinite(p0) && p0 > 0.0f) channelSat[0] = std::clamp(p0 / pMax, 0.05f, 1.0f);
        if (std::isfinite(p1) && p1 > 0.0f) channelSat[1] = std::clamp(p1 / pMax, 0.05f, 1.0f);
        if (std::isfinite(p2) && p2 > 0.0f) channelSat[2] = std::clamp(p2 / pMax, 0.05f, 1.0f);
    }

    xtrans::XTransRadialCaModel effectiveModel = run.caModel;
    if (run.caFixedGreenScale > 1e-4f) {
        effectiveModel.noiseSigmaG *= (channelSat[1] / run.caFixedGreenScale);
    }
    if (run.replacementBlend > 0.0f) {
        // AI 降噪替换马赛克已经去除散粒噪声，按残余混合比例缩小门控噪声并保留极小底噪下限，避免二次抹平细节。
        constexpr float kMinDenoisedSigmaG = 1.5e-4f;
        const float residualScale = 1.0f - std::clamp(run.replacementBlend, 0.0f, 1.0f);
        effectiveModel.noiseSigmaG = std::min(
            effectiveModel.noiseSigmaG,
            std::max(kMinDenoisedSigmaG, effectiveModel.noiseSigmaG * residualScale));
    }
    run.effectiveNoiseSigmaG = effectiveModel.noiseSigmaG;

    try {
        xtrans::demosaicXTransAlignedIntoImage(
            imgdata.image, width, height, xtransPat, effectiveModel, channelSat,
            [this](int step, int steps) { reportProgress(step, steps); });
        run.applied = true;
        run.fallbackReason = XTransFallbackReason::None;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const LibRaw_exceptions& ex) {
        if (ex == LIBRAW_EXCEPTION_CANCELLED_BY_CALLBACK) throw;
        run.applied = false;
        run.fallbackReason = XTransFallbackReason::InternalError;
        xtrans_interpolate(3);
    } catch (const std::bad_alloc&) {
        run.applied = false;
        run.fallbackReason = XTransFallbackReason::OutOfMemory;
        xtrans_interpolate(3);
    } catch (...) {
        run.applied = false;
        run.fallbackReason = XTransFallbackReason::InternalError;
        xtrans_interpolate(3);
    }
}

bool RAWProcessor::Impl::xTransAlignedDemosaicApplies(
    const RAWProcessOptions& options,
    bool effectiveHalfSize,
    bool fastAhdDemosaic
) const noexcept {
    if (options.xTransDemosaic != XTransDemosaicMethod::AlignedFreqLslc ||
        effectiveHalfSize || fastAhdDemosaic || !xTransSource_ || fujiRotate_ || sdkStage3_) {
        return false;
    }
    const auto& rawSizes = rawProcessor_->imgdata.rawdata.sizes;
    const auto& sizes = rawSizes.raw_width > 0 ? rawSizes : rawProcessor_->imgdata.sizes;
    const bool nonSquarePixel = std::isfinite(sizes.pixel_aspect) &&
        sizes.pixel_aspect > 0.0 && std::abs(sizes.pixel_aspect - 1.0) > 0.005;
    return !nonSquarePixel;
}

uint64_t RAWProcessor::Impl::estimateDemosaicAdmissionBytes(
    const RAWProcessOptions& options,
    uint64_t decW,
    uint64_t decH,
    bool effectiveHalfSize,
    bool fullResSingleDemosaic
) const noexcept {
    if (!effectiveHalfSize && !fullResSingleDemosaic && xTransAlignedDemosaicApplies(options, false, false)) {
        const uint64_t imageBytes = sdrFrameBytes(decW, decH, 8ull);
        const uint64_t workBytes = xtrans::estimateXTransAlignedDemosaicWorkBytes(
            static_cast<int>(decW), static_cast<int>(decH));
        if (imageBytes > std::numeric_limits<uint64_t>::max() - workBytes) {
            return std::numeric_limits<uint64_t>::max();
        }
        return imageBytes + workBytes;
    }
    const uint64_t demosaicBpp =
        (dualDemosaicApplies(options.bayerDemosaic) && !effectiveHalfSize && !fullResSingleDemosaic) ? 24ull : 16ull;
    return sdrFrameBytes(decW, decH, demosaicBpp);
}

void RAWProcessor::Impl::prepareXTransDemosaicRun(
    const RAWProcessOptions& options,
    bool halfSize,
    bool fastAhdDemosaic,
    XTransDemosaicRun& outRun,
    bool& outEnableCallback
) {
    outRun = {};
    outEnableCallback = xTransAlignedDemosaicApplies(options, halfSize, fastAhdDemosaic);
    if (!outEnableCallback) return;

    if (cachedXTransCaReady_) {
        outRun.caModel = cachedXTransCa_;
        outRun.caFixedGreenScale = cachedXTransCaGreenScale_;
        outRun.reusedCa = true;
        return;
    }

    // 在 dcraw_process() 恢复 imgdata.{sizes,idata,color} 之前只读 rawdata.* 原始快照，避免半尺寸预览后残留的 filters=0 冲掉排列与估计。
    const auto& rawdata = rawProcessor_->imgdata.rawdata;
    const auto& sizes = rawdata.sizes;
    const auto& iparams = rawdata.iparams;
    const auto& rcol = rawdata.color;
    const int fullW = width_ > 0 ? width_ : sizes.width;
    const int fullH = height_ > 0 ? height_ : sizes.height;
    xtrans::XTransRawMosaicView view;
    if (rawdata.raw_image && fullW > 0 && fullH > 0 &&
        iparams.colors == 3 && iparams.filters == 9 &&
        sizes.raw_pitch % sizeof(uint16_t) == 0 &&
        sizes.raw_pitch / sizeof(uint16_t) >= sizes.raw_width &&
        uint64_t(sizes.left_margin) + uint64_t(fullW) <= sizes.raw_width &&
        uint64_t(sizes.top_margin) + uint64_t(fullH) <= sizes.raw_height &&
        rcol.maximum > 0) {
        view.rawImage = rawdata.raw_image;
        view.rawPitch = sizes.raw_pitch / sizeof(uint16_t);
        view.leftMargin = sizes.left_margin;
        view.topMargin = sizes.top_margin;
        view.width = fullW;
        view.height = fullH;
        view.blackBase = static_cast<int>(rcol.black);
        for (int c = 0; c < 4; ++c) view.cblack[c] = static_cast<int>(rcol.cblack[c]);
        if (rcol.cblack[4] && rcol.cblack[5] &&
            uint64_t(rcol.cblack[4]) * rcol.cblack[5] <= LIBRAW_CBLACK_SIZE - 6) {
            view.cblackRows = rcol.cblack[4];
            view.cblackCols = rcol.cblack[5];
            view.cblackGrid = rcol.cblack + 6;
        }
        view.whiteMax = static_cast<int>(rcol.maximum);

        bool patternOk = true;
        for (int r = 0; r < 6 && patternOk; ++r) {
            for (int c = 0; c < 6; ++c) {
                const int fc = static_cast<int>(iparams.xtrans[(r + 6) % 6][(c + 6) % 6]);
                if (fc < 0 || fc > 2) { patternOk = false; break; }
                view.xtrans[r][c] = static_cast<uint8_t>(fc);
            }
        }

        // 固定采用文件原始相机白平衡（缺失时用 pre_mul 或等权 1.0），与当前渲染所选白平衡/AI/裁切严格无关。
        float mul[3]{1.0f, 1.0f, 1.0f};
        const bool hasCamMul = std::isfinite(rcol.cam_mul[0]) && std::isfinite(rcol.cam_mul[1]) &&
                               std::isfinite(rcol.cam_mul[2]) && rcol.cam_mul[0] > 0.0f &&
                               rcol.cam_mul[1] > 0.0f && rcol.cam_mul[2] > 0.0f;
        const bool hasPreMul = std::isfinite(rcol.pre_mul[0]) && std::isfinite(rcol.pre_mul[1]) &&
                               std::isfinite(rcol.pre_mul[2]) && rcol.pre_mul[0] > 0.0f &&
                               rcol.pre_mul[1] > 0.0f && rcol.pre_mul[2] > 0.0f;
        for (int c = 0; c < 3; ++c) {
            mul[c] = hasCamMul ? rcol.cam_mul[c] : (hasPreMul ? rcol.pre_mul[c] : 1.0f);
        }
        const float maxMul = std::max({mul[0], mul[1], mul[2]});
        for (int c = 0; c < 3; ++c) view.fixedScale[c] = std::clamp(mul[c] / maxMul, 0.05f, 1.0f);

        if (patternOk && xtrans::isRecognizedCanonicalXTrans(view.xtrans)) {
            try {
                const auto t0 = std::chrono::steady_clock::now();
                xtrans::XTransRadialCaModel estimated = xtrans::estimateXTransRadialCaFromRaw(view);
                const auto t1 = std::chrono::steady_clock::now();
                estimated.estimateMs =
                    static_cast<float>(std::chrono::duration<double, std::milli>(t1 - t0).count());
                cachedXTransCa_ = estimated;
                cachedXTransCaGreenScale_ = view.fixedScale[1];
                cachedXTransCaReady_ = true;
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc&) {
                outRun = {};
                outRun.ran = true;
                outRun.applied = false;
                outRun.fallbackReason = XTransFallbackReason::OutOfMemory;
                outEnableCallback = false;
                return;
            } catch (...) {
                outRun = {};
                outRun.ran = true;
                outRun.applied = false;
                outRun.fallbackReason = XTransFallbackReason::InternalError;
                outEnableCallback = false;
                return;
            }
        }
    }

    outRun.caModel = cachedXTransCa_;
    outRun.caFixedGreenScale = cachedXTransCaGreenScale_;
    outRun.reusedCa = false;
}

void RAWProcessor::Impl::reportXTransDemosaic(const RAWProcessOptions& options) noexcept {
    auto& rep = lastXTransDemosaic_;
    rep = {};
    rep.requested = (options.xTransDemosaic == XTransDemosaicMethod::AlignedFreqLslc);
    if (!lastXTransRun_.ran) return;

    rep.applied = lastXTransRun_.applied;
    rep.reusedCaEstimate = lastXTransRun_.reusedCa;
    rep.fallbackReason = lastXTransRun_.fallbackReason;
    const auto& m = lastXTransRun_.caModel;
    rep.noiseSigmaG = lastXTransRun_.effectiveNoiseSigmaG > 0.0f ? lastXTransRun_.effectiveNoiseSigmaG : m.noiseSigmaG;
    rep.caEstimateMs = lastXTransRun_.reusedCa ? 0.0f : m.estimateMs;
    rep.redInliers = m.redInliers;
    rep.blueInliers = m.blueInliers;
    rep.redZoneBefore = m.redZoneBefore;
    rep.redZoneAfter = m.redZoneAfter;
    rep.redZoneCount = m.redZoneCount;
    rep.blueZoneBefore = m.blueZoneBefore;
    rep.blueZoneAfter = m.blueZoneAfter;
    rep.blueZoneCount = m.blueZoneCount;
    rep.redInlierWeightFrac = m.redInlierWeightFrac;
    rep.blueInlierWeightFrac = m.blueInlierWeightFrac;
    rep.redSplitDiff071 = m.redSplitDiff071;
    rep.redSplitDiff100 = m.redSplitDiff100;
    rep.blueSplitDiff071 = m.blueSplitDiff071;
    rep.blueSplitDiff100 = m.blueSplitDiff100;
    rep.redRejectedBySplit = m.redRejectedBySplit;
    rep.blueRejectedBySplit = m.blueRejectedBySplit;
    if (lastXTransRun_.applied) {
        rep.redCaApplied = m.redApplied;
        rep.blueCaApplied = m.blueApplied;
        rep.redA1 = m.redApplied ? m.redA1 : 0.0f;
        rep.redA3 = m.redApplied ? m.redA3 : 0.0f;
        rep.redA5 = m.redApplied ? m.redA5 : 0.0f;
        rep.redMaxRho = m.redApplied ? m.redMaxRho : 0.0f;
        rep.blueA1 = m.blueApplied ? m.blueA1 : 0.0f;
        rep.blueA3 = m.blueApplied ? m.blueA3 : 0.0f;
        rep.blueA5 = m.blueApplied ? m.blueA5 : 0.0f;
        rep.blueMaxRho = m.blueApplied ? m.blueMaxRho : 0.0f;
    }
}

RAWXTransDemosaicReport RAWProcessor::Impl::getXTransDemosaicReport() const {
    return lastXTransDemosaic_;
}

} // namespace sony2fuji
