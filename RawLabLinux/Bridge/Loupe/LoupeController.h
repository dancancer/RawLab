#pragma once

#include "ExifMetadataFormatter.h"
#include "../DevelopWorker.h"
#include "../../Viewport/LinuxColorMonitor.h"
#include "sony2fuji_c.h"

#include <QObject>
#include <QString>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>

namespace rawlab {

class DevelopController;

class LoupeController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    // Display Color Management & Soft-Proofing
    Q_PROPERTY(int displayProfileMode READ displayProfileMode NOTIFY colorProfileChanged)
    Q_PROPERTY(QString customDisplayIccPath READ customDisplayIccPath NOTIFY colorProfileChanged)
    Q_PROPERTY(QString windowingProtocol READ windowingProtocol NOTIFY colorProfileChanged)
    Q_PROPERTY(QString detectedDisplayProfile READ detectedDisplayProfile NOTIFY colorProfileChanged)
    Q_PROPERTY(QString activeDisplayProfileLabel READ activeDisplayProfileLabel NOTIFY colorProfileChanged)
    Q_PROPERTY(bool softProofEnabled READ softProofEnabled NOTIFY colorProfileChanged)
    Q_PROPERTY(int softProofGamut READ softProofGamut NOTIFY colorProfileChanged)
    Q_PROPERTY(QString customProofIccPath READ customProofIccPath NOTIFY colorProfileChanged)
    Q_PROPERTY(QString activeProofLabel READ activeProofLabel NOTIFY colorProfileChanged)
    Q_PROPERTY(QString statusBarColorLabel READ statusBarColorLabel NOTIFY colorProfileChanged)
    Q_PROPERTY(QString softProofBannerText READ softProofBannerText NOTIFY colorProfileChanged)
    Q_PROPERTY(QString colorErrorMessage READ colorErrorMessage NOTIFY colorProfileChanged)

    // Highlight / Shadow Clipping Warnings (J)
    Q_PROPERTY(bool clippingWarningsEnabled READ clippingWarningsEnabled NOTIFY clippingChanged)
    Q_PROPERTY(quint32 shadowClipCount READ shadowClipCount NOTIFY clippingChanged)
    Q_PROPERTY(quint32 highlightClipCount READ highlightClipCount NOTIFY clippingChanged)
    Q_PROPERTY(QString shadowClipPctText READ shadowClipPctText NOTIFY clippingChanged)
    Q_PROPERTY(QString highlightClipPctText READ highlightClipPctText NOTIFY clippingChanged)

    // Before / After Split-View Comparison (Y)
    Q_PROPERTY(bool splitCompareActive READ splitCompareActive NOTIFY splitCompareChanged)
    Q_PROPERTY(double splitPosition READ splitPosition WRITE setSplitPosition NOTIFY splitCompareChanged)

    // EXIF Capture Details (I)
    Q_PROPERTY(bool hasExifMetadata READ hasExifMetadata NOTIFY metadataChanged)
    Q_PROPERTY(QString cameraText READ cameraText NOTIFY metadataChanged)
    Q_PROPERTY(QString lensText READ lensText NOTIFY metadataChanged)
    Q_PROPERTY(QString focalLengthText READ focalLengthText NOTIFY metadataChanged)
    Q_PROPERTY(QString apertureText READ apertureText NOTIFY metadataChanged)
    Q_PROPERTY(QString shutterText READ shutterText NOTIFY metadataChanged)
    Q_PROPERTY(QString isoText READ isoText NOTIFY metadataChanged)
    Q_PROPERTY(QString exposureBiasText READ exposureBiasText NOTIFY metadataChanged)
    Q_PROPERTY(QString captureDateText READ captureDateText NOTIFY metadataChanged)
    Q_PROPERTY(QString dimensionsMpText READ dimensionsMpText NOTIFY metadataChanged)
    Q_PROPERTY(QString fileFormatBadge READ fileFormatBadge NOTIFY metadataChanged)
    Q_PROPERTY(QString fileSizeText READ fileSizeText NOTIFY metadataChanged)

