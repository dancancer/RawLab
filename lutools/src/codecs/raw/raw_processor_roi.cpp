#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "sony2fuji/color_converter.h"
#include "base/cpu_executor.h"
#include "base/demosaic_counter.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace sony2fuji {

namespace {
constexpr int kHighlightBlockSize = 128;

struct BlockRect {
    int bx0, by0, bx1, by1;
    int area() const { return (bx1 - bx0) * (by1 - by0); }
};

struct PixelROI {
    int coreLeft, coreTop, coreRight, coreBottom;
    int roiLeft, roiTop, roiW, roiH;
    bool fullFrame;
};

struct RoiParamsGuard {
    LibRaw& raw;
    std::array<unsigned, 4> cropbox;
    std::array<float, 4> userMul;
    int halfSize;
    int fbdd;
    int userQual;
    int useCameraWb;
    int useAutoWb;
    ~RoiParamsGuard() {
        raw.free_image();
        auto& p = raw.imgdata.params;
        std::copy_n(cropbox.data(), 4, p.cropbox);
        std::copy_n(userMul.data(), 4, p.user_mul);
        p.half_size = halfSize;
        p.fbdd_noiserd = fbdd;
        p.user_qual = userQual;
        p.use_camera_wb = useCameraWb;
        p.use_auto_wb = useAutoWb;
    }
};

void mapSensorOriented(int sy, int sx, int sensorW, int sensorH, int flip, int& ox, int& oy) {
    oy = (flip & 2) ? (sensorH - 1 - sy) : sy;
    ox = (flip & 1) ? (sensorW - 1 - sx) : sx;
    if (flip & 4) std::swap(oy, ox);
}

std::vector<BlockRect> findActiveHighlightBlocks(
    const libraw_data_t& rawData,
    const RAWBayerSource& bayerMetadata,
    const std::array<float, 3>& lastDemosaicWbUsed,
    const ImageData& hdrOutput,
    int sensorW,
    int sensorH,
    float safetyScale,
    detail::BayerHighlightProtectionStats& outStats
) {
    const uint16_t* rawImage = rawData.rawdata.raw_image;
    const size_t pitch = rawData.sizes.raw_pitch / sizeof(uint16_t);
    const int leftMargin = rawData.sizes.left_margin;
    const int topMargin = rawData.sizes.top_margin;
    const int flip = rawData.sizes.flip;
    const int blockCols = (sensorW + kHighlightBlockSize - 1) / kHighlightBlockSize;
    const int blockRows = (sensorH + kHighlightBlockSize - 1) / kHighlightBlockSize;
    outStats.totalBlocks = size_t(blockCols) * size_t(blockRows);
    std::vector<uint8_t> active(outStats.totalBlocks, 0);

    CpuExecutor::parallelForRanges(static_cast<size_t>(blockRows), 1, [&](size_t firstBy, size_t lastBy) {
        for (size_t by = firstBy; by < lastBy; ++by) {
            const int y0 = int(by) * kHighlightBlockSize;
            const int y1 = std::min(sensorH, y0 + kHighlightBlockSize);
            const int scanY0 = std::max(0, y0 - 8);
            const int scanY1 = std::min(sensorH, y1 + 8);
            for (int bx = 0; bx < blockCols; ++bx) {
                const int x0 = bx * kHighlightBlockSize;
                const int x1 = std::min(sensorW, x0 + kHighlightBlockSize);
                const int scanX0 = std::max(0, x0 - 8);
                const int scanX1 = std::min(sensorW, x1 + 8);
                bool hit = false;
                for (int sy = scanY0; sy < scanY1 && !hit; ++sy) {
                    const uint16_t* rawRow = rawImage + (size_t(sy) + topMargin) * pitch + leftMargin;
                    const int rowPatBase = (sy % 2) * 2;
                    for (int sx = scanX0; sx < scanX1; ++sx) {
                        const int pat = bayerMetadata.pattern[rowPatBase + (sx % 2)];
                        const int ch3 = (pat == 3) ? 1 : pat;
                        const float bound = std::max(0.0f, float(rawRow[sx]) - bayerMetadata.black[pat]) *
                            lastDemosaicWbUsed[ch3] * safetyScale;
                        if (bound > 0.5f) {
                            hit = true;
                            break;
                        }
                    }
                }
                if (!hit) {
                    for (int sy = y0; sy < y1 && !hit; ++sy) {
                        for (int sx = x0; sx < x1; ++sx) {
                            int ox = 0, oy = 0;
                            mapSensorOriented(sy, sx, sensorW, sensorH, flip, ox, oy);
                            const auto& px = hdrOutput.at(ox, oy);
                            if (std::max({px.r, px.g, px.b}) > 1.0f) {
                                hit = true;
                                break;
                            }
                        }
                    }
                }
                if (hit) {
                    active[by * size_t(blockCols) + size_t(bx)] = 1;
                }
            }
        }
    });

    std::vector<BlockRect> rois;
    for (int by = 0; by < blockRows; ++by) {
        for (int bx = 0; bx < blockCols; ++bx) {
            if (active[size_t(by) * size_t(blockCols) + size_t(bx)]) {
                ++outStats.activeBlocks;
                rois.push_back({bx, by, bx + 1, by + 1});
            }
        }
    }
    return rois;
}

std::vector<PixelROI> buildHighlightPixelRois(
    std::vector<BlockRect>& rois,
    const RAWProcessOptions& options,
    int sensorW,
    int sensorH,
    uint64_t& totalRoiPixels
) {
    // Coalesce adjacent/nearby active blocks without over-expanding across distant corners.
    bool merged = true;
    while (merged && rois.size() > 1) {
        merged = false;
        for (size_t i = 0; i < rois.size() && !merged; ++i) {
            for (size_t j = i + 1; j < rois.size(); ++j) {
                const BlockRect u{
                    std::min(rois[i].bx0, rois[j].bx0),
                    std::min(rois[i].by0, rois[j].by0),
                    std::max(rois[i].bx1, rois[j].bx1),
                    std::max(rois[i].by1, rois[j].by1)
                };
                if (u.area() <= rois[i].area() + rois[j].area() + 2) {
                    rois[i] = u;
                    rois.erase(rois.begin() + ptrdiff_t(j));
                    merged = true;
                    break;
                }
            }
        }
    }

    std::vector<PixelROI> pixelRois;
    totalRoiPixels = 0;
    const uint64_t fullPixels = uint64_t(sensorW) * uint64_t(sensorH);
    const bool forceFullFrame = (sensorW < 32 || sensorH < 32 ||
        (options.lensCorrection.active() && (options.lensCorrection.distortion || options.lensCorrection.tca)));

    if (!forceFullFrame) {
        for (const auto& br : rois) {
            const int coreLeft = br.bx0 * kHighlightBlockSize;
            const int coreTop = br.by0 * kHighlightBlockSize;
            const int coreRight = std::min(sensorW, br.bx1 * kHighlightBlockSize);
            const int coreBottom = std::min(sensorH, br.by1 * kHighlightBlockSize);
            int roiLeft = std::max(0, (coreLeft - 32) & ~1);
            int roiTop = std::max(0, (coreTop - 32) & ~1);
            int roiRight = std::min(sensorW, (coreRight + 32 + 1) & ~1);
            int roiBottom = std::min(sensorH, (coreBottom + 32 + 1) & ~1);
            if (roiRight - roiLeft < 16) {
                roiRight = std::min(sensorW, roiLeft + 16);
                if (roiRight - roiLeft < 16) roiLeft = std::max(0, (roiRight - 16) & ~1);
            }
            if (roiBottom - roiTop < 16) {
                roiBottom = std::min(sensorH, roiTop + 16);
                if (roiBottom - roiTop < 16) roiTop = std::max(0, (roiBottom - 16) & ~1);
            }
            const int roiW = roiRight - roiLeft;
            const int roiH = roiBottom - roiTop;
            const bool isFull = (roiLeft == 0 && roiTop == 0 && roiW == sensorW && roiH == sensorH);
            totalRoiPixels += uint64_t(roiW) * uint64_t(roiH);
            pixelRois.push_back({coreLeft, coreTop, coreRight, coreBottom, roiLeft, roiTop, roiW, roiH, isFull});
        }
    }
    if (forceFullFrame || (totalRoiPixels * 100 >= fullPixels * 65 && pixelRois.size() > 1) ||
        totalRoiPixels >= fullPixels) {
        pixelRois.clear();
        pixelRois.push_back({0, 0, sensorW, sensorH, 0, 0, sensorW, sensorH, true});
        totalRoiPixels = fullPixels;
    }
    return pixelRois;
}

void blendHighlightRoiIntoOutput(
    const libraw_data_t& data,
    const PixelROI& roi,
    const std::optional<LensCorrectionTransform>& lensTransform,
    const float (*cameraMatrix)[4],
    const ColorConverter::Matrix3x3& targetMatrix,
    float gain,
    int sensorW,
    int sensorH,
    int flip,
    ImageData& hdrOutput
) {
    const float green = data.color.pre_mul[1];
    const float scale = 1.0f / (65535.0f * green);
    const int coreW = roi.coreRight - roi.coreLeft;
    const int coreH = roi.coreBottom - roi.coreTop;
    const bool hasLensGeom = lensTransform && lensTransform->hasGeometry();
    const bool hasLensVig = lensTransform && lensTransform->report().appliedVignetting;

    parallelRowRanges(coreH, coreW, [&](int firstRelRow, int lastRelRow) {
        std::vector<float> coords;
        if (hasLensGeom) coords.resize(size_t(coreW) * 6);
        for (int relY = firstRelRow; relY < lastRelRow; ++relY) {
            const int sy = roi.coreTop + relY;
            if (hasLensGeom) {
                lensTransform->map(roi.coreLeft, sy, coreW, 1, coords.data());
            }
            for (int relX = 0; relX < coreW; ++relX) {
                const int sx = roi.coreLeft + relX;
                float camera[3]{};
                float lensGains[3] = {1.0f, 1.0f, 1.0f};
                if (hasLensVig) {
                    const float* cPtr = hasLensGeom ? (coords.data() + size_t(relX) * 6) : nullptr;
                    lensGains[0] = lensTransform->gainAt(cPtr ? cPtr[0] : float(sx), cPtr ? cPtr[1] : float(sy));
                    lensGains[1] = lensTransform->report().appliedTCA ? lensTransform->gainAt(cPtr[2], cPtr[3]) : lensGains[0];
                    lensGains[2] = lensTransform->report().appliedTCA ? lensTransform->gainAt(cPtr[4], cPtr[5]) : lensGains[0];
                }
                if (hasLensGeom) {
                    const float* cPtr = coords.data() + size_t(relX) * 6;
                    for (int c = 0; c < 3; ++c) {
                        camera[c] = sampleCameraChannel(&data.image[0][0], roi.roiW, roi.roiH, c,
                            cPtr[c * 2] - float(roi.roiLeft), cPtr[c * 2 + 1] - float(roi.roiTop)) * lensGains[c];
                    }
                } else {
                    const auto& rawPx = data.image[size_t(sy - roi.roiTop) * size_t(roi.roiW) + size_t(sx - roi.roiLeft)];
                    for (int c = 0; c < 3; ++c) {
                        camera[c] = float(rawPx[c]) * lensGains[c];
                    }
                }
                float rgb[3]{};
                for (int dst = 0; dst < 3; ++dst) {
                    for (int c = 0; c < 3; ++c) {
                        rgb[dst] += cameraMatrix[dst][c] * camera[c] * scale;
                    }
                }
                const RGB srgbOriginal(rgb[0] * gain, rgb[1] * gain, rgb[2] * gain);
                const RGB original = ColorConverter::applyMatrix(srgbOriginal, targetMatrix);
                int ox = 0, oy = 0;
                mapSensorOriented(sy, sx, sensorW, sensorH, flip, ox, oy);
                auto& pixel = hdrOutput.at(ox, oy);
                const float peak = std::max({original.r, original.g, original.b});
                if (peak >= 1.0f) {
                    pixel = original;
                    continue;
                }
                const float t = std::clamp((peak - 0.5f) * 2.0f, 0.0f, 1.0f);
                float amount = 1.0f - t * t * (3.0f - 2.0f * t);
                const float denoisedPeak = std::max({pixel.r, pixel.g, pixel.b});
                if (denoisedPeak > 1.0f) {
                    amount = std::min(amount, (1.0f - peak) / (denoisedPeak - peak));
                }
                if (amount < 1.0f) {
                    pixel = {
                        original.r + (pixel.r - original.r) * amount,
                        original.g + (pixel.g - original.g) * amount,
                        original.b + (pixel.b - original.b) * amount,
                    };
                }
            }
        }
    });
}
} // namespace

