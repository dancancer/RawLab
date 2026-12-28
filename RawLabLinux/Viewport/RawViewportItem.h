#pragma once

#include "../Bridge/DevelopWorker.h"
#include "LinuxDmabufSurface.h"

#include <QMetaObject>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

class QSGNode;

namespace rawlab {

class RawViewportItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(double zoomScale READ zoomScale WRITE setZoomScale NOTIFY viewportTransformChanged)
    Q_PROPERTY(bool fitMode READ fitMode WRITE setFitMode NOTIFY viewportTransformChanged)
    Q_PROPERTY(double panX READ panX WRITE setPanX NOTIFY viewportTransformChanged)
    Q_PROPERTY(double panY READ panY WRITE setPanY NOTIFY viewportTransformChanged)
    Q_PROPERTY(double canvasMargin READ canvasMargin WRITE setCanvasMargin NOTIFY viewportTransformChanged)
    Q_PROPERTY(double effectiveFitScale READ effectiveFitScale NOTIFY effectiveFitScaleChanged)
    Q_PROPERTY(QRectF targetImageRect READ targetImageRect NOTIFY targetImageRectChanged)
    Q_PROPERTY(int imageWidth READ imageWidth NOTIFY frameMetadataChanged)
    Q_PROPERTY(int imageHeight READ imageHeight NOTIFY frameMetadataChanged)
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY frameMetadataChanged)
    Q_PROPERTY(bool hasCompareFrame READ hasCompareFrame NOTIFY compareStateChanged)
    Q_PROPERTY(bool splitCompareActive READ splitCompareActive WRITE setSplitCompareActive NOTIFY compareStateChanged)
    Q_PROPERTY(double splitPosition READ splitPosition WRITE setSplitPosition NOTIFY compareStateChanged)
    Q_PROPERTY(bool clippingOverlayVisible READ clippingOverlayVisible WRITE setClippingOverlayVisible NOTIFY clippingOverlayChanged)
    Q_PROPERTY(bool hasClippingMask READ hasClippingMask NOTIFY clippingOverlayChanged)
    Q_PROPERTY(bool hasDetailRoi READ hasDetailRoi NOTIFY detailRoiChanged)
    Q_PROPERTY(quint64 detailRoiParamEpoch READ detailRoiParamEpoch NOTIFY detailRoiChanged)
    Q_PROPERTY(quint64 displayedPhotoEpoch READ displayedPhotoEpoch NOTIFY frameMetadataChanged)
    Q_PROPERTY(quint64 displayedParamEpoch READ displayedParamEpoch NOTIFY frameMetadataChanged)
    Q_PROPERTY(bool dmabufImportCapable READ isDmabufImportCapable NOTIFY dmabufCapabilityChanged)

public:
    explicit RawViewportItem(QQuickItem* parent = nullptr);
    ~RawViewportItem() override;

    bool submitFrame(std::shared_ptr<const RenderedFrame> frame, bool allowEpochOverride = false);
    bool submitCompareFrame(std::shared_ptr<const RenderedFrame> frame);
    void clearCompareFrame();
    bool submitClippingMask(uint64_t photoEpoch, uint64_t paramEpoch, bool isCompare, uint64_t compareToken, bool isNeutral, const QImage& mask);
    bool submitDetailRoi(std::shared_ptr<const DetailRoiFrame> roi);
    void clearDetailRoi();
    void clearFrame(uint64_t newPhotoEpoch);
    QRectF visibleNormalizedRect(double overscanRatio = 0.20) const noexcept;

    double zoomScale() const noexcept { return zoomScale_; }
    void setZoomScale(double scale);

    bool fitMode() const noexcept { return fitMode_; }
    void setFitMode(bool fit);

    double panX() const noexcept { return panX_; }
    void setPanX(double x);

    double panY() const noexcept { return panY_; }
    void setPanY(double y);

    double canvasMargin() const noexcept { return canvasMargin_; }
    void setCanvasMargin(double margin);
    double effectiveFitScale() const noexcept;
    QRectF targetImageRect() const noexcept;

    int imageWidth() const noexcept { return imageWidth_; }
    int imageHeight() const noexcept { return imageHeight_; }
    int logicalWidth() const noexcept { return logicalWidth_; }
    int logicalHeight() const noexcept { return logicalHeight_; }
    bool hasFrame() const noexcept { return hasFrame_; }
    bool hasCompareFrame() const noexcept { return hasCompareFrame_; }
    bool splitCompareActive() const noexcept { return splitCompareActive_; }
    void setSplitCompareActive(bool active);
    double splitPosition() const noexcept { return splitPosition_; }
    void setSplitPosition(double pos);
    bool clippingOverlayVisible() const noexcept { return clippingOverlayVisible_; }
    void setClippingOverlayVisible(bool visible);
    bool hasClippingMask() const noexcept { return hasClippingMask_; }
    bool hasDetailRoi() const noexcept { return hasDetailRoi_; }
    quint64 detailRoiParamEpoch() const noexcept { return detailRoiParamEpoch_; }
    quint64 displayedPhotoEpoch() const noexcept { return displayedPhotoEpoch_; }
    quint64 displayedParamEpoch() const noexcept { return displayedParamEpoch_; }
    bool isDmabufImportCapable() const noexcept { return dmabufImportCapable_.load(std::memory_order_acquire); }
    DmabufContextCaps dmabufContextCaps() const;
    uint64_t zeroCopyUploadCount() const noexcept { return zeroCopyUploadCount_.load(std::memory_order_acquire); }
    uint64_t hostImageUploadCount() const noexcept { return hostImageUploadCount_.load(std::memory_order_acquire); }

    uint64_t highestSubmittedPhotoEpoch() const noexcept;
    uint64_t highestSubmittedParamEpoch() const noexcept;
    std::shared_ptr<const RenderedFrame> submittedFrame() const noexcept;
    std::shared_ptr<const RenderedFrame> submittedCompareFrame() const noexcept;
    std::shared_ptr<const DetailRoiFrame> submittedDetailRoi() const noexcept;