    // AF Focus Point Overlay (Shift+F)
    Q_PROPERTY(bool focusOverlayEnabled READ focusOverlayEnabled NOTIFY focusPointChanged)
    Q_PROPERTY(bool focusPointAvailable READ focusPointAvailable NOTIFY focusPointChanged)
    Q_PROPERTY(bool focusPointVisible READ focusPointVisible NOTIFY focusPointChanged)
    Q_PROPERTY(bool focusHasBox READ focusHasBox NOTIFY focusPointChanged)
    Q_PROPERTY(double focusNormX READ focusNormX NOTIFY focusPointChanged)
    Q_PROPERTY(double focusNormY READ focusNormY NOTIFY focusPointChanged)
    Q_PROPERTY(double focusNormWidth READ focusNormWidth NOTIFY focusPointChanged)
    Q_PROPERTY(double focusNormHeight READ focusNormHeight NOTIFY focusPointChanged)
    Q_PROPERTY(QString focusSourceLabel READ focusSourceLabel NOTIFY focusPointChanged)
    Q_PROPERTY(QString focusStatusMessage READ focusStatusMessage NOTIFY focusPointChanged)

public:
    explicit LoupeController(DevelopController* owner);

    void setDataDir(const QString& dirPath);
    void onPhotoOpened(const QString& photoPath, bool isRaster);
    void onPhotoCleared();
    void onGeometryOrLensChanged();
    void onProcessingSettingsChanged();
    void onFrameSettled(const std::shared_ptr<const RenderedFrame>& frame);
    void onSplitBeforeFrameReady(const std::shared_ptr<const RenderedFrame>& frame);
    void onClippingMaskReady(uint64_t photoEpoch, uint64_t paramEpoch, bool isCompare, uint64_t compareToken, bool isNeutral, const QImage& mask);
    void syncViewportState();
    Q_INVOKABLE bool handleEscape();
    uint64_t nextSplitCompareToken() noexcept { return ++splitCompareToken_; }
    uint64_t currentSplitCompareToken() const noexcept { return splitCompareToken_; }

    DisplayColorPipelineConfig colorPipelineConfig() const { return colorMonitor_.buildPipelineConfig(); }
    const std::shared_ptr<const RenderedFrame>& splitBeforeFrame() const noexcept { return splitBeforeFrame_; }

    int displayProfileMode() const noexcept { return static_cast<int>(colorMonitor_.displayMode()); }
    QString customDisplayIccPath() const { return colorMonitor_.customDisplayIccPath(); }
    QString windowingProtocol() const { return colorMonitor_.windowingProtocol(); }
    QString detectedDisplayProfile() const { return colorMonitor_.detectedProfileName(); }
    QString activeDisplayProfileLabel() const { return colorMonitor_.activeDisplayLabel(); }
    bool softProofEnabled() const noexcept { return colorMonitor_.softProofEnabled(); }
    int softProofGamut() const noexcept { return static_cast<int>(colorMonitor_.softProofGamut()); }
    QString customProofIccPath() const { return colorMonitor_.customProofIccPath(); }
    QString activeProofLabel() const { return colorMonitor_.activeProofLabel(); }
    QString statusBarColorLabel() const;
    QString softProofBannerText() const;
    QString colorErrorMessage() const { return colorErrorMessage_; }

    bool clippingWarningsEnabled() const noexcept { return clippingWarningsEnabled_; }
    quint32 shadowClipCount() const noexcept { return shadowClipCount_; }
    quint32 highlightClipCount() const noexcept { return highlightClipCount_; }
    QString shadowClipPctText() const;
    QString highlightClipPctText() const;

    bool splitCompareActive() const noexcept { return splitCompareActive_; }
    double splitPosition() const noexcept { return splitPosition_; }

    bool hasExifMetadata() const noexcept { return exif_.valid; }
    QString cameraText() const;
    QString lensText() const;
    QString focalLengthText() const { return exif_.focalLengthText; }
    QString apertureText() const { return exif_.apertureText; }
    QString shutterText() const { return exif_.shutterText; }
    QString isoText() const { return exif_.isoText; }
    QString exposureBiasText() const { return exif_.exposureBiasText; }
    QString captureDateText() const { return exif_.captureDateText; }
    QString dimensionsMpText() const;
    QString fileFormatBadge() const { return exif_.fileFormatBadge; }
    QString fileSizeText() const { return exif_.fileSizeText; }

