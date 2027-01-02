#pragma once

#include "AiDenoise/AiDenoiseController.h"
#include "AutoAdjust/AutoAdjustController.h"
#include "CatalogModels.h"
#include "DevelopWorker.h"
#include "EditHistoryLedger.h"
#include "EditStoreBridge.h"
#include "Store/PhotoIdentityController.h"
#include "Ui/ToneCurveController.h"
#include "LocalTools/LocalToolsController.h"
#include "Loupe/LoupeController.h"
#include "Recipes/LookBrowserController.h"
#include "Recipes/LookPreviewController.h"
#include "Workflow/WorkflowController.h"
#include "../Agent/AgentController.h"
#include "../Viewport/HistogramItem.h"
#include "../Viewport/RawViewportItem.h"
#include "../Workspace/ExternalStoreWatcher.h"
#include "../Workspace/WorkspaceFolderModel.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>

namespace rawlab {

class DevelopController : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(bool hasPhoto READ hasPhoto NOTIFY photoStateChanged)
    Q_PROPERTY(QString currentPath READ currentPath NOTIFY photoStateChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY photoStateChanged)
    Q_PROPERTY(bool isRasterPhoto READ isRasterPhoto NOTIFY photoStateChanged)
    Q_PROPERTY(bool isX3fPhoto READ isX3fPhoto NOTIFY photoStateChanged)
    Q_PROPERTY(bool isHdrPhoto READ isHdrPhoto NOTIFY frameInfoChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool renderIndicatorVisible READ renderIndicatorVisible NOTIFY renderIndicatorChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorMessageChanged)
    Q_PROPERTY(int imageWidth READ imageWidth NOTIFY frameInfoChanged)
    Q_PROPERTY(int imageHeight READ imageHeight NOTIFY frameInfoChanged)
    Q_PROPERTY(int nativeWidth READ nativeWidth NOTIFY frameInfoChanged)
    Q_PROPERTY(int nativeHeight READ nativeHeight NOTIFY frameInfoChanged)
    Q_PROPERTY(QString backendName READ backendName NOTIFY frameInfoChanged)
    Q_PROPERTY(int gpuMode READ gpuMode WRITE setGpuMode NOTIFY gpuModeChanged)
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    Q_PROPERTY(quint64 frameEpoch READ frameEpoch NOTIFY frameInfoChanged)
    Q_PROPERTY(quint64 settledEpoch READ settledEpoch NOTIFY frameInfoChanged)

    Q_PROPERTY(QString currentFolderPath READ currentFolderPath NOTIFY folderChanged)
    Q_PROPERTY(QString currentFolderName READ currentFolderName NOTIFY folderChanged)
    Q_PROPERTY(QStringList folderPhotoNames READ folderPhotoNames NOTIFY folderChanged)
    Q_PROPERTY(QVariantList folderTreeNodes READ folderTreeNodes NOTIFY folderChanged)
    Q_PROPERTY(QVariantList folderPhotos READ folderPhotos NOTIFY folderChanged)
    Q_PROPERTY(int currentFolderIndex READ currentFolderIndex NOTIFY folderChanged)
    Q_PROPERTY(QString dataDir READ dataDir NOTIFY persistenceChanged)
    Q_PROPERTY(bool externalReloadBannerVisible READ externalReloadBannerVisible NOTIFY externalReloadChanged)
    Q_PROPERTY(QString externalReloadMessage READ externalReloadMessage NOTIFY externalReloadChanged)