ErrorCode RAWProcessor::Impl::validateAndPrepareRoiMatrix(
    const RAWProcessOptions& options,
    const ImageData& hdrOutput,
    float profileMatrix[3][4],
    float rgbCamMatrix[3][4],
    const float (*&cameraMatrix)[4],
    float& safetyScale,
    float& gain
) const {
    if (!sourceReady_ || !sourceUnpacked_ || !bayerMetadataReady_ || fujiRotate_) {
        return ErrorCode::InvalidFormat;
    }
    const auto& rawData = rawProcessor_->imgdata;
    if (!rawData.rawdata.raw_image) {
        return ErrorCode::InvalidFormat;
    }
    const int sensorW = width_;
    const int sensorH = height_;
    const int flip = rawData.sizes.flip;
    const int expectedOutW = (flip & 4) ? sensorH : sensorW;
    const int expectedOutH = (flip & 4) ? sensorW : sensorH;
    if (hdrOutput.width != expectedOutW || hdrOutput.height != expectedOutH ||
        hdrOutput.pixels.size() != size_t(expectedOutW) * size_t(expectedOutH)) {
        return ErrorCode::InvalidFormat;
    }

    const auto* cameraProfile = options.hdrCameraProfile;
    if (cameraProfile && (!options.outputLinear || !supportsHDRCameraProfile(*cameraProfile))) {
        return ErrorCode::InvalidFormat;
    }
    if (cameraProfile) {
        for (int r = 0; r < 3; ++r) {
            std::copy(cameraProfile->balancedToSrgb[r].begin(),
                      cameraProfile->balancedToSrgb[r].end(),
                      profileMatrix[r]);
        }
        cameraMatrix = profileMatrix;
    } else {
        if (!lastDemosaicMatrixValid_) return ErrorCode::InvalidFormat;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                rgbCamMatrix[r][c] = lastDemosaicRgbCam_[r][c];
            }
        }
        cameraMatrix = rgbCamMatrix;
    }

    float matrixMaxRowSum = 0.0f;
    for (int r = 0; r < 3; ++r) {
        const float rowSum = std::abs(cameraMatrix[r][0]) + std::abs(cameraMatrix[r][1]) + std::abs(cameraMatrix[r][2]);
        matrixMaxRowSum = std::max(matrixMaxRowSum, rowSum);
    }

    gain = std::exp2(baselineExposureEV_ + options.exposure) * options.brightness;
    if (!std::isfinite(gain) || gain <= 0.0f) {
        return ErrorCode::InvalidFormat;
    }

    const float minBlack = *std::min_element(bayerMetadata_.black.begin(), bayerMetadata_.black.end());
    const float denom = std::max(1.0f, bayerMetadata_.white - minBlack);
    const float vigBound = (options.lensCorrection.active() && lensReport_.appliedVignetting) ? 4.0f : 1.0f;
    safetyScale = matrixMaxRowSum * 1.35f * vigBound * gain / denom;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::prepareRoiWhiteBalance(
    const RAWProcessOptions& options,
    const HDRCameraProfile* cameraProfile,
    bool& customWB,
    bool& cameraWB,
    float multipliers[4]
) const {
    customWB = options.useCustomWhiteBalance || options.useTemperatureWhiteBalance;
    cameraWB = options.useCameraWhiteBalance && !customWB && !options.useAutoWhiteBalance;
    std::copy_n(options.customWhiteBalance, 4, multipliers);
    if (options.useTemperatureWhiteBalance &&
        (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, multipliers,
            cameraProfile ? &cameraProfile->xyzToCamera : nullptr))) {
        return ErrorCode::InvalidFormat;
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::configureRoiDcrawParams(
    BayerDemosaicMethod bayerDemosaic,
    bool fullFrame,
    int roiLeft,
    int roiTop,
    int roiW,
    int roiH,
    bool cameraWB,
    bool customWB,
    const float multipliers[4]
) {
    const auto& rawData = rawProcessor_->imgdata;
    auto& params = rawProcessor_->imgdata.params;
    if (fullFrame) {
        params.cropbox[0] = 0;
        params.cropbox[1] = 0;
        params.cropbox[2] = std::numeric_limits<unsigned>::max();
        params.cropbox[3] = std::numeric_limits<unsigned>::max();
    } else {
        params.cropbox[0] = static_cast<unsigned>(roiLeft);
        params.cropbox[1] = static_cast<unsigned>(roiTop);
        params.cropbox[2] = static_cast<unsigned>(roiW);
        params.cropbox[3] = static_cast<unsigned>(roiH);
    }
    params.half_size = 0;
    params.fbdd_noiserd = 0;
    params.user_qual = detail::libRawBayerQuality(bayerSource_, fujiRotate_, bayerDemosaic);
    params.use_camera_matrix = 3;
    params.output_color = 0;
    params.output_bps = 16;
    params.no_auto_bright = 1;
    params.no_auto_scale = 0;
    params.adjust_maximum_thr = 0;
    params.highlight = 2;
    params.gamm[0] = params.gamm[1] = 1;
    params.bright = 1;
    params.exp_correc = 0;
    // If camera WB is active without metadata cam_mul, preserve the exact auto-WB multipliers
    // measured during the full-frame pass rather than re-averaging a small ROI.
    const bool preserveMeasuredWb = cameraWB && rawData.rawdata.color.cam_mul[0] <= 0.00001f;
    params.use_camera_wb = (cameraWB && !preserveMeasuredWb) ? 1 : 0;
    params.use_auto_wb = 0;
    if (customWB) {
        for (int c = 0; c < 4; ++c) {
            const float value = c == 3 && multipliers[c] == 0 ? multipliers[1] : multipliers[c];
            if (!std::isfinite(value) || value <= 0) return ErrorCode::InvalidFormat;
            params.user_mul[c] = value;
        }
    } else if (preserveMeasuredWb) {
        params.user_mul[0] = lastDemosaicWbUsed_[0];
        params.user_mul[1] = lastDemosaicWbUsed_[1];
        params.user_mul[2] = lastDemosaicWbUsed_[2];
        params.user_mul[3] = lastDemosaicWbUsed_[1];
    } else {
        std::fill_n(params.user_mul, 4, 0.0f);
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::decodeRoiWindow(DualDemosaicRun* dualRun) {
    DualDemosaicScope dualScope(*rawProcessor_, dualRun);
    recordDemosaicExecution();
    const int processed = rawProcessor_->dcraw_process();
    if (processed == LIBRAW_SUCCESS) return ErrorCode::Success;
    invalidateState();
    if (processed == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
    if (processed == LIBRAW_UNSUFFICIENT_MEMORY || processed == LIBRAW_MEMPOOL_OVERFLOW)
        return ErrorCode::OutOfMemory;
    return ErrorCode::ProcessingError;
}

ErrorCode RAWProcessor::Impl::prepareRoiDualDemosaic(
    BayerDemosaicMethod bayerDemosaic,
    int sensorW,
    int sensorH,
    bool hasWindowRoi,
    bool cameraWB,
    bool customWB,
    const float multipliers[4],
    const std::function<void(uint64_t)>& admitBytes,
    DualNoiseKey& dualKey,
    DualDemosaicRun& dualTemplate
) {
    // v4 双去马赛克的噪声参数属于整张照片：ROI 窗口复用整幅 VNG 结果上估计的参数，噪声参数与权重与整幅解码
    // 逐位一致；AAHD 本身按窗口取通道极值限幅（third_party/libraw/README.md 的 Parallel AAHD），这部分沿用已有的
    // 逐窗口行为。同一白平衡请求还没有参数时，先跑一次整幅 VNG（只估计参数，不跑 AAHD 与混合）。
    // 目前只有这里（applyCameraAIHighlightProtectionROI）会对 v4 做 ROI 解码；相机 HDR 用版本 1 的去马赛克，走不到。
    const ErrorCode configured = configureRoiDcrawParams(
        bayerDemosaic, true, 0, 0, sensorW, sensorH, cameraWB, customWB, multipliers);
    if (configured != ErrorCode::Success) return configured;
    dualKey = dualNoiseKey();
    if (!useCachedDualNoise(dualKey, dualTemplate) && hasWindowRoi) {
        const uint64_t fullPixels = uint64_t(sensorW) * uint64_t(sensorH);
        if (admitBytes) admitBytes(fullPixels * 16);
        DualDemosaicRun estimate;
        estimate.paramsOnly = true;
        const ErrorCode estimated = decodeRoiWindow(&estimate);
        if (estimated != ErrorCode::Success) return estimated;
        rawProcessor_->free_image();
        // LibRaw 的分派把这张照片交给 VNG（多于三色或排列异常）时没有参数可估：记成不可用（权重 1），
        // 各窗口同样走 VNG，不当作错误。
        rememberDualNoise(dualKey, estimate.estimated ? estimate.params : dual_demosaic::NoiseParams{});
        useCachedDualNoise(dualKey, dualTemplate);
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::applyCameraAIHighlightProtectionROI(
    const RAWProcessOptions& options,
    ImageData& hdrOutput,
    const std::function<void(uint64_t)>& admitBytes,
    detail::BayerHighlightProtectionStats& outStats
) {
    outStats = {};
    float profileMatrix[3][4]{};
    float rgbCamMatrix[3][4]{};
    const float (*cameraMatrix)[4] = nullptr;
    float safetyScale = 0.0f;
    float gain = 0.0f;
    const ErrorCode prepStatus = validateAndPrepareRoiMatrix(
        options, hdrOutput, profileMatrix, rgbCamMatrix, cameraMatrix, safetyScale, gain);
    if (prepStatus != ErrorCode::Success) return prepStatus;

    const int sensorW = width_;
    const int sensorH = height_;
    const auto& rawData = rawProcessor_->imgdata;
    const int flip = rawData.sizes.flip;

    std::vector<BlockRect> rois = findActiveHighlightBlocks(
        rawData, bayerMetadata_, lastDemosaicWbUsed_, hdrOutput, sensorW, sensorH, safetyScale, outStats);
    if (rois.empty()) return ErrorCode::Success;

    uint64_t totalRoiPixels = 0;
    const std::vector<PixelROI> pixelRois = buildHighlightPixelRois(rois, options, sensorW, sensorH, totalRoiPixels);

    bool customWB = false, cameraWB = false;
    float multipliers[4]{};
    const ErrorCode wbStatus = prepareRoiWhiteBalance(
        options, options.hdrCameraProfile, customWB, cameraWB, multipliers);
    if (wbStatus != ErrorCode::Success) return wbStatus;

    RawCancellationScope cancellationScope(*rawProcessor_);
    auto& params = rawProcessor_->imgdata.params;
    const std::array<unsigned, 4> savedCropbox{params.cropbox[0], params.cropbox[1], params.cropbox[2], params.cropbox[3]};
    const std::array<float, 4> savedUserMul{params.user_mul[0], params.user_mul[1], params.user_mul[2], params.user_mul[3]};
    RoiParamsGuard roiGuard{
        *rawProcessor_, savedCropbox, savedUserMul,
        params.half_size, params.fbdd_noiserd, params.user_qual, params.use_camera_wb, params.use_auto_wb
    };

    const ErrorCode idResult = ensureIdentificationMode(cameraWB, false);
    if (idResult != ErrorCode::Success) return idResult;

    std::optional<LensCorrectionTransform> lensTransform;
    if (options.lensCorrection.active()) {
        lensTransform.emplace(options.lensDatabase, lensMetadata(*rawProcessor_, sdkStage3_),
            options.lensCorrection, sensorW, sensorH, 3);
    }

    const ColorSpace targetSpace = options.outputAdobe ? ColorSpace::AdobeRGB :
        (options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
    const auto targetMatrix = ColorConverter::getConversionMatrix(ColorSpace::sRGB, targetSpace);
    outStats.ranReference = true;
    outStats.roiPixels = totalRoiPixels;

    const bool dual = dualDemosaicApplies(options.bayerDemosaic);
    DualNoiseKey dualKey;
    DualDemosaicRun dualTemplate;
    if (dual) {
        const bool hasWindowRoi = std::any_of(pixelRois.begin(), pixelRois.end(),
            [](const PixelROI& roi) { return !roi.fullFrame; });
        const ErrorCode dualStatus = prepareRoiDualDemosaic(
            options.bayerDemosaic, sensorW, sensorH, hasWindowRoi, cameraWB, customWB, multipliers,
            admitBytes, dualKey, dualTemplate);
        if (dualStatus != ErrorCode::Success) return dualStatus;
    }

    for (const auto& roi : pixelRois) {
        if (admitBytes) {
            // 双去马赛克多存一份插值前图像（8 字节/像素）。
            admitBytes(uint64_t(roi.roiW) * uint64_t(roi.roiH) * (dual ? 24 : 16));
        }
        const ErrorCode configured = configureRoiDcrawParams(
            options.bayerDemosaic, roi.fullFrame, roi.roiLeft, roi.roiTop, roi.roiW, roi.roiH,
            cameraWB, customWB, multipliers);
        if (configured != ErrorCode::Success) return configured;
        DualDemosaicRun dualRun = dualTemplate;
        dualRun.fullFrame = roi.fullFrame;
        const ErrorCode decoded = decodeRoiWindow(dual ? &dualRun : nullptr);
        if (decoded != ErrorCode::Success) return decoded;
        if (dualRun.estimated) rememberDualNoise(dualKey, dualRun.params);
        const auto& data = rawProcessor_->imgdata;
        if (data.idata.colors != 3 || !data.image || !data.color.maximum ||
            data.sizes.iwidth != roi.roiW || data.sizes.iheight != roi.roiH) {
            rawProcessor_->free_image();
            return ErrorCode::ProcessingError;
        }
        const float green = data.color.pre_mul[1];
        if (!std::isfinite(green) || green <= 0.0f) {
            rawProcessor_->free_image();
            return ErrorCode::ProcessingError;
        }
        blendHighlightRoiIntoOutput(
            data, roi, lensTransform, cameraMatrix, targetMatrix, gain, sensorW, sensorH, flip, hdrOutput);
        rawProcessor_->free_image();
    }
    return ErrorCode::Success;
}

} // namespace sony2fuji