    bool focusOverlayEnabled() const noexcept { return focusOverlayEnabled_; }
    bool focusPointAvailable() const noexcept { return focusInfo_.available != 0; }
    bool focusPointVisible() const noexcept { return focusProj_.visible != 0; }
    bool focusHasBox() const noexcept { return focusProj_.has_box != 0; }
    double focusNormX() const noexcept { return focusProj_.norm_x; }
    double focusNormY() const noexcept { return focusProj_.norm_y; }
    double focusNormWidth() const noexcept { return focusProj_.norm_width; }
    double focusNormHeight() const noexcept { return focusProj_.norm_height; }
    QString focusSourceLabel() const;
    QString focusStatusMessage() const;

    Q_INVOKABLE void refreshSystemColorProfile();
    Q_INVOKABLE void setDisplayProfileMode(int mode);
    Q_INVOKABLE bool loadCustomDisplayIcc(const QString& path);
    Q_INVOKABLE bool loadCustomDisplayIccUrl(const QUrl& url);
    Q_INVOKABLE void setSoftProofEnabled(bool enabled);
    Q_INVOKABLE void toggleSoftProof();
    Q_INVOKABLE void setSoftProofGamut(int gamut);
    Q_INVOKABLE bool loadCustomProofIcc(const QString& path);
    Q_INVOKABLE bool loadCustomProofIccUrl(const QUrl& url);

    Q_INVOKABLE void setClippingWarningsEnabled(bool enabled);
    Q_INVOKABLE void toggleClippingWarnings();

    Q_INVOKABLE void setSplitCompareActive(bool active);
    Q_INVOKABLE void toggleSplitCompare();
    Q_INVOKABLE void setSplitPosition(double pos);
    Q_INVOKABLE void resetSplitPosition();

    Q_INVOKABLE void setFocusOverlayEnabled(bool enabled);
    Q_INVOKABLE void toggleFocusOverlay();

signals:
    void colorProfileChanged();
    void clippingChanged();
    void splitCompareChanged();
    void metadataChanged();
    void focusPointChanged();

private:
    void applyColorPipelineChange();
    void updateFocusPointProjection();
    void requestOnDemandClippingForFrame(const std::shared_ptr<const RenderedFrame>& frame, bool isCompare);

    DevelopController* owner_ = nullptr;
    LinuxColorMonitor colorMonitor_{};
    QString colorErrorMessage_;

    struct ClippingFallbackKey {
        uint64_t photoEpoch = 0u;
        uint64_t paramEpoch = 0u;
        uint64_t compareToken = 0u;
        bool isNeutral = false;
        bool isCompare = false;
        bool valid = false;

        bool operator==(const ClippingFallbackKey& o) const noexcept {
            return valid && o.valid && photoEpoch == o.photoEpoch && paramEpoch == o.paramEpoch &&
                   compareToken == o.compareToken && isNeutral == o.isNeutral && isCompare == o.isCompare;
        }
    };

    bool clippingWarningsEnabled_ = false;
    quint32 shadowClipCount_ = 0u;
    quint32 highlightClipCount_ = 0u;
    quint32 totalAnalyzedPixels_ = 0u;
    ClippingFallbackKey lastAfterClipFallback_{};
    ClippingFallbackKey lastBeforeClipFallback_{};
    ClippingFallbackKey scheduledAfterClipFallback_{};
    ClippingFallbackKey scheduledBeforeClipFallback_{};

    bool splitCompareActive_ = false;
    double splitPosition_ = 0.5;
    uint64_t splitCompareToken_ = 0u;
    std::shared_ptr<const RenderedFrame> splitBeforeFrame_;

    ExifSummary exif_{};
    bool focusOverlayEnabled_ = false;
    sony2fuji_focus_point_info focusInfo_{};
    sony2fuji_focus_point_projection focusProj_{};
};

}  // namespace rawlab
