#pragma once

#include "sony2fuji_c.h"

#include <QColorSpace>
#include <QImage>
#include <QString>

#include <cstdint>

namespace rawlab {

enum class DisplayProfileMode : int {
    AutoSystem = 0,
    StandardSRgb = 1,
    DisplayP3 = 2,
    AdobeRgb = 3,
    CustomIcc = 4
};

enum class SoftProofGamut : int {
    SRgb = 0,
    DisplayP3 = 1,
    AdobeRgb = 2,
    ProPhotoRgb = 3,
    CustomIcc = 4
};

struct DisplayColorPipelineConfig {
    uint32_t lutoolsExportColorSpace = static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB);
    QColorSpace renderedColorSpace{QColorSpace::SRgb};
    QColorSpace customProofColorSpace{};
    QColorSpace monitorColorSpace{QColorSpace::SRgb};
    bool needsProofTransform = false;
    bool needsMonitorTransform = false;

    bool operator==(const DisplayColorPipelineConfig& o) const noexcept {
        return lutoolsExportColorSpace == o.lutoolsExportColorSpace &&
               needsProofTransform == o.needsProofTransform &&
               needsMonitorTransform == o.needsMonitorTransform &&
               renderedColorSpace == o.renderedColorSpace &&
               customProofColorSpace == o.customProofColorSpace &&
               monitorColorSpace == o.monitorColorSpace;
    }
    bool operator!=(const DisplayColorPipelineConfig& o) const noexcept { return !(*this == o); }

    bool requiresGamutBackup() const noexcept {
        return needsProofTransform || needsMonitorTransform;
    }

    bool requiresPreviewSrgbTransform() const noexcept {
        return needsProofTransform ||
               (monitorColorSpace.isValid() && monitorColorSpace != QColorSpace(QColorSpace::SRgb));
    }

    QImage transformToDisplay(QImage src) const;
    QImage transformPreviewSrgbToDisplay(QImage src) const;
};

class LinuxColorMonitor {
public:
    LinuxColorMonitor();

    void setDataDir(const QString& dirPath);
    void refreshSystemProfile();

    DisplayProfileMode displayMode() const noexcept { return displayMode_; }
    bool setDisplayMode(DisplayProfileMode mode);

    QString customDisplayIccPath() const { return customDisplayIccPath_; }
    bool loadCustomDisplayIcc(const QString& path, QString* errorOut = nullptr);

    bool softProofEnabled() const noexcept { return softProofEnabled_; }
    void setSoftProofEnabled(bool enabled);

    SoftProofGamut softProofGamut() const noexcept { return softProofGamut_; }
    bool setSoftProofGamut(SoftProofGamut gamut);

    QString customProofIccPath() const { return customProofIccPath_; }
    bool loadCustomProofIcc(const QString& path, QString* errorOut = nullptr);

    QString windowingProtocol() const { return windowingProtocol_; }
    QString detectedProfileName() const { return detectedProfileName_; }
    QString detectedSourceKind() const { return detectedSourceKind_; }
    QString activeDisplayLabel() const;
    QString activeProofLabel() const;
    QString lastError() const { return lastError_; }

    DisplayColorPipelineConfig buildPipelineConfig() const;

    static bool loadIccProfileFile(
        const QString& path,
        QColorSpace& outColorSpace,
        QString& outDescription,
        QString* errorOut = nullptr
    );

private:
    void loadPersistedPrefs();
    void savePersistedPrefs() const;
    QColorSpace resolveEffectiveMonitorColorSpace() const;

    QString dataDir_;
    QString windowingProtocol_;
    QString detectedProfileName_;
    QString detectedSourceKind_;
    QColorSpace detectedColorSpace_{QColorSpace::SRgb};
    bool hasDetectedCustomIcc_ = false;

    DisplayProfileMode displayMode_ = DisplayProfileMode::AutoSystem;
    QString customDisplayIccPath_;
    QString customDisplayIccName_;
    QColorSpace customDisplayColorSpace_{};

    bool softProofEnabled_ = false;
    SoftProofGamut softProofGamut_ = SoftProofGamut::SRgb;
    QString customProofIccPath_;
    QString customProofIccName_;
    QColorSpace customProofColorSpace_{};

    QString lastError_;
};

}  // namespace rawlab
