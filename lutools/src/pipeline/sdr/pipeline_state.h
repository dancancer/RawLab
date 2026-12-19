#pragma once

#include "domain/recipe/edit_recipe_params.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/color/photo_bw_mixer.h"
#include "domain/color/photo_calibration.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_color_grading.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/color/photo_point_color.h"
#include "domain/color/photo_selective_color.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/tone/photo_tone_controls.h"
#include "domain/tone/photo_tone_curve.h"
#include "domain/recipe/render_params.h"
#include "domain/effects/wavelet_denoise.h"
#include "sony2fuji/lens_correction.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace sony2fuji {

struct PipelineEditState {
    RawExposureMode rawExposureMode = RawExposureMode::Scene;
    int32_t rawNoiseReduction = 0;
    int32_t chromaDenoise = 0;
    ProcessingVersion processingVersion = ProcessingVersion::Legacy;
    X3fMode x3fMode = X3fMode::Legacy;
    // v4 RAW 细节优化（raw_detail），只在 v4 时进入 RAW 解码选项与缓存键。
    bool rawDetail = true;
    // v25 WP4: 场景线性 DCP 相机输入配置（仅 SDR v4 普通 RAW）。
    CanonicalInputProfile inputProfile{};
    WaveletDenoiseOptions waveletDenoise{false, 40, 46, 50, ProcessingVersion::Legacy};
    PhotoEffectsOptions photoEffects{};
    HslOptions hsl{};
    ToneControlsOptions toneControls{};
    AtmosphereOptions atmosphere{};
    ColorGradingOptions colorGrading{};
    CameraCalibrationOptions cameraCalibration{};
    PointColorOptions pointColor{};
    SelectiveColorOptions selectiveColor{};
    BwMixerOptions bwMixer{};
    SharpenV2Options sharpenV2{};
    DefringeOptions defringe{};
    FilmOpticsOptions filmOptics{};
    AnalogOptions analog{};
    LocalMaskStackOptions localMasks{};
    SpotHealOptions spotHeal{};
    ToneCurve toneCurve{};
    std::array<ToneCurve, 3> channelCurves{};
    bool curveApplyToLuminosity = false;
    ToneCurveParametricConfig parametricCurve{};
    float aiDenoiseBlend = 1.0f;
    uint8_t aiDenoiseMode = 0; // 0 = fast, 1 = quality
    bool hasCommittedEditState = false;
    bool retainCachesAcrossExactRender = false;
    uint64_t editStateRevision = 0;
    CanonicalEditState committedEditState{};
    MasterRecipeWbConfig masterRecipeWb{};
    OutputSharpening outputSharpening = OutputSharpening::Off;
    TiffCompression tiffCompression = TiffCompression::Deflate;
    ExportColorSpace exportColorSpace = ExportColorSpace::sRGB;
    bool rasterRelativeWbActive = false;
    float rasterRelativeTemp = 6500.0f;
    float rasterRelativeTint = 0.0f;
    GeometryOptions geometry{};
    LensCorrectionOptions lensCorrection{};
    std::shared_ptr<LensCorrectionDatabase> lensDatabase;
    bool lensDatabaseTried = false;
    uint64_t lensDatabaseRevision = 0;
    LensMetadata displayLensMetadata{};
    bool hasDisplayLensMetadata = false;
    int displayLensOrientation = 1;

    // 栅格输入交给 Analog 的 35mm 等效焦距；没有元数据或裁切系数未知时为 0
    // （ABI 约定 <= 0 表示未知，与 RAW 路径一致），不能把物理焦距当作等效焦距。
    float displayFocal35mm() const noexcept {
        if (!hasDisplayLensMetadata || !(displayLensMetadata.focalLength > 0.0f)) return 0.0f;
        if (!(displayLensMetadata.cropFactor > 0.1f)) return 0.0f;
        return displayLensMetadata.focalLength * displayLensMetadata.cropFactor;
    }
};

struct TransientPreviewGuard {
    bool& interactiveRef;
    bool& viewportRef;
    Pipeline::ViewportRoiConfig& roiRef;
    bool prevInteractive;
    bool prevViewport;
    Pipeline::ViewportRoiConfig prevRoi;

    TransientPreviewGuard(
        bool& iRef,
        bool& vRef,
        Pipeline::ViewportRoiConfig& rRef,
        const Pipeline::RenderExecutionOptions& opts
    )
        : interactiveRef(iRef),
          viewportRef(vRef),
          roiRef(rRef),
          prevInteractive(iRef),
          prevViewport(vRef),
          prevRoi(rRef) {
        interactiveRef = opts.interactivePreview;
        viewportRef = opts.viewportPreview;
        roiRef = opts.viewportRoi;
    }

    ~TransientPreviewGuard() {
        interactiveRef = prevInteractive;
        viewportRef = prevViewport;
        roiRef = prevRoi;
    }

    TransientPreviewGuard(const TransientPreviewGuard&) = delete;
    TransientPreviewGuard& operator=(const TransientPreviewGuard&) = delete;
};

} // namespace sony2fuji
