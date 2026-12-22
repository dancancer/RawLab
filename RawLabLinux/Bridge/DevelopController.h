#pragma once

#include "CatalogModels.h"
#include "DevelopWorker.h"
#include "EditStoreBridge.h"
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
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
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
    Q_PROPERTY(double wbTempKelvin READ wbTempKelvin NOTIFY adjustmentsChanged)
    Q_PROPERTY(double wbTint READ wbTint NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool hasAsShotWb READ hasAsShotWb NOTIFY frameInfoChanged)

    Q_PROPERTY(QString lookKind READ lookKind NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString lookId READ lookId NOTIFY adjustmentsChanged)
    Q_PROPERTY(double lookStrength READ lookStrength NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString activeLookTitle READ activeLookTitle NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantList bundledLooks READ bundledLooks NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList masterRecipes READ masterRecipes NOTIFY catalogChanged)
    Q_PROPERTY(bool lutAssetsAvailable READ lutAssetsAvailable NOTIFY catalogChanged)

    Q_PROPERTY(bool analogAvailable READ analogAvailable NOTIFY catalogChanged)
    Q_PROPERTY(QVariantMap analogCatalog READ analogCatalog NOTIFY catalogChanged)
    Q_PROPERTY(QVariantMap analogDiffusion READ analogDiffusion NOTIFY adjustmentsChanged)
    Q_PROPERTY(QVariantMap analogFilm READ analogFilm NOTIFY adjustmentsChanged)

    Q_PROPERTY(int processingVersion READ processingVersion NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool rawDetail READ rawDetail NOTIFY adjustmentsChanged)
    Q_PROPERTY(int exposureMode READ exposureMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(int x3fMode READ x3fMode NOTIFY adjustmentsChanged)
    Q_PROPERTY(QString processingSummaryText READ processingSummaryText NOTIFY adjustmentsChanged)

    Q_PROPERTY(bool hasModifiedAdjustments READ hasModifiedAdjustments NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool looksGroupModified READ looksGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool lightGroupModified READ lightGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool colorGroupModified READ colorGroupModified NOTIFY adjustmentsChanged)

    Q_PROPERTY(bool histogramCollapsed READ histogramCollapsed WRITE setHistogramCollapsed NOTIFY histogramUiChanged)
    Q_PROPERTY(bool shadowClipped READ shadowClipped NOTIFY frameInfoChanged)
    Q_PROPERTY(bool highlightClipped READ highlightClipped NOTIFY frameInfoChanged)

    Q_PROPERTY(QString saveStatusText READ saveStatusText NOTIFY persistenceChanged)
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportStateChanged)
    Q_PROPERTY(QString exportStatusMessage READ exportStatusMessage NOTIFY exportStateChanged)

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
    bool busy() const noexcept { return busy_; }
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
    bool hasAsShotWb() const noexcept { return hasAsShotWb_; }

    QString lookKind() const { return state_.lookKind; }
    QString lookId() const { return state_.lookId; }
    double lookStrength() const noexcept { return state_.params.lookStrength; }
    QString activeLookTitle() const;
    QVariantList bundledLooks() const { return catalog_.bundledLooksVariant(); }
    QVariantList masterRecipes() const { return catalog_.masterRecipesVariant(); }
    bool lutAssetsAvailable() const noexcept { return catalog_.lutAssetsAvailable(); }

    bool analogAvailable() const noexcept { return catalog_.analogAvailable(); }
    QVariantMap analogCatalog() const { return catalog_.analogCatalogVariant(); }
    QVariantMap analogDiffusion() const { return state_.opticalDiffusion.toVariantMap(); }
    QVariantMap analogFilm() const { return state_.filmEmulsion.toVariantMap(); }

    int processingVersion() const noexcept { return static_cast<int>(state_.params.processingVersion); }
    bool rawDetail() const noexcept { return state_.params.rawDetail; }
    int exposureMode() const noexcept { return static_cast<int>(state_.params.exposureMode); }
    int x3fMode() const noexcept { return static_cast<int>(state_.params.x3fMode); }
    QString processingSummaryText() const;

    bool hasModifiedAdjustments() const noexcept { return !state_.isNeutral(); }
    bool looksGroupModified() const noexcept;
    bool lightGroupModified() const noexcept;
    bool colorGroupModified() const noexcept;

    bool histogramCollapsed() const noexcept { return histogramCollapsed_; }
    bool shadowClipped() const noexcept { return shadowClipped_; }
    bool highlightClipped() const noexcept { return highlightClipped_; }
    QString saveStatusText() const { return saveStatusText_; }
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
    Q_INVOKABLE void setWbTempKelvin(double kelvin, bool interactive = false);
    Q_INVOKABLE void setWbTint(double tint, bool interactive = false);

    Q_INVOKABLE void setNeutralLook();
    Q_INVOKABLE void applyBundledLook(const QString& lookId);
    Q_INVOKABLE void applyMasterRecipe(const QString& recipeId);
    Q_INVOKABLE void setLookStrength(double value, bool interactive = false);
    Q_INVOKABLE void updateAnalogOpticalDiffusion(const QVariantMap& patch, bool interactive = false);
    Q_INVOKABLE void updateAnalogFilmEmulsion(const QVariantMap& patch, bool interactive = false);
    Q_INVOKABLE void refreshAnalogAvailability();

    Q_INVOKABLE void setProcessingVersion(int version);
    Q_INVOKABLE void setRawDetail(bool enabled);
    Q_INVOKABLE void setExposureMode(int mode);
    Q_INVOKABLE void setX3fMode(int mode);
    Q_INVOKABLE void resetAdjustments();

    Q_INVOKABLE void setHistogramCollapsed(bool collapsed);
    Q_INVOKABLE void attachHistogram(rawlab::HistogramItem* histogram);

    Q_INVOKABLE void setDataDir(const QString& dirPath);
    Q_INVOKABLE bool flushPendingSave();

    Q_INVOKABLE QVariantMap estimateJpegSize(int quality, int colorSpace, int longEdge) const;
    Q_INVOKABLE QString defaultExportPath(int format) const;
    Q_INVOKABLE void startExport(
        const QString& outputPath,
        int format,
        int colorSpace,
        int jpegQuality,
        int tiffCompression,
        int longEdge,
        int outputSharpening,
        bool includeLocation,
        bool includeSerials
    );

    Q_INVOKABLE void toggleFitActual();
    Q_INVOKABLE void setActualSize();
    Q_INVOKABLE void setZoomScale(double scale);
    Q_INVOKABLE void zoomAt(double scale, double anchorX, double anchorY, double viewportWidth, double viewportHeight);
    Q_INVOKABLE void panBy(double dx, double dy);
    Q_INVOKABLE void setComparingBefore(bool comparing);
    Q_INVOKABLE void setCanvasMargin(double margin);
    Q_INVOKABLE void setPreviewLongEdge(int edge);
    Q_INVOKABLE void attachViewport(rawlab::RawViewportItem* viewport);
    Q_INVOKABLE QString trKey(const QString& key) const;

    uint64_t currentPhotoEpoch() const noexcept { return photoEpoch_; }
    uint64_t currentParamEpoch() const noexcept { return paramEpoch_; }
    const DevelopWorker& worker() const noexcept { return *worker_; }
    DevelopWorker& worker() noexcept { return *worker_; }
    const DarkroomState& darkroomState() const noexcept { return state_; }
    const CatalogRepository& catalog() const noexcept { return catalog_; }
    const WorkspaceFolderModel& workspaceModel() const noexcept { return workspaceModel_; }
    std::shared_ptr<const RenderedFrame> latestFrame() const noexcept { return latestEditedFrame_; }
    bool drainPendingSaves(int timeoutMs = 5000);
    void checkExternalStoreNow();
    void setAutoSaveTimerEnabled(bool enabled);

