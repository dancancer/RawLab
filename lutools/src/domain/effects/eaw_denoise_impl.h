#pragma once

namespace eaw {
constexpr int depth=6, support=126, restoreBorder=12, centerSize=512;
constexpr float gain=3.5928893089294434f;
constexpr size_t kMaxRetainedPyramidBytes = 128ULL * 1024 * 1024;

constexpr int supportForDepth(int d) noexcept {
    return 2 * ((1 << d) - 1);
}

inline int neededAnalysisDepth(const sony2fuji::WaveletDenoiseOptions& options) noexcept {
    return (options.luma == 0.0f && options.coarse == 0.0f) ? 3 : depth;
}

struct Analysis {
    cv::Vec3f guideSigma{};
    std::array<cv::Vec3f,depth> sigma{};
    std::array<cv::Vec3d,depth> energy{};
};

struct RetainedPyramid {
    bool active = false;
    std::array<cv::Mat, depth> detail;
    cv::Mat coarse;

    static bool fitsBudget(cv::Size size) noexcept {
        if (size.width <= 0 || size.height <= 0) return false;
        const uint64_t pixels = static_cast<uint64_t>(size.width) * static_cast<uint64_t>(size.height);
        const uint64_t bytes = pixels * static_cast<uint64_t>(depth + 1) * sizeof(cv::Vec3f);
        return bytes <= kMaxRetainedPyramidBytes;
    }

