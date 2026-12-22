#pragma once

#include "DevelopWorker.h"
#include "../Viewport/RawViewportItem.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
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
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorMessageChanged)
    Q_PROPERTY(int imageWidth READ imageWidth NOTIFY frameInfoChanged)
    Q_PROPERTY(int imageHeight READ imageHeight NOTIFY frameInfoChanged)
    Q_PROPERTY(QString backendName READ backendName NOTIFY frameInfoChanged)
    Q_PROPERTY(int gpuMode READ gpuMode WRITE setGpuMode NOTIFY gpuModeChanged)
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    Q_PROPERTY(quint64 frameEpoch READ frameEpoch NOTIFY frameInfoChanged)
    Q_PROPERTY(quint64 settledEpoch READ settledEpoch NOTIFY frameInfoChanged)

    Q_PROPERTY(QString currentFolderPath READ currentFolderPath NOTIFY folderChanged)
    Q_PROPERTY(QString currentFolderName READ currentFolderName NOTIFY folderChanged)
    Q_PROPERTY(QStringList folderPhotoNames READ folderPhotoNames NOTIFY folderChanged)
    Q_PROPERTY(int currentFolderIndex READ currentFolderIndex NOTIFY folderChanged)

    Q_PROPERTY(double exposureEv READ exposureEv NOTIFY adjustmentsChanged)
    Q_PROPERTY(double exposureMinEv READ exposureMinEv CONSTANT)
    Q_PROPERTY(double exposureMaxEv READ exposureMaxEv CONSTANT)
    Q_PROPERTY(double contrast READ contrast NOTIFY adjustmentsChanged)
    Q_PROPERTY(double highlights READ highlights NOTIFY adjustmentsChanged)
    Q_PROPERTY(double shadows READ shadows NOTIFY adjustmentsChanged)
    Q_PROPERTY(double saturation READ saturation NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool hasModifiedAdjustments READ hasModifiedAdjustments NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool lightGroupModified READ lightGroupModified NOTIFY adjustmentsChanged)
    Q_PROPERTY(bool colorGroupModified READ colorGroupModified NOTIFY adjustmentsChanged)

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
    bool busy() const noexcept { return busy_; }
    QString errorMessage() const { return errorMessage_; }
    int imageWidth() const noexcept { return imageWidth_; }
    int imageHeight() const noexcept { return imageHeight_; }
    QString backendName() const { return backendName_; }
    int gpuMode() const noexcept { return gpuMode_; }
    QString appVersion() const;
    quint64 frameEpoch() const noexcept { return frameEpoch_; }
    quint64 settledEpoch() const noexcept { return settledEpoch_; }

    QString currentFolderPath() const { return currentFolderPath_; }
    QString currentFolderName() const { return currentFolderName_; }
    QStringList folderPhotoNames() const { return folderPhotoNames_; }
    int currentFolderIndex() const noexcept { return currentFolderIndex_; }

    double exposureEv() const noexcept { return params_.exposureEv; }
    double exposureMinEv() const noexcept;
    double exposureMaxEv() const noexcept;
    double contrast() const noexcept { return params_.contrast; }
    double highlights() const noexcept { return params_.highlights; }
    double shadows() const noexcept { return params_.shadows; }
    double saturation() const noexcept { return params_.saturation; }
    bool hasModifiedAdjustments() const noexcept { return !params_.hasNeutralAdjustments(); }
    bool lightGroupModified() const noexcept;
    bool colorGroupModified() const noexcept;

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
    Q_INVOKABLE void clearPhoto();
    Q_INVOKABLE void setGpuMode(int mode);

    Q_INVOKABLE void setExposureEv(double value, bool interactive = false);
    Q_INVOKABLE void setContrast(double value, bool interactive = false);
    Q_INVOKABLE void setHighlights(double value, bool interactive = false);
    Q_INVOKABLE void setShadows(double value, bool interactive = false);
    Q_INVOKABLE void setSaturation(double value, bool interactive = false);
    Q_INVOKABLE void resetAdjustments();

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

signals:
    void photoStateChanged();
    void folderChanged();
    void gpuModeChanged();
    void busyChanged();
    void errorMessageChanged();
    void frameInfoChanged();
    void adjustmentsChanged();
    void viewChanged();
    void comparingBeforeChanged();
    void previewLongEdgeChanged();
    void frameReady(quint64 photoEpoch, quint64 paramEpoch, bool interactive);
    void loadFailed(const QString& message);

private:
    static QString backendToString(int backend);

    void scheduleRender(bool interactive);
    void scheduleNeutralCompareRender();
    void handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame);
    void handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message);
    void setBusy(bool value);
    void setErrorMessage(const QString& message);
    void syncViewportTransform();
    void scanDirectoryEntries(const QString& dirPath);
    void syncParentFolderForFile(const QString& filePath);

    std::unique_ptr<DevelopWorker> worker_;
    QPointer<RawViewportItem> viewport_;
    QTimer settleTimer_;

    bool hasPhoto_ = false;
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
    QString backendName_ = QStringLiteral("CPU");
    int gpuMode_ = static_cast<int>(SONY2FUJI_GPU_AUTO);

    uint64_t photoEpoch_ = 0u;
    uint64_t paramEpoch_ = 0u;
    quint64 frameEpoch_ = 0u;
    quint64 settledEpoch_ = 0u;
    uint64_t neutralRequestEpoch_ = 0u;

    SdrDevelopParams params_{};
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