signals:
    void viewportTransformChanged();
    void effectiveFitScaleChanged();
    void targetImageRectChanged();
    void frameMetadataChanged();
    void compareStateChanged();
    void clippingOverlayChanged();
    void detailRoiChanged();
    void frameUploaded(quint64 photoEpoch, quint64 paramEpoch, bool interactive);
    void detailRoiUploaded(quint64 photoEpoch, quint64 paramEpoch);
    void dmabufCapabilityChanged(bool supported);
    void dmabufImportFailed();

protected:
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;

private:
    struct ProbeBridge {
        std::mutex mutex;
        RawViewportItem* item = nullptr;
    };

    void probeAndNotifyDmabufCapability(QQuickWindow* win);
    void handleDmabufImportFailureOnRenderThread();
    static void applyProbedCapsThroughBridge(const std::shared_ptr<ProbeBridge>& bridge, const DmabufContextCaps& caps);
    double computeFitScale(int imgW, int imgH) const noexcept;
    QRectF computeTargetRect(int imgW, int imgH) const noexcept;
    void notifyUploadedOnGuiThread(quint64 photoEpoch, quint64 paramEpoch, bool interactive, int imgW, int imgH, int logW, int logH);
    void notifyRoiUploadedOnGuiThread(quint64 photoEpoch, quint64 paramEpoch);

    mutable std::mutex frameMutex_;
    std::shared_ptr<const RenderedFrame> pendingFrame_;
    std::shared_ptr<const RenderedFrame> displayedFrame_;
    std::shared_ptr<const RenderedFrame> pendingCompareFrame_;
    std::shared_ptr<const RenderedFrame> displayedCompareFrame_;
    std::shared_ptr<const DetailRoiFrame> pendingRoi_;
    std::shared_ptr<const DetailRoiFrame> displayedRoi_;
    QImage pendingClippingMask_;
    QImage displayedClippingMask_;
    uint64_t clippingMaskPhotoEpoch_ = 0u;
    uint64_t clippingMaskParamEpoch_ = 0u;
    bool clippingMaskIsNeutral_ = false;
    QImage pendingBeforeClippingMask_;
    QImage displayedBeforeClippingMask_;
    uint64_t beforeClippingPhotoEpoch_ = 0u;
    uint64_t beforeClippingCompareToken_ = 0u;
    bool frameDirty_ = false;
    bool compareFrameDirty_ = false;
    bool compareClearPending_ = false;
    bool clippingMaskDirty_ = false;
    bool beforeClippingMaskDirty_ = false;
    bool roiDirty_ = false;
    bool roiClearPending_ = false;
    bool clearPending_ = false;
    uint64_t minAcceptedPhotoEpoch_ = 0u;
    uint64_t highestPhotoEpoch_ = 0u;
    uint64_t highestParamEpoch_ = 0u;

    double zoomScale_ = 1.0;
    bool fitMode_ = true;
    double panX_ = 0.0;
    double panY_ = 0.0;
    double canvasMargin_ = 0.0;

    int imageWidth_ = 0;
    int imageHeight_ = 0;
    int logicalWidth_ = 0;
    int logicalHeight_ = 0;
    bool hasFrame_ = false;
    bool hasCompareFrame_ = false;
    bool splitCompareActive_ = false;
    double splitPosition_ = 0.5;
    bool clippingOverlayVisible_ = false;
    bool hasClippingMask_ = false;
    bool hasDetailRoi_ = false;
    quint64 detailRoiParamEpoch_ = 0u;
    quint64 displayedPhotoEpoch_ = 0u;
    quint64 displayedParamEpoch_ = 0u;

    QMetaObject::Connection sgInitConn_;
    QMetaObject::Connection sgInvalidConn_;
    std::shared_ptr<ProbeBridge> probeBridge_;
    mutable std::mutex capsMutex_;
    DmabufContextCaps dmabufCaps_{};
    std::atomic<bool> dmabufProbedOnRenderThread_{false};
    std::atomic<bool> dmabufImportCapable_{false};
    std::atomic<uint64_t> zeroCopyUploadCount_{0u};
    std::atomic<uint64_t> hostImageUploadCount_{0u};
};

}  // namespace rawlab