    void allocate(cv::Size size) {
        active = true;
        for (int scale = 0; scale < depth; ++scale) {
            detail[scale].create(size, CV_32FC3);
        }
        coarse.create(size, CV_32FC3);
    }
};

struct StagesScratch {
    cv::Mat normalized;
    cv::Mat coarse;
    cv::Mat next;
    cv::Mat detail;
};

cv::Rect expanded(cv::Rect rect, int border, cv::Size bounds) {
    const int x=std::max(0,rect.x-border), y=std::max(0,rect.y-border);
    return {x,y,std::min(bounds.width,rect.x+rect.width+border)-x,
                std::min(bounds.height,rect.y+rect.height+border)-y};
}

cv::Rect localRect(cv::Rect global, cv::Rect origin) {
    return {global.x-origin.x,global.y-origin.y,global.width,global.height};
}

std::vector<cv::Rect> centers(cv::Size size, int tileSize) {
    if (tileSize<=0) throw std::invalid_argument("invalid EAW tile size");
    std::vector<cv::Rect> result;
    for (int y=0;y<size.height;y+=tileSize) for (int x=0;x<size.width;x+=tileSize)
        result.emplace_back(x,y,std::min(tileSize,size.width-x),std::min(tileSize,size.height-y));
    return result;
}

cv::Vec3f patchSigma(const cv::Mat& patch) {
    cv::Vec3f result;
    for (int c=0;c<3;++c) {
        std::vector<float> values;
        values.reserve(patch.total());
        for (int y=0;y<patch.rows;++y) for (int x=0;x<patch.cols;++x)
            values.push_back(patch.at<cv::Vec3f>(y,x)[c]);
        result[c]=mad(std::move(values));
    }
    return result;
}

cv::Vec3f medianSigma(const std::vector<cv::Vec3f>& estimates) {
    cv::Vec3f result;
    for (int c=0;c<3;++c) {
        std::vector<float> values;
        for (const auto& estimate:estimates) values.push_back(estimate[c]);
        result[c]=std::max(1e-6f,quantile(std::move(values)));
    }
    return result;
}

template<class Consume>
cv::Mat stages(const cv::Mat& rgb, const NoiseModel& model, const cv::Vec3f& guideSigma,
               cv::Rect wanted, Consume consume, bool innerParallel = true, StagesScratch* scratch = nullptr,
               int maxDepth = depth) {
    const int activeSupport = supportForDepth(maxDepth);
    cv::Rect region=expanded(wanted,activeSupport,rgb.size());
    StagesScratch localScratch;
    StagesScratch& buf = scratch ? *scratch : localScratch;

    normalizeInto(rgb(region), model, buf.normalized, innerParallel);
    transformOpponent(buf.normalized, buf.coarse, opponent());

    const float decay=std::sqrt(70.f)/16;
    int remaining=activeSupport;
    for (int scale=0;scale<maxDepth;++scale) {
        const int step=1<<scale;
        remaining-=2*step;
        const auto nextRegion=expanded(wanted,remaining,rgb.size());
        const auto offset=localRect(nextRegion,region).tl();
        buf.next.create(nextRegion.size(), CV_32FC3);
        buf.detail.create(nextRegion.size(), CV_32FC3);
        cv::Vec3f inverseVariance;
        for (int c=0;c<3;++c) {
            const float sigma=guideSigma[c]*std::pow(decay,scale);
            inverseVariance[c]=1/(sigma*sigma);
        }

        auto processRows = [&](int firstRow, int lastRow) {
            const float* coarseRows[5];
            for (int y = firstRow; y < lastRow; ++y) {
                const int sy = y + offset.y;
                for (int ky = 0; ky < 5; ++ky) {
                    const int ry = std::clamp(sy + (ky - 2) * step, 0, buf.coarse.rows - 1);
                    coarseRows[ky] = buf.coarse.ptr<float>(ry);
                }
                sony2fuji::eaw_hwy::filterScaleRow(
                    coarseRows,
                    buf.coarse.ptr<float>(sy),
                    buf.next.ptr<float>(y),
                    buf.detail.ptr<float>(y),
                    buf.next.cols,
                    buf.coarse.cols,
                    offset.x,
                    step,
                    inverseVariance.val);
            }
        };

        if (innerParallel) {
            sony2fuji::parallelRowRanges(buf.next.rows, buf.next.cols, processRows);
        } else {
            processRows(0, buf.next.rows);
        }

        consume(scale, buf.detail(localRect(wanted, nextRegion)));
        std::swap(buf.coarse, buf.next);
        region=nextRegion;
    }
    return buf.coarse.clone();
}

std::vector<cv::Rect> selectedPatchRects(const std::vector<Sample>& samples) {
    const int count = std::min(24, static_cast<int>(samples.size()));
    std::vector<cv::Rect> patches;
    patches.reserve(count);
    for (int i = 0; i < count; ++i) {
        const auto& sample = samples[count == 1 ? 0 : static_cast<size_t>(double(i) * (samples.size() - 1) / (count - 1))];
        patches.emplace_back(sample.x, sample.y, 64, 64);
    }
    return patches;
}

cv::Vec3f computeGuideSigmas(const cv::Mat& rgb, const NoiseModel& model, const std::vector<cv::Rect>& patches) {
    std::vector<cv::Vec3f> guides;
    guides.reserve(patches.size());
    for (const auto& r : patches) {
        cv::Mat patch, smooth;
        cv::transform(normalize(rgb(r), model), patch, opponent());
        cv::GaussianBlur(patch, smooth, {}, 3);
        guides.push_back(patchSigma(patch - smooth));
    }
    return medianSigma(guides);
}

Analysis analyze(const cv::Mat& rgb, const NoiseModel& model, const std::vector<Sample>& samples,
                 int tileSize=centerSize, RetainedPyramid* retained=nullptr, int maxDepth=depth) {
    Analysis result;
    maxDepth = std::clamp(maxDepth, 1, depth);
    const auto patches = selectedPatchRects(samples);
    const int count = static_cast<int>(patches.size());
    result.guideSigma = computeGuideSigmas(rgb, model, patches);
    std::array<std::vector<cv::Mat>,depth> measurements;
    for (int scale = 0; scale < maxDepth; ++scale) for (int i=0;i<count;++i) measurements[scale].emplace_back(64,64,CV_32FC3);

    const auto tiles = centers(rgb.size(), tileSize);
    std::vector<std::array<cv::Vec3d, depth>> tileEnergies(tiles.size());

    runParallelTiles(static_cast<int>(tiles.size()), 16, [&](int tileIdx) {
        const cv::Rect& center = tiles[static_cast<size_t>(tileIdx)];
        StagesScratch scratch;
        const cv::Mat coarse = stages(rgb, model, result.guideSigma, center, [&](int scale, const cv::Mat& detail) {
            double energySum[3]{0.0, 0.0, 0.0};
            for (int y = 0; y < detail.rows; ++y) {
                double rowE[3]{};
                sony2fuji::eaw_hwy::sumEnergy(detail.ptr<float>(y), static_cast<size_t>(detail.cols), rowE);
                energySum[0] += rowE[0];
                energySum[1] += rowE[1];
                energySum[2] += rowE[2];
            }
            for (int c = 0; c < 3; ++c) {
                tileEnergies[static_cast<size_t>(tileIdx)][scale][c] = energySum[c];
            }
            for (int i = 0; i < count; ++i) {
                const auto intersection = center & patches[i];
                if (!intersection.empty()) {
                    detail(localRect(intersection, center)).copyTo(
                        measurements[scale][i](localRect(intersection, patches[i])));
                }
            }
            if (retained && retained->active) {
                detail.copyTo(retained->detail[scale](center));
            }
        }, false, &scratch, maxDepth);

        if (retained && retained->active) {
            coarse.copyTo(retained->coarse(center));
        }
    });

    for (size_t t = 0; t < tiles.size(); ++t) {
        for (int scale = 0; scale < maxDepth; ++scale) {
            result.energy[scale] += tileEnergies[t][scale];
        }
    }
    for (int scale=0;scale<maxDepth;++scale) {
        std::vector<cv::Vec3f> estimates;
        for (const auto& patch:measurements[scale]) estimates.push_back(patchSigma(patch));
        result.sigma[scale]=medianSigma(estimates);
        result.energy[scale]/=static_cast<double>(rgb.total());
    }
    return result;
}

float noiseScale(const NoiseModel& model) {
    float relative=0;
    for (int c=0;c<3;++c) relative=std::max(relative,std::sqrt(model.a[c]*.18f+model.b[c])/.18f);
    return std::clamp((relative-.02f)/.02f,0.f,1.f);
}

cv::Mat filter(const cv::Mat& rgb, const NoiseModel& model, const Analysis& analysis,
               const sony2fuji::WaveletDenoiseOptions& options, float scaleStrength,
               int tileSize=centerSize, const RetainedPyramid* retained=nullptr) {
    std::array<cv::Vec3f,depth> thresholds;
    for (int scale=0;scale<depth;++scale) for (int c=0;c<3;++c) {
        const int level=scale+1;
        const float strength=c==0 ? options.luma*.02f*(level==3 || level==4 ? 2.f : 1.f) :
            options.chroma*.025f*(level>=4 ? options.coarse*.01f : 1.f);
        if (strength == 0.0f) { thresholds[scale][c] = 0.0f; continue; }
        const float variance=analysis.sigma[scale][c]*analysis.sigma[scale][c];
        const float threshold=strength*scaleStrength*variance/
            std::sqrt(std::max(analysis.energy[scale][c]-variance,.05*variance));
        const float bandGain=c==0 ? gain : gain*0.2783275280746028f*(scale==0 || scale>=4 ? gain : 1.f);
        thresholds[scale][c]=threshold*bandGain;
    }
    cv::Mat output(rgb.size(),rgb.type());
    const int effTileSize = (!retained || !retained->active) && tileSize == centerSize && rgb.total() >= 2000000u
        ? 1024 : tileSize;
    const auto tiles = centers(rgb.size(), effTileSize);
    runParallelTiles(static_cast<int>(tiles.size()), 16, [&](int tileIdx) {
        const cv::Rect& center = tiles[static_cast<size_t>(tileIdx)];
        const auto restoredRegion=expanded(center,restoreBorder,rgb.size());
        cv::Mat filtered=cv::Mat::zeros(restoredRegion.size(),CV_32FC3);
        if (retained && retained->active) {
            for (int scale = 0; scale < depth; ++scale) {
                const cv::Mat detailView = retained->detail[scale](restoredRegion);
                for (int y = 0; y < detailView.rows; ++y) {
                    sony2fuji::eaw_hwy::accumulateThresholded(
                        detailView.ptr<float>(y),
                        filtered.ptr<float>(y),
                        static_cast<size_t>(detailView.cols),
                        thresholds[scale].val);
                }
            }
            filtered += retained->coarse(restoredRegion);
            cv::Mat restored = rgb(restoredRegion).clone();
            restore(restored, std::move(filtered), model, options.processingVersion);
            restored(localRect(center, restoredRegion)).copyTo(output(center));
        } else {
            StagesScratch scratch;
            const auto initialRegion = expanded(restoredRegion, support, rgb.size());
            const auto coarse = stages(rgb, model, analysis.guideSigma, restoredRegion, [&](int scale, const cv::Mat& detail) {
                for (int y = 0; y < detail.rows; ++y) {
                    sony2fuji::eaw_hwy::accumulateThresholded(
                        detail.ptr<float>(y),
                        filtered.ptr<float>(y),
                        static_cast<size_t>(detail.cols),
                        thresholds[scale].val);
                }
            }, false, &scratch);
            filtered += coarse;
            cv::Mat restored(restoredRegion.size(), CV_32FC3);
            const cv::Mat preNorm = scratch.normalized(localRect(restoredRegion, initialRegion));
            restore(restored, std::move(filtered), model, options.processingVersion, &preNorm);
            restored(localRect(center, restoredRegion)).copyTo(output(center));
        }
    });
    return output;
}

inline sony2fuji::EawGpuModel buildGpuModel(const NoiseModel& model) noexcept {
    sony2fuji::EawGpuModel gpu{};
    for (int c = 0; c < 3; ++c) {
        const float a = std::max(model.a[c], 1e-12f);
        const float b = std::max(model.b[c], 1e-12f) + .375f * a * a;
        const float r = std::sqrt(b);
        gpu.a[c] = a;
        gpu.b[c] = b;
        gpu.r[c] = r;
        gpu.sqrtB[c] = r;
    }
    return gpu;
}

inline void computePatchMedianSigma(const float* patchesRgb64x64, int patchCount, float outSigma[3]) {
    std::vector<cv::Vec3f> estimates;
    estimates.reserve(patchCount);
    for (int i = 0; i < patchCount; ++i) {
        const float* ptr = patchesRgb64x64 + static_cast<size_t>(i) * 4096u * 3u;
        const cv::Mat patch(64, 64, CV_32FC3, const_cast<float*>(ptr));
        estimates.push_back(patchSigma(patch));
    }
    const cv::Vec3f med = medianSigma(estimates);
    for (int c = 0; c < 3; ++c) outSigma[c] = med[c];
}

inline bool analyzeGpu(const cv::Mat& rgb, const NoiseModel& model, const std::vector<Sample>& samples,
                       Analysis& outAnalysis, int maxDepth = depth) {
    maxDepth = std::clamp(maxDepth, 1, depth);
    const auto patches = selectedPatchRects(samples);
    if (patches.empty()) return false;
    const cv::Vec3f guideSigma = computeGuideSigmas(rgb, model, patches);
    std::vector<sony2fuji::EawGpuPatch> gpuPatches;
    gpuPatches.reserve(patches.size());
    for (const auto& r : patches) {
        gpuPatches.push_back({r.x, r.y});
    }
    const cv::Mat contiguous = rgb.isContinuous() ? rgb : rgb.clone();
    sony2fuji::EawGpuAnalysis gpuResult{};
    if (!sony2fuji::gpuEawAnalyze(
            contiguous.ptr<float>(), contiguous.cols, contiguous.rows,
            buildGpuModel(model),
            gpuPatches.data(), static_cast<int>(gpuPatches.size()),
            guideSigma.val, &computePatchMedianSigma, gpuResult, maxDepth)) {
        return false;
    }
    for (int c = 0; c < 3; ++c) outAnalysis.guideSigma[c] = gpuResult.guideSigma[c];
    for (int scale = 0; scale < maxDepth; ++scale) {
        for (int c = 0; c < 3; ++c) {
            outAnalysis.sigma[scale][c] = gpuResult.sigma[scale][c];
            outAnalysis.energy[scale][c] = gpuResult.energy[scale][c];
        }
    }
    return true;
}

inline bool filterGpu(cv::Mat& rgbInOut, const NoiseModel& model, const Analysis& analysis,
                      const sony2fuji::WaveletDenoiseOptions& options, float scaleStrength) {
    float thresholds[depth][3]{};
    for (int scale = 0; scale < depth; ++scale) {
        for (int c = 0; c < 3; ++c) {
            const int level = scale + 1;
            const float strength = c == 0
                ? options.luma * .02f * (level == 3 || level == 4 ? 2.f : 1.f)
                : options.chroma * .025f * (level >= 4 ? options.coarse * .01f : 1.f);
            if (strength == 0.0f) { thresholds[scale][c] = 0.0f; continue; }
            const float variance = analysis.sigma[scale][c] * analysis.sigma[scale][c];
            const float threshold = strength * scaleStrength * variance /
                std::sqrt(std::max(analysis.energy[scale][c] - variance, .05 * variance));
            const float bandGain = c == 0 ? gain : gain * 0.2783275280746028f * (scale == 0 || scale >= 4 ? gain : 1.f);
            thresholds[scale][c] = threshold * bandGain;
        }
    }
    if (rgbInOut.isContinuous()) {
        return sony2fuji::gpuEawFilter(
            rgbInOut.ptr<float>(), rgbInOut.cols, rgbInOut.rows,
            buildGpuModel(model), analysis.guideSigma.val, thresholds, rgbInOut.ptr<float>());
    }
    cv::Mat contiguous = rgbInOut.clone();
    if (!sony2fuji::gpuEawFilter(
            contiguous.ptr<float>(), contiguous.cols, contiguous.rows,
            buildGpuModel(model), analysis.guideSigma.val, thresholds, contiguous.ptr<float>())) {
        return false;
    }
    contiguous.copyTo(rgbInOut);
    return true;
}
}