    Q_PROPERTY(double exposureEv READ exposureEv NOTIFY adjustmentsChanged)
    Q_PROPERTY(double exposureMinEv READ exposureMinEv CONSTANT)
    Q_PROPERTY(double exposureMaxEv READ exposureMaxEv CONSTANT)
    Q_PROPERTY(double contrast READ contrast NOTIFY adjustmentsChanged)
    Q_PROPERTY(double highlights READ highlights NOTIFY adjustmentsChanged)
    Q_PROPERTY(double shadows READ shadows NOTIFY adjustmentsChanged)
    Q_PROPERTY(double sCurve READ sCurve NOTIFY adjustmentsChanged)
    Q_PROPERTY(double whitePoint READ whitePoint NOTIFY adjustmentsChanged)
    Q_PROPERTY(double blackPoint READ blackPoint NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vibrance READ vibrance NOTIFY adjustmentsChanged)
    Q_PROPERTY(double saturation READ saturation NOTIFY adjustmentsChanged)
    Q_PROPERTY(int wbMode READ wbMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap wbDisplayState READ wbDisplayState NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool hasAsShotWb READ hasAsShotWb NOTIFY frameInfoChanged)
    Q_PROPERTY(QString lookKind READ lookKind NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString lookId READ lookId NOTIFY adjustmentsChanged)
    Q_PROPERTY(double lookStrength READ lookStrength NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString activeLookTitle READ activeLookTitle NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool canApplyRecipeFromOriginal READ canApplyRecipeFromOriginal NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool rasterRecipeWbLocked READ rasterRecipeWbLocked NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantList bundledLooks READ bundledLooks NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList masterRecipes READ masterRecipes NOTIFY catalogChanged)
    Q_PROPERTY(bool lutAssetsAvailable READ lutAssetsAvailable NOTIFY catalogChanged)
    Q_PROPERTY(bool analogAvailable READ analogAvailable NOTIFY catalogChanged)
    Q_PROPERTY(QVariantMap analogCatalog READ analogCatalog NOTIFY catalogChanged)
    Q_PROPERTY(QVariantMap analogDiffusion READ analogDiffusion NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap analogFilm READ analogFilm NOTIFY adjustmentsChanged)
    Q_PROPERTY(int processingVersion READ processingVersion NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool supportsRawFrontEndV4 READ supportsRawFrontEndV4 NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool rawDetail READ rawDetail NOTIFY adjustmentsChanged)
    Q_PROPERTY(int exposureMode READ exposureMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(int x3fMode READ x3fMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString processingSummaryText READ processingSummaryText NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool supportsRawNoiseReduction READ supportsRawNoiseReduction NOTIFY frameInfoChanged)
    Q_PROPERTY(bool supportsCaptureSharpening READ supportsCaptureSharpening NOTIFY frameInfoChanged)
    Q_PROPERTY(bool captureSharpeningEnabled READ captureSharpeningEnabled NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString captureSharpeningRadiusMode READ captureSharpeningRadiusMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(double captureSharpeningRadius READ captureSharpeningRadius NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString captureSharpeningThresholdMode READ captureSharpeningThresholdMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(double captureSharpeningThreshold READ captureSharpeningThreshold NOTIFY adjustmentsChanged)
    Q_PROPERTY(int captureSharpeningIterations READ captureSharpeningIterations NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool captureSharpeningAntiRinging READ captureSharpeningAntiRinging NOTIFY adjustmentsChanged)
    Q_PROPERTY(double captureSharpeningCornerBoost READ captureSharpeningCornerBoost NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool captureSharpeningModified READ captureSharpeningModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool captureSharpeningFineModified READ captureSharpeningFineModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap captureSharpeningReport READ captureSharpeningReport NOTIFY frameInfoChanged)
    Q_PROPERTY(QString captureSharpeningAutoCaption READ captureSharpeningAutoCaption NOTIFY frameInfoChanged)
    Q_PROPERTY(QVariantMap captureSharpeningDefaults READ captureSharpeningDefaults NOTIFY captureSharpeningDefaultsChanged)
    Q_PROPERTY(bool captureSharpeningMaskPreviewActive READ captureSharpeningMaskPreviewActive NOTIFY maskPreviewChanged)
    Q_PROPERTY(bool sharpenMaskPreviewActive READ sharpenMaskPreviewActive NOTIFY maskPreviewChanged)

    Q_PROPERTY(double sharpening READ sharpening NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool sharpenV2Luminance READ sharpenV2Luminance NOTIFY adjustmentsChanged)
    Q_PROPERTY(double sharpenV2Radius READ sharpenV2Radius NOTIFY adjustmentsChanged)
    Q_PROPERTY(double sharpenV2Detail READ sharpenV2Detail NOTIFY adjustmentsChanged)
    Q_PROPERTY(double sharpenV2Masking READ sharpenV2Masking NOTIFY adjustmentsChanged)
    Q_PROPERTY(int rawNoiseReduction READ rawNoiseReduction NOTIFY adjustmentsChanged)
    Q_PROPERTY(int chromaDenoise READ chromaDenoise NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool waveletEnabled READ waveletEnabled NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString waveletPreset READ waveletPreset NOTIFY adjustmentsChanged)
    Q_PROPERTY(double waveletLuma READ waveletLuma NOTIFY adjustmentsChanged)
    Q_PROPERTY(double waveletChroma READ waveletChroma NOTIFY adjustmentsChanged)
    Q_PROPERTY(double waveletCoarse READ waveletCoarse NOTIFY adjustmentsChanged)

    Q_PROPERTY(double clarity READ clarity NOTIFY adjustmentsChanged)
    Q_PROPERTY(double dehaze READ dehaze NOTIFY adjustmentsChanged)
    Q_PROPERTY(double texture READ texture NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vignetteAmount READ vignetteAmount NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vignetteMidpoint READ vignetteMidpoint NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vignetteRoundness READ vignetteRoundness NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vignetteFeather READ vignetteFeather NOTIFY adjustmentsChanged)
    Q_PROPERTY(double vignetteHighlights READ vignetteHighlights NOTIFY adjustmentsChanged)
    Q_PROPERTY(double grainAmount READ grainAmount NOTIFY adjustmentsChanged)
    Q_PROPERTY(double grainSize READ grainSize NOTIFY adjustmentsChanged)
    Q_PROPERTY(double grainRoughness READ grainRoughness NOTIFY adjustmentsChanged)
    Q_PROPERTY(int grainToneCurve READ grainToneCurve NOTIFY adjustmentsChanged)
    Q_PROPERTY(int grainFormatPreset READ grainFormatPreset NOTIFY adjustmentsChanged)
    Q_PROPERTY(double halationAmount READ halationAmount NOTIFY adjustmentsChanged)
    Q_PROPERTY(double halationThreshold READ halationThreshold NOTIFY adjustmentsChanged)
    Q_PROPERTY(double halationRadius READ halationRadius NOTIFY adjustmentsChanged)
    Q_PROPERTY(double halationHue READ halationHue NOTIFY adjustmentsChanged)
    Q_PROPERTY(double bloomAmount READ bloomAmount NOTIFY adjustmentsChanged)
    Q_PROPERTY(double bloomThreshold READ bloomThreshold NOTIFY adjustmentsChanged)
    Q_PROPERTY(double bloomRadius READ bloomRadius NOTIFY adjustmentsChanged)

    Q_PROPERTY(bool hasModifiedAdjustments READ hasModifiedAdjustments NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool looksGroupModified READ looksGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool lightGroupModified READ lightGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool colorGroupModified READ colorGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool detailGroupModified READ detailGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool effectsGroupModified READ effectsGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool geometryGroupModified READ geometryGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool localMasksModified READ localMasksModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool spotHealModified READ spotHealModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(rawlab::LocalToolsController* localTools READ localTools CONSTANT)
    Q_PROPERTY(bool geometryModified READ geometryModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool cropModified READ cropModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool perspectiveModified READ perspectiveModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool lensCorrectionModified READ lensCorrectionModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool defringeModified READ defringeModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool supportsLensProfileCorrection READ supportsLensProfileCorrection NOTIFY photoStateChanged)
    Q_PROPERTY(bool cropToolActive READ cropToolActive WRITE setCropToolActive NOTIFY geometryUiChanged)
    Q_PROPERTY(int cropGridMode READ cropGridMode WRITE setCropGridMode NOTIFY geometryUiChanged)
    Q_PROPERTY(int cropAspectPreset READ cropAspectPreset NOTIFY geometryUiChanged)
    Q_PROPERTY(bool cropAspectLocked READ cropAspectLocked NOTIFY geometryUiChanged)
    Q_PROPERTY(bool cropAspectSwapped READ cropAspectSwapped NOTIFY geometryUiChanged)
    Q_PROPERTY(bool straightenInteracting READ straightenInteracting NOTIFY geometryUiChanged)
    Q_PROPERTY(QVariantMap geometryState READ geometryState NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap lensCorrectionState READ lensCorrectionState NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap lensReport READ lensReport NOTIFY frameInfoChanged)
    Q_PROPERTY(QString croppedDimensionsText READ croppedDimensionsText NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool sharpeningModified READ sharpeningModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool denoiseModified READ denoiseModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool atmosphereModified READ atmosphereModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool vignetteModified READ vignetteModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool grainModified READ grainModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool halationModified READ halationModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool bloomModified READ bloomModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(double actualZoomRatio READ actualZoomRatio NOTIFY viewChanged)
    Q_PROPERTY(bool histogramCollapsed READ histogramCollapsed WRITE setHistogramCollapsed NOTIFY histogramUiChanged)
    Q_PROPERTY(bool shadowClipped READ shadowClipped NOTIFY frameInfoChanged)
    Q_PROPERTY(bool highlightClipped READ highlightClipped NOTIFY frameInfoChanged)
    Q_PROPERTY(QString saveStatusText READ saveStatusText NOTIFY persistenceChanged)
    Q_PROPERTY(bool saveError READ saveError NOTIFY persistenceChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
    Q_PROPERTY(QString undoActionText READ undoActionText NOTIFY historyChanged)
    Q_PROPERTY(QString redoActionText READ redoActionText NOTIFY historyChanged)
    Q_PROPERTY(int undoCount READ undoCount NOTIFY historyChanged)
    Q_PROPERTY(int redoCount READ redoCount NOTIFY historyChanged)
    Q_PROPERTY(bool toneCurveModified READ toneCurveModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool toneCurveMasterCustom READ toneCurveMasterCustom NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool toneCurveApplyToLuminosity READ toneCurveApplyToLuminosity NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool parametricCurveModified READ parametricCurveModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(int activeToneCurveChannel READ activeToneCurveChannel WRITE setActiveToneCurveChannel NOTIFY toneCurveUiChanged)
    Q_PROPERTY(QVariantList activeToneCurvePoints READ activeToneCurvePoints NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricHighlights READ parametricHighlights NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricLights READ parametricLights NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricDarks READ parametricDarks NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricShadows READ parametricShadows NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricSplitShadow READ parametricSplitShadow NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricSplitMidtone READ parametricSplitMidtone NOTIFY adjustmentsChanged)
    Q_PROPERTY(double parametricSplitHighlight READ parametricSplitHighlight NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool hslModified READ hslModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantList hslHueValues READ hslHueValues NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantList hslSaturationValues READ hslSaturationValues NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantList hslLightnessValues READ hslLightnessValues NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool colorGradingModified READ colorGradingModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap gradingShadows READ gradingShadows NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap gradingMidtones READ gradingMidtones NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap gradingHighlights READ gradingHighlights NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap gradingGlobal READ gradingGlobal NOTIFY adjustmentsChanged)
    Q_PROPERTY(double gradingBlending READ gradingBlending NOTIFY adjustmentsChanged)
    Q_PROPERTY(double gradingBalance READ gradingBalance NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportStateChanged)
    Q_PROPERTY(QString exportStatusMessage READ exportStatusMessage NOTIFY exportStateChanged)
    Q_PROPERTY(rawlab::WorkflowController* workflow READ workflow CONSTANT)
    Q_PROPERTY(rawlab::LoupeController* loupe READ loupe CONSTANT)
    Q_PROPERTY(rawlab::AgentController* agent READ agent CONSTANT)
    Q_PROPERTY(rawlab::AiDenoiseController* ai READ ai CONSTANT)
    Q_PROPERTY(rawlab::LookPreviewController* lookPreviews READ lookPreviews CONSTANT)
    Q_PROPERTY(rawlab::LookBrowserController* lookBrowser READ lookBrowser CONSTANT)
    Q_PROPERTY(rawlab::PhotoIdentityController* photoIdentity READ photoIdentity CONSTANT)
    Q_PROPERTY(rawlab::AutoAdjustController* autoAdjust READ autoAdjust CONSTANT)
    Q_PROPERTY(rawlab::ToneCurveController* curveUi READ curveUi CONSTANT)
    Q_PROPERTY(double zoomScale READ zoomScale WRITE setZoomScale NOTIFY viewChanged)
    Q_PROPERTY(bool fitMode READ fitMode NOTIFY viewChanged)
    Q_PROPERTY(double panX READ panX NOTIFY viewChanged)
    Q_PROPERTY(double panY READ panY NOTIFY viewChanged)
    Q_PROPERTY(bool comparingBefore READ comparingBefore WRITE setComparingBefore NOTIFY comparingBeforeChanged)
    Q_PROPERTY(double canvasMargin READ canvasMargin WRITE setCanvasMargin NOTIFY viewChanged)
    Q_PROPERTY(int previewLongEdge READ previewLongEdge WRITE setPreviewLongEdge NOTIFY previewLongEdgeChanged)

public:
    explicit DevelopController(QObject* parent = nullptr);
    ~DevelopController() override;

    bool hasPhoto() const noexcept { return hasPhoto_; }
    QString currentPath() const { return currentPath_; }
    QString fileName() const { return fileName_; }
    bool isRasterPhoto() const noexcept { return isRasterPhoto_; }
    bool isX3fPhoto() const noexcept { return isX3fPhoto_; }
    bool isHdrPhoto() const noexcept { return isHdrPhoto_; }
    bool busy() const noexcept { return busy_; }
    bool renderIndicatorVisible() const noexcept { return renderIndicatorVisible_; }
    QString errorMessage() const { return errorMessage_; }
    int imageWidth() const noexcept { return imageWidth_; }
    int imageHeight() const noexcept { return imageHeight_; }
    int nativeWidth() const noexcept { return static_cast<int>(nativeWidth_); }
    int nativeHeight() const noexcept { return static_cast<int>(nativeHeight_); }
    QString backendName() const { return backendName_; }
    int gpuMode() const noexcept { return gpuMode_; }
    QString appVersion() const;
    quint64 frameEpoch() const noexcept { return frameEpoch_; }
    quint64 settledEpoch() const noexcept { return settledEpoch_; }
    QString currentFolderPath() const { return currentFolderPath_; }
    QString currentFolderName() const { return currentFolderName_; }
    QStringList folderPhotoNames() const { return folderPhotoNames_; }
    QVariantList folderTreeNodes() const { return workspaceModel_.folderTreeNodes(); }
    QVariantList folderPhotos() const { return workspaceModel_.folderPhotos(); }
    int currentFolderIndex() const noexcept { return currentFolderIndex_; }
    QString dataDir() const { return editStore_.dataDir(); }
    bool externalReloadBannerVisible() const noexcept { return externalReloadBannerVisible_; }
    QString externalReloadMessage() const { return externalReloadMessage_; }
    double exposureEv() const noexcept { return state_.params.exposureEv; }
    double exposureMinEv() const noexcept;
    double exposureMaxEv() const noexcept;
    double contrast() const noexcept { return state_.params.contrast; }
    double highlights() const noexcept { return state_.params.highlights; }
    double shadows() const noexcept { return state_.params.shadows; }
    double sCurve() const noexcept { return state_.params.sCurve; }
    double whitePoint() const noexcept { return state_.params.whitePoint; }
    double blackPoint() const noexcept { return state_.params.blackPoint; }
    double vibrance() const noexcept { return state_.params.vibrance; }
    double saturation() const noexcept { return state_.params.saturation; }
    int wbMode() const noexcept { return static_cast<int>(state_.params.wbMode); }
    double wbTempKelvin() const noexcept { return state_.params.wbTempKelvin; }
    double wbTint() const noexcept { return state_.params.wbTint; }
    QVariantMap wbDisplayState() const;
    bool hasAsShotWb() const noexcept { return hasAsShotWb_; }
    QString lookKind() const { return state_.lookKind; } QString lookId() const { return state_.lookId; }
    double lookStrength() const noexcept { return state_.params.lookStrength; } QString activeLookTitle() const;
    bool canApplyRecipeFromOriginal() const noexcept; bool rasterRecipeWbLocked() const noexcept;
    QVariantList bundledLooks() const { return catalog_.bundledLooksVariant(); }
    QVariantList masterRecipes() const { return catalog_.masterRecipesVariant(); }
    bool lutAssetsAvailable() const noexcept { return catalog_.lutAssetsAvailable(); }
    bool analogAvailable() const noexcept { return catalog_.analogAvailable(); }
    QVariantMap analogCatalog() const { return catalog_.analogCatalogVariant(); }
    QVariantMap analogDiffusion() const { return state_.opticalDiffusion.toVariantMap(); }
    QVariantMap analogFilm() const { return state_.filmEmulsion.toVariantMap(); }
    int processingVersion() const noexcept { return static_cast<int>(state_.params.processingVersion); }
    bool supportsRawFrontEndV4() const noexcept { return rawlab::supportsRawFrontEndV4(state_.params.processingVersion); }
    bool rawDetail() const noexcept { return state_.params.rawDetail; }
    int exposureMode() const noexcept { return static_cast<int>(state_.params.exposureMode); }
    int x3fMode() const noexcept { return static_cast<int>(state_.params.x3fMode); }
    QString processingSummaryText() const;
    bool hasModifiedAdjustments() const noexcept { return !state_.isNeutral(openBaselineCaptureSharpening_); }
    bool looksGroupModified() const noexcept; bool lightGroupModified() const noexcept;
    bool colorGroupModified() const noexcept; bool detailGroupModified() const noexcept;
    bool effectsGroupModified() const noexcept; bool geometryGroupModified() const noexcept;
    bool localMasksModified() const noexcept { return !state_.params.localMasks.isDefault(); }
    bool spotHealModified() const noexcept { return !state_.params.spotHeal.isDefault(); }
    LocalToolsController* localTools() const noexcept { return localTools_.get(); } WorkflowController* workflow() const noexcept { return workflow_.get(); }
    LoupeController* loupe() const noexcept { return loupe_.get(); } AgentController* agent() const noexcept { return agent_.get(); }
    AiDenoiseController* ai() const noexcept { return ai_.get(); } LookPreviewController* lookPreviews() const noexcept { return lookPreviews_.get(); } LookBrowserController* lookBrowser() const noexcept { return lookBrowser_.get(); } PhotoIdentityController* photoIdentity() const noexcept { return photoIdentity_.get(); } AutoAdjustController* autoAdjust() const noexcept { return autoAdjust_.get(); } ToneCurveController* curveUi() const noexcept { return curveUi_.get(); }
    bool geometryModified() const noexcept; bool cropModified() const noexcept;
    bool perspectiveModified() const noexcept; bool lensCorrectionModified() const noexcept;
    bool defringeModified() const noexcept; bool supportsLensProfileCorrection() const noexcept;
    bool cropToolActive() const noexcept { return cropToolActive_; }
    int cropGridMode() const noexcept { return cropGridMode_; }
    int cropAspectPreset() const noexcept { return cropAspectPreset_; }
    bool cropAspectLocked() const noexcept { return cropAspectPreset_ != 0 || cropAspectLockedRatio_.has_value(); }
    bool cropAspectSwapped() const noexcept { return cropAspectSwapped_; }
    bool straightenInteracting() const noexcept { return straightenInteracting_; }
    QVariantMap geometryState() const { return state_.params.geometry.toVariantMap(); }
    QVariantMap lensCorrectionState() const { return state_.params.lensCorrection.toVariantMap(); }
    QVariantMap lensReport() const; QString croppedDimensionsText() const;
    std::optional<double> activeCropAspectRatio() const noexcept;
    bool uncroppedCanvasSize(uint32_t& outWidth, uint32_t& outHeight) const noexcept;
    bool postGeometryNativeSize(uint32_t& outWidth, uint32_t& outHeight) const noexcept;
    bool sharpeningModified() const noexcept; bool denoiseModified() const noexcept;
    bool atmosphereModified() const noexcept; bool vignetteModified() const noexcept;
    bool grainModified() const noexcept; bool halationModified() const noexcept;
    bool bloomModified() const noexcept; double actualZoomRatio() const noexcept;

    bool supportsRawNoiseReduction() const noexcept;
    bool supportsCaptureSharpening() const noexcept;
    bool captureSharpeningEnabled() const noexcept { return state_.params.captureSharpening.enabled; }
    QString captureSharpeningRadiusMode() const { return state_.params.captureSharpening.radiusModeWireValue(); }
    double captureSharpeningRadius() const noexcept { return state_.params.captureSharpening.radius; }
    QString captureSharpeningThresholdMode() const { return state_.params.captureSharpening.thresholdModeWireValue(); }
    double captureSharpeningThreshold() const noexcept { return state_.params.captureSharpening.threshold; }
    int captureSharpeningIterations() const noexcept { return state_.params.captureSharpening.iterations; }
    bool captureSharpeningAntiRinging() const noexcept { return state_.params.captureSharpening.antiRinging; }
    double captureSharpeningCornerBoost() const noexcept { return state_.params.captureSharpening.cornerBoost; }
    bool captureSharpeningModified() const noexcept;
    bool captureSharpeningFineModified() const noexcept { return state_.params.captureSharpening.hasFineAdjustmentsModified(); }
    QVariantMap captureSharpeningReport() const { return captureSharpeningReport_.toVariantMap(); }
    QString captureSharpeningAutoCaption() const;
    QVariantMap captureSharpeningDefaults() const { return captureSharpeningDefaults_.toVariantMap(); }
    bool captureSharpeningMaskPreviewActive() const noexcept { return captureSharpeningMaskPreviewActive_; }
    bool sharpenMaskPreviewActive() const noexcept { return sharpenMaskPreviewActive_; }

    double sharpening() const noexcept { return state_.params.sharpening; }
    bool sharpenV2Luminance() const noexcept { return state_.params.sharpenV2.luminanceV2; }
    double sharpenV2Radius() const noexcept { return state_.params.sharpenV2.radius; }
    double sharpenV2Detail() const noexcept { return state_.params.sharpenV2.detail; }
    double sharpenV2Masking() const noexcept { return state_.params.sharpenV2.masking; }
    int rawNoiseReduction() const noexcept { return state_.params.rawNoiseReduction; }
    int chromaDenoise() const noexcept { return state_.params.chromaDenoise; }
    bool waveletEnabled() const noexcept { return state_.params.waveletDenoise.enabled; }
    QString waveletPreset() const { return state_.params.waveletDenoise.displayPresetName(); }
    double waveletLuma() const noexcept { return state_.params.waveletDenoise.luma; }
    double waveletChroma() const noexcept { return state_.params.waveletDenoise.chroma; }
    double waveletCoarse() const noexcept { return state_.params.waveletDenoise.coarse; }

    double clarity() const noexcept { return state_.params.effects.clarity; }
    double dehaze() const noexcept { return state_.params.effects.dehaze; }
    double texture() const noexcept { return state_.params.effects.texture; }
    double vignetteAmount() const noexcept { return state_.params.effects.vignetteAmount; }
    double vignetteMidpoint() const noexcept { return state_.params.effects.vignetteMidpoint; }
    double vignetteRoundness() const noexcept { return state_.params.effects.vignetteRoundness; }
    double vignetteFeather() const noexcept { return state_.params.effects.vignetteFeather; }
    double vignetteHighlights() const noexcept { return state_.params.effects.vignetteHighlights; }
    double grainAmount() const noexcept { return state_.params.effects.grainAmount; }
    double grainSize() const noexcept { return state_.params.effects.grainSize; }
    double grainRoughness() const noexcept { return state_.params.effects.grainRoughness; }
    int grainToneCurve() const noexcept { return static_cast<int>(state_.params.effects.grainToneCurve); }
    int grainFormatPreset() const noexcept { return static_cast<int>(state_.params.effects.grainFormatPreset); }
    double halationAmount() const noexcept { return state_.params.effects.halationAmount; }
    double halationThreshold() const noexcept { return state_.params.effects.halationThreshold; }
    double halationRadius() const noexcept { return state_.params.effects.halationRadius; }
    double halationHue() const noexcept { return state_.params.effects.halationHue; }
    double bloomAmount() const noexcept { return state_.params.effects.bloomAmount; }
    double bloomThreshold() const noexcept { return state_.params.effects.bloomThreshold; }
    double bloomRadius() const noexcept { return state_.params.effects.bloomRadius; }

    bool histogramCollapsed() const noexcept { return histogramCollapsed_; }
    bool shadowClipped() const noexcept { return shadowClipped_; }
    bool highlightClipped() const noexcept { return highlightClipped_; }
    QString saveStatusText() const { return saveStatusText_; } bool saveError() const noexcept { return saveError_; }
    bool canUndo() const noexcept { return hasPhoto_ && history_.canUndo(); }
    bool canRedo() const noexcept { return hasPhoto_ && history_.canRedo(); }
    QString undoActionText() const;
    QString redoActionText() const;
    int undoCount() const noexcept { return hasPhoto_ ? history_.undoCount() : 0; }
    int redoCount() const noexcept { return hasPhoto_ ? history_.redoCount() : 0; }

    bool toneCurveModified() const noexcept { return !state_.params.toneCurve.isDefault(); }
    bool toneCurveMasterCustom() const noexcept { return state_.params.toneCurve.master.mode == ToneCurveMode::Custom; }
    bool toneCurveApplyToLuminosity() const noexcept { return state_.params.toneCurve.applyToLuminosity; }
    bool parametricCurveModified() const noexcept { return !state_.params.toneCurve.parametric.isDefault(); }
    int activeToneCurveChannel() const noexcept { return activeToneCurveChannel_; }
    QVariantList activeToneCurvePoints() const;
    double parametricHighlights() const noexcept { return state_.params.toneCurve.parametric.highlights; }
    double parametricLights() const noexcept { return state_.params.toneCurve.parametric.lights; }
    double parametricDarks() const noexcept { return state_.params.toneCurve.parametric.darks; }
    double parametricShadows() const noexcept { return state_.params.toneCurve.parametric.shadows; }
    double parametricSplitShadow() const noexcept { return state_.params.toneCurve.parametric.splitShadow; }
    double parametricSplitMidtone() const noexcept { return state_.params.toneCurve.parametric.splitMidtone; }
    double parametricSplitHighlight() const noexcept { return state_.params.toneCurve.parametric.splitHighlight; }

    bool hslModified() const noexcept { return !state_.params.hsl.isDefault(); }
    QVariantList hslHueValues() const; QVariantList hslSaturationValues() const;
    QVariantList hslLightnessValues() const;

    bool colorGradingModified() const noexcept { return !state_.params.colorGrading.isDefault(); }
    QVariantMap gradingShadows() const { return state_.params.colorGrading.shadows.toVariantMap(); }
    QVariantMap gradingMidtones() const { return state_.params.colorGrading.midtones.toVariantMap(); }
    QVariantMap gradingHighlights() const { return state_.params.colorGrading.highlights.toVariantMap(); }
    QVariantMap gradingGlobal() const { return state_.params.colorGrading.global.toVariantMap(); }
    double gradingBlending() const noexcept { return state_.params.colorGrading.blending; }
    double gradingBalance() const noexcept { return state_.params.colorGrading.balance; }

    bool exporting() const noexcept { return exporting_; }
    QString exportStatusMessage() const { return exportStatusMessage_; }

    double zoomScale() const noexcept { return zoomScale_; }
    bool fitMode() const noexcept { return fitMode_; }
    double panX() const noexcept { return panX_; }
    double panY() const noexcept { return panY_; }
    bool comparingBefore() const noexcept { return comparingBefore_; }
    double canvasMargin() const noexcept { return canvasMargin_; }
    int previewLongEdge() const noexcept { return previewLongEdge_; }

    Q_INVOKABLE void openFile(const QString& path);
    Q_INVOKABLE void openUrl(const QUrl& url);
    Q_INVOKABLE void openDirectory(const QString& dirPath);
    Q_INVOKABLE void openDirectoryUrl(const QUrl& dirUrl);
    Q_INVOKABLE void openFolderPhoto(int index);
    Q_INVOKABLE void addWorkspaceFolder(const QString& dirPath);
    Q_INVOKABLE void addWorkspaceFolderUrl(const QUrl& dirUrl);
    Q_INVOKABLE void removeWorkspaceFolder(const QString& dirPath);
    Q_INVOKABLE void selectWorkspaceFolder(const QString& dirPath);
    Q_INVOKABLE void toggleWorkspaceFolderExpanded(const QString& dirPath);
    Q_INVOKABLE void acceptExternalReload();
    Q_INVOKABLE void keepLocalDraftOverExternal();
    Q_INVOKABLE void clearPhoto();
    Q_INVOKABLE void setGpuMode(int mode);

    Q_INVOKABLE void setExposureEv(double value, bool interactive = false);
    Q_INVOKABLE void setContrast(double value, bool interactive = false);
    Q_INVOKABLE void setHighlights(double value, bool interactive = false);
    Q_INVOKABLE void setShadows(double value, bool interactive = false);
    Q_INVOKABLE void setSCurve(double value, bool interactive = false);
    Q_INVOKABLE void setWhitePoint(double value, bool interactive = false);
    Q_INVOKABLE void setBlackPoint(double value, bool interactive = false);
    Q_INVOKABLE void setVibrance(double value, bool interactive = false);
    Q_INVOKABLE void setSaturation(double value, bool interactive = false);
    Q_INVOKABLE void setWbMode(int mode);
    void setWbTempKelvin(double kelvin, bool interactive = false);
    void setWbTint(double tint, bool interactive = false);
    Q_INVOKABLE void setWbTempDisplayValue(double value, bool interactive = false);
    Q_INVOKABLE void setWbTintDisplayValue(double value, bool interactive = false);
    Q_INVOKABLE void setNeutralLook(); Q_INVOKABLE void applyBundledLook(const QString& lookId);
    Q_INVOKABLE void applyMasterRecipe(const QString& recipeId); Q_INVOKABLE void applyCurrentRecipeFromOriginal();
    Q_INVOKABLE void setLookStrength(double value, bool interactive = false);
    Q_INVOKABLE void updateAnalogOpticalDiffusion(const QVariantMap& patch, bool interactive = false);
    Q_INVOKABLE void updateAnalogFilmEmulsion(const QVariantMap& patch, bool interactive = false);
    Q_INVOKABLE void refreshAnalogAvailability();

    Q_INVOKABLE void setProcessingVersion(int version);
    Q_INVOKABLE void setRawDetail(bool enabled);
    Q_INVOKABLE void setExposureMode(int mode);
    Q_INVOKABLE void setX3fMode(int mode);
    Q_INVOKABLE void resetAdjustments();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();

    Q_INVOKABLE void setActiveToneCurveChannel(int channel);
    Q_INVOKABLE bool toneCurveChannelModified(int channel) const;
    Q_INVOKABLE void setToneCurveChannelMode(int channel, bool custom);
    Q_INVOKABLE int insertToneCurvePoint(int channel, double x, double y, bool interactive = false);
    Q_INVOKABLE void moveToneCurvePoint(int channel, int index, double x, double y, bool interactive = false);
    Q_INVOKABLE void removeToneCurvePoint(int channel, int index);
    Q_INVOKABLE void setToneCurveApplyToLuminosity(bool enabled);
    Q_INVOKABLE void setParametricHighlights(double value, bool interactive = false);
    Q_INVOKABLE void setParametricLights(double value, bool interactive = false);
    Q_INVOKABLE void setParametricDarks(double value, bool interactive = false);
    Q_INVOKABLE void setParametricShadows(double value, bool interactive = false);
    Q_INVOKABLE void setParametricSplitShadow(double value, bool interactive = false);
    Q_INVOKABLE void setParametricSplitMidtone(double value, bool interactive = false);
    Q_INVOKABLE void setParametricSplitHighlight(double value, bool interactive = false);
    Q_INVOKABLE void resetToneCurveChannel(int channel);
    Q_INVOKABLE void resetParametricCurve();
    Q_INVOKABLE void resetToneCurveAll();

    Q_INVOKABLE double hslValue(int axis, int channel) const;
    Q_INVOKABLE bool hslAxisModified(int axis) const;
    Q_INVOKABLE bool hslChannelModified(int channel) const;
    Q_INVOKABLE void setHslValue(int axis, int channel, double value, bool interactive = false);
    Q_INVOKABLE void resetHslAxis(int axis);
    Q_INVOKABLE void resetHslChannel(int channel);
    Q_INVOKABLE void resetHslAll();

    Q_INVOKABLE void setGradingWheel(int zone, double hue, double saturation, bool interactive = false);
    Q_INVOKABLE void setGradingWheelLuminance(int zone, double luminance, bool interactive = false);
    Q_INVOKABLE void setGradingBlending(double blending, bool interactive = false);
    Q_INVOKABLE void setGradingBalance(double balance, bool interactive = false);
    Q_INVOKABLE void resetGradingWheel(int zone);
    Q_INVOKABLE void resetColorGrading();

    Q_INVOKABLE void setCaptureSharpeningEnabled(bool enabled);
    Q_INVOKABLE void setCaptureSharpeningRadiusMode(const QString& mode);
    Q_INVOKABLE void setCaptureSharpeningRadius(double radius, bool interactive = false);
    Q_INVOKABLE void setCaptureSharpeningThresholdMode(const QString& mode);
    Q_INVOKABLE void setCaptureSharpeningThreshold(double threshold, bool interactive = false);
    Q_INVOKABLE void setCaptureSharpeningIterations(int iterations, bool interactive = false);
    Q_INVOKABLE void setCaptureSharpeningAntiRinging(bool enabled);
    Q_INVOKABLE void setCaptureSharpeningCornerBoost(double boost, bool interactive = false);
    Q_INVOKABLE void resetCaptureSharpening();
    Q_INVOKABLE void upgradeToV4ForCaptureSharpening();
    Q_INVOKABLE void setCaptureSharpeningDefaults(bool enabled, const QString& radiusMode, double radiusPx);
    Q_INVOKABLE void setCaptureSharpeningMaskPreview(bool active);
    Q_INVOKABLE void setSharpenMaskPreview(bool active);

    Q_INVOKABLE void setSharpening(double amount, bool interactive = false);
    Q_INVOKABLE void setSharpenV2Luminance(bool enabled);
    Q_INVOKABLE void setSharpenV2Radius(double radius, bool interactive = false);
    Q_INVOKABLE void setSharpenV2Detail(double detail, bool interactive = false);
    Q_INVOKABLE void setSharpenV2Masking(double masking, bool interactive = false);
    Q_INVOKABLE void resetSharpening();
    Q_INVOKABLE void setRawNoiseReduction(int level);
    Q_INVOKABLE void setChromaDenoise(int mode);
    Q_INVOKABLE void setWaveletEnabled(bool enabled);
    Q_INVOKABLE void applyWaveletPreset(const QString& preset);
    Q_INVOKABLE void setWaveletLuma(double value, bool interactive = false);
    Q_INVOKABLE void setWaveletChroma(double value, bool interactive = false);
    Q_INVOKABLE void setWaveletCoarse(double value, bool interactive = false);
    Q_INVOKABLE void resetDenoise();

    Q_INVOKABLE void setClarity(double value, bool interactive = false);
    Q_INVOKABLE void setDehaze(double value, bool interactive = false);
    Q_INVOKABLE void setTexture(double value, bool interactive = false);
    Q_INVOKABLE void setVignetteAmount(double value, bool interactive = false);
    Q_INVOKABLE void setVignetteMidpoint(double value, bool interactive = false);
    Q_INVOKABLE void setVignetteRoundness(double value, bool interactive = false);
    Q_INVOKABLE void setVignetteFeather(double value, bool interactive = false);
    Q_INVOKABLE void setVignetteHighlights(double value, bool interactive = false);
    Q_INVOKABLE void resetVignette();
    Q_INVOKABLE void setGrainAmount(double value, bool interactive = false);
    Q_INVOKABLE void setGrainSize(double value, bool interactive = false);
    Q_INVOKABLE void setGrainRoughness(double value, bool interactive = false);
    Q_INVOKABLE void setGrainToneCurve(int curve);
    Q_INVOKABLE void setGrainFormatPreset(int preset);
    Q_INVOKABLE void resetGrain();
    Q_INVOKABLE void setHalationAmount(double value, bool interactive = false);
    Q_INVOKABLE void setHalationThreshold(double value, bool interactive = false);
    Q_INVOKABLE void setHalationRadius(double value, bool interactive = false);
    Q_INVOKABLE void setHalationHue(double value, bool interactive = false);
    Q_INVOKABLE void resetHalation();
    Q_INVOKABLE void setBloomAmount(double value, bool interactive = false);
    Q_INVOKABLE void setBloomThreshold(double value, bool interactive = false);
    Q_INVOKABLE void setBloomRadius(double value, bool interactive = false);
    Q_INVOKABLE void resetBloom();

    Q_INVOKABLE void setCropToolActive(bool active);
    Q_INVOKABLE void setCropGridMode(int mode);
    Q_INVOKABLE void setCropAspectPreset(int preset);
    Q_INVOKABLE void toggleCropAspectLock();
    Q_INVOKABLE void swapCropAspect();
    Q_INVOKABLE void setCropRect(double x, double y, double w, double h, bool interactive = false);
    Q_INVOKABLE void setCropComponentPercent(int component, double pct, bool interactive = false);
    Q_INVOKABLE void rotateLeft90();
    Q_INVOKABLE void rotateRight90();
    Q_INVOKABLE void toggleFlipHorizontal();
    Q_INVOKABLE void toggleFlipVertical();
    Q_INVOKABLE void setStraightenDegrees(double deg, bool interactive = false);
    Q_INVOKABLE void setPerspectiveHorizontal(double pct, bool interactive = false);
    Q_INVOKABLE void setPerspectiveVertical(double pct, bool interactive = false);
    Q_INVOKABLE void resetCropAndTransform();
    Q_INVOKABLE void resetPerspective();
    Q_INVOKABLE void resetGeometry();
    Q_INVOKABLE QVariantList filteredLensCandidates(const QString& query) const;
    Q_INVOKABLE void setLensProfileMode(bool manual);
    Q_INVOKABLE void selectLensProfile(const QString& profileId);
    Q_INVOKABLE void setLensDistortion(bool enabled);
    Q_INVOKABLE void setLensTca(bool enabled);
    Q_INVOKABLE void setLensVignetting(bool enabled);
    Q_INVOKABLE void setLensAutoCrop(bool enabled);
    Q_INVOKABLE void resetLensProfileCorrection();
    Q_INVOKABLE void setDefringePurpleAmount(double value, bool interactive = false);
    Q_INVOKABLE void setDefringePurpleHue(double value, bool interactive = false);
    Q_INVOKABLE void setDefringeGreenAmount(double value, bool interactive = false);
    Q_INVOKABLE void setDefringeGreenHue(double value, bool interactive = false);
    Q_INVOKABLE void resetDefringe();
    Q_INVOKABLE void resetOpticsAll();

    Q_INVOKABLE void setHistogramCollapsed(bool collapsed);
    Q_INVOKABLE void attachHistogram(rawlab::HistogramItem* histogram);

    Q_INVOKABLE void setDataDir(const QString& dirPath);
    Q_INVOKABLE bool flushPendingSave();

    Q_INVOKABLE QVariantMap estimateJpegSize(int quality, int colorSpace, int longEdge) const;
    Q_INVOKABLE QString defaultExportPath(int format) const;
    Q_INVOKABLE void startExport(const QString& outputPath, int format, int colorSpace, int jpegQuality,
        int tiffCompression, int longEdge, int outputSharpening, bool includeLocation, bool includeSerials);
    Q_INVOKABLE void toggleFitActual();
    Q_INVOKABLE void setActualSize();
    Q_INVOKABLE void setZoomScale(double scale);
    Q_INVOKABLE void zoomAt(double scale, double anchorX, double anchorY, double viewportWidth, double viewportHeight);
    Q_INVOKABLE void panBy(double dx, double dy);
    Q_INVOKABLE void setComparingBefore(bool comparing);
    Q_INVOKABLE void setCanvasMargin(double margin);
    Q_INVOKABLE void setPreviewLongEdge(int edge);
    Q_INVOKABLE void attachViewport(rawlab::RawViewportItem* viewport);
    Q_INVOKABLE QString trKey(const QString& key) const; Q_INVOKABLE void retryPreview();

    uint64_t currentPhotoEpoch() const noexcept { return photoEpoch_; }
    uint64_t currentParamEpoch() const noexcept { return paramEpoch_; }
    const DevelopWorker& worker() const noexcept { return *worker_; }
    DevelopWorker& worker() noexcept { return *worker_; }
    const DarkroomState& darkroomState() const noexcept { return state_; }
    const CatalogRepository& catalog() const noexcept { return catalog_; }
    const WorkspaceFolderModel& workspaceModel() const noexcept { return workspaceModel_; }
    std::shared_ptr<const RenderedFrame> latestFrame() const noexcept { return latestEditedFrame_; }
    std::shared_ptr<const RenderedFrame> maskPreviewFrame() const noexcept { return maskPreviewFrame_; }
    bool drainPendingSaves(int timeoutMs = 5000);
    void checkExternalStoreNow();
    void setAutoSaveTimerEnabled(bool enabled);
    QString pickAdjacentPrefetchCandidate() const;
    void triggerAdjacentPrefetchNow();
    void requestDetailRoiNow();
    const CaptureSharpeningSettings& openBaselineCaptureSharpening() const noexcept { return openBaselineCaptureSharpening_; }

signals:
    void photoStateChanged();
    void folderChanged();
    void externalReloadChanged();
    void gpuModeChanged(); void busyChanged(); void errorMessageChanged(); void renderIndicatorChanged();
    void frameInfoChanged();
    void adjustmentsChanged();
    void historyChanged();
    void toneCurveUiChanged();
    void geometryUiChanged();
    void captureSharpeningDefaultsChanged();
    void maskPreviewChanged();
    void catalogChanged();
    void histogramUiChanged();
    void persistenceChanged();
    void exportStateChanged();
    void exportFinished(bool success, const QString& outputPath, const QString& message);
    void viewChanged();
    void comparingBeforeChanged();
    void previewLongEdgeChanged();
    void frameReady(quint64 photoEpoch, quint64 paramEpoch, bool interactive);
    void progressiveStage1Ready(quint64 photoEpoch, quint64 paramEpoch);
    void loadFailed(const QString& message);

private:
    friend class LocalToolsController; friend class LoupeController; friend class WorkflowController;
    friend class AgentController; friend class AiDenoiseController; friend class LookPreviewController; friend class PhotoIdentityController; friend class AutoAdjustController; friend class ToneCurveController; friend class LocalMaskCurveController;
    void applyAdoptedIdentityState(const DarkroomState& adoptedState);
    bool editingBlockedByIdentityDecision() const noexcept;
    static QString backendToString(int backend);
    void scheduleRender(bool interactive, bool allowProgressiveStage1 = false);
    void scheduleNeutralCompareRender();
    void scheduleSplitBeforeRender();
    void scheduleDetailRoiDebounced();
    void clearDetailRoiOverlay();
    void scheduleActiveMaskPreview();
    void clearMaskPreviews(bool restoreViewport);
    void scheduleAdjacentPrefetch();
    void handleWorkerDetailRoi(const std::shared_ptr<const DetailRoiFrame>& roi);
    void reloadCaptureSharpeningDefaults();
    void applyDetailEffectsMutation(bool interactive, bool refreshCaptureMask, bool refreshSharpenMask);
    void scheduleSave(bool interactive);
    void enqueueAsyncSaveCurrent();
    bool flushPendingSaveInternal(bool emitSignals); bool refuseUnreadEditsSave(bool emitSignals);
    void initWorkspaceAndWatcher();
    void syncFolderViewFieldsFromWorkspace();
    void evaluateExternalEditsChange();
    void applyExternalStateToEditor(const DarkroomState& diskState, bool notifySynced);
    void handleAsyncSaveCompleted(uint64_t epoch, const QString& photoPath, bool ok, bool skipped,
        const EditWriteStamp& writeStamp, const QString& error, uint64_t savedPhotoEpoch,
        uint64_t savedGeneration, const DarkroomState& stateSnapshot);
    void handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame);
    void handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message);
    void handleExportFinished(uint64_t exportId, bool success, const QString& outputPath, const QString& message, quint64 bytesWritten);
    void handleWorkerAiFailure(uint64_t photoEpoch, uint64_t paramEpoch, bool notReady, const QString& message);
    void setBusy(bool value); void setErrorMessage(const QString& message);
    void updateRenderIndicator(bool atOnce = false);
    void syncViewportTransform();
    void recoverFromDmabufFallback();
    void syncHistogramFromFrame(const std::shared_ptr<const RenderedFrame>& frame);
    void syncParentFolderForFile(const QString& filePath);
    void clearRecipeAdjustmentsIfNeeded();
    void applyUnitSlider(float& field, double value, bool interactive, const QString& labelKey, const QString& gestureKey);
    void recordHistoryBefore(const QString& labelKey, const QString& gestureKey, bool interactive);
    void finalizeHistoryAfter();
    void finishHistoryGesture(const QString& gestureKey);
    void clearHistory();
    void commitCurveOrColorChange(bool interactive);
    void commitGeometryChange(bool interactive, bool cropBoxOnly);
    void exitCropToolInternal(bool renderCroppedIfNeeded);

    std::unique_ptr<DevelopWorker> worker_; std::unique_ptr<LocalToolsController> localTools_;
    std::unique_ptr<WorkflowController> workflow_; std::unique_ptr<LoupeController> loupe_;
    std::unique_ptr<AgentController> agent_; std::unique_ptr<AiDenoiseController> ai_;
    std::unique_ptr<LookPreviewController> lookPreviews_; std::unique_ptr<LookBrowserController> lookBrowser_; std::unique_ptr<PhotoIdentityController> photoIdentity_;
    std::unique_ptr<AutoAdjustController> autoAdjust_; std::unique_ptr<ToneCurveController> curveUi_;
    QPointer<RawViewportItem> viewport_; QMetaObject::Connection vpDmabufCapConn_; QMetaObject::Connection vpDmabufFailConn_;
    QPointer<HistogramItem> histogram_;
    QTimer settleTimer_; QTimer renderIndicatorTimer_; QTimer saveTimer_; QTimer detailRoiTimer_; QTimer prefetchTimer_;
    CatalogRepository catalog_; EditStoreBridge editStore_; WorkspaceFolderModel workspaceModel_;
    std::unique_ptr<ExternalStoreWatcher> storeWatcher_;

    bool hasPhoto_ = false; bool isRasterPhoto_ = false, isX3fPhoto_ = false, isHdrPhoto_ = false;
    QString currentPath_; QString fileName_; QString currentFolderPath_; QString currentFolderName_;
    QStringList folderPhotoPaths_; QStringList folderPhotoNames_; int currentFolderIndex_ = -1;
    bool busy_ = false; bool renderIndicatorVisible_ = false;
    QString errorMessage_;
    int imageWidth_ = 0; int imageHeight_ = 0;
    uint32_t nativeWidth_ = 0u; uint32_t nativeHeight_ = 0u;
    uint32_t orientedSourceWidth_ = 0u; uint32_t orientedSourceHeight_ = 0u;
    LensReportInfo lensReport_{};
    bool cropToolActive_ = false;
    bool framingBaseUncropped_ = false;
    bool viewportNeedsCroppedRender_ = false;
    bool straightenInteracting_ = false;
    int cropGridMode_ = static_cast<int>(CropGridMode::Thirds);
    int cropAspectPreset_ = static_cast<int>(CropAspectPreset::Free);
    std::optional<double> cropAspectLockedRatio_;
    bool cropAspectSwapped_ = false;
    QString backendName_ = QStringLiteral("CPU");
    int gpuMode_ = static_cast<int>(SONY2FUJI_GPU_AUTO);

    bool hasAsShotWb_ = false;
    float asShotTempKelvin_ = 6500.0f;
    float asShotTint_ = 0.0f;
    bool histogramCollapsed_ = false;
    bool shadowClipped_ = false;
    bool highlightClipped_ = false;

    bool dirtySave_ = false;
    uint64_t editGeneration_ = 0u; uint64_t lastCommittedGeneration_ = 0u;
    uint64_t queuedSaveEpoch_ = 0u; uint64_t handledSaveEpoch_ = 0u;  // 最近交出去的、已登记结果的后台保存
    bool autoSaveTimerEnabled_ = true;
    bool deferredExternalEditsCheck_ = false;
    bool externalReloadBannerVisible_ = false;
    QString externalReloadMessage_;
    DarkroomState lastCommittedState_{};
    DarkroomState pendingExternalState_{};
    bool hasPendingExternalState_ = false; bool editsRead_ = true;  // 打开时文件在，保存过的调整已读入
    QString saveStatusText_; bool saveError_ = false;
    bool exporting_ = false;
    uint32_t pendingExports_ = 0u;
    QString exportStatusMessage_;
    uint64_t nextExportId_ = 0u;

    uint64_t photoEpoch_ = 0u;
    uint64_t paramEpoch_ = 0u;
    uint64_t overlayEpoch_ = 0u;
    quint64 frameEpoch_ = 0u;
    quint64 settledEpoch_ = 0u; quint64 settlingEpoch_ = 0u;  // 已完成的、正在等结果的正式渲染
    uint64_t neutralCompareToken_ = 0u;
    bool neutralComparePending_ = false;
    bool geometryDirtyDuringDrag_ = false;
    int navigationDirection_ = 1;
    uint32_t rawCapabilities_ = 0u;
    bool hasRawCapabilities_ = false;

    CaptureSharpeningDefaults captureSharpeningDefaults_{};
    CaptureSharpeningSettings openBaselineCaptureSharpening_{};
    CaptureSharpeningReportInfo captureSharpeningReport_{};
    bool captureSharpeningMaskPreviewActive_ = false;
    bool sharpenMaskPreviewActive_ = false;
    std::shared_ptr<const RenderedFrame> maskPreviewFrame_;

    DarkroomState state_{};
    EditHistoryLedger history_{};
    int activeToneCurveChannel_ = 0;
    std::shared_ptr<const RenderedFrame> latestEditedFrame_;
    std::shared_ptr<const RenderedFrame> neutralFrame_;

    double zoomScale_ = 1.0;
    bool fitMode_ = true;
    double panX_ = 0.0; double panY_ = 0.0;
    bool comparingBefore_ = false;
    double canvasMargin_ = 0.0;
    int previewLongEdge_ = 2048;
};

}  // namespace rawlab