signals:
    void photoStateChanged();
    void folderChanged();
    void externalReloadChanged();
    void gpuModeChanged();
    void busyChanged();
    void errorMessageChanged();
    void frameInfoChanged();
    void adjustmentsChanged();
    void catalogChanged();
    void histogramUiChanged();
    void persistenceChanged();
    void exportStateChanged();
    void exportFinished(bool success, const QString& outputPath, const QString& message);
    void viewChanged();
    void comparingBeforeChanged();
    void previewLongEdgeChanged();
    void frameReady(quint64 photoEpoch, quint64 paramEpoch, bool interactive);
    void loadFailed(const QString& message);

private:
    static QString backendToString(int backend);

    void scheduleRender(bool interactive);
    void scheduleNeutralCompareRender();
    void scheduleSave(bool interactive);
    void enqueueAsyncSaveCurrent();
    bool flushPendingSaveInternal(bool emitSignals);
    void initWorkspaceAndWatcher();
    void syncFolderViewFieldsFromWorkspace();
    void handleExternalEditsSignal();
    void handleExternalPresetsSignal();
    void evaluateExternalEditsChange();
    void applyExternalStateToEditor(const DarkroomState& diskState, bool notifySynced);
    void handleAsyncSaveCompleted(
        uint64_t epoch,
        const QString& photoPath,
        bool ok,
        bool skipped,
        const EditWriteStamp& writeStamp,
        const QString& error,
        uint64_t savedPhotoEpoch,
        uint64_t savedGeneration,
        const DarkroomState& stateSnapshot
    );
    void handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame);
    void handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message);
    void handleExportFinished(uint64_t exportId, bool success, const QString& outputPath, const QString& message, quint64 bytesWritten);
    void setBusy(bool value);
    void setErrorMessage(const QString& message);
    void syncViewportTransform();
    void syncHistogramFromFrame(const std::shared_ptr<const RenderedFrame>& frame);
    void scanDirectoryEntries(const QString& dirPath);
    void syncParentFolderForFile(const QString& filePath);
    void clearRecipeAdjustmentsIfNeeded();

    std::unique_ptr<DevelopWorker> worker_;
    QPointer<RawViewportItem> viewport_;
    QPointer<HistogramItem> histogram_;
    QTimer settleTimer_;
    QTimer saveTimer_;
    CatalogRepository catalog_;
    EditStoreBridge editStore_;
    WorkspaceFolderModel workspaceModel_;
    std::unique_ptr<ExternalStoreWatcher> storeWatcher_;

    bool hasPhoto_ = false;
    bool isRasterPhoto_ = false;
    bool isX3fPhoto_ = false;
    QString currentPath_;
    QString fileName_;
    QString currentFolderPath_;
    QString currentFolderName_;
    QStringList folderPhotoPaths_;
    QStringList folderPhotoNames_;
    int currentFolderIndex_ = -1;
    bool busy_ = false;
    QString errorMessage_;
    int imageWidth_ = 0;
    int imageHeight_ = 0;
    uint32_t nativeWidth_ = 0u;
    uint32_t nativeHeight_ = 0u;
    QString backendName_ = QStringLiteral("CPU");
    int gpuMode_ = static_cast<int>(SONY2FUJI_GPU_AUTO);

    bool hasAsShotWb_ = false;
    float asShotTempKelvin_ = 6500.0f;
    float asShotTint_ = 0.0f;
    bool histogramCollapsed_ = false;
    bool shadowClipped_ = false;
    bool highlightClipped_ = false;

    bool dirtySave_ = false;
    uint64_t editGeneration_ = 0u;
    uint64_t lastCommittedGeneration_ = 0u;
    bool autoSaveTimerEnabled_ = true;
    bool deferredExternalEditsCheck_ = false;
    bool externalReloadBannerVisible_ = false;
    QString externalReloadMessage_;
    DarkroomState lastCommittedState_{};
    DarkroomState pendingExternalState_{};
    bool hasPendingExternalState_ = false;
    QString saveStatusText_;
    bool exporting_ = false;
    uint32_t pendingExports_ = 0u;
    QString exportStatusMessage_;
    uint64_t nextExportId_ = 0u;

    uint64_t photoEpoch_ = 0u;
    uint64_t paramEpoch_ = 0u;
    quint64 frameEpoch_ = 0u;
    quint64 settledEpoch_ = 0u;
    uint64_t neutralRequestEpoch_ = 0u;

    DarkroomState state_{};
    std::shared_ptr<const RenderedFrame> latestEditedFrame_;
    std::shared_ptr<const RenderedFrame> neutralFrame_;

    double zoomScale_ = 1.0;
    bool fitMode_ = true;
    double panX_ = 0.0;
    double panY_ = 0.0;
    bool comparingBefore_ = false;
    double canvasMargin_ = 0.0;
    int previewLongEdge_ = 2048;
};

}  // namespace rawlab
