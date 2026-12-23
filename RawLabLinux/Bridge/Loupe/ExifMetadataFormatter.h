#pragma once

#include <QJsonObject>
#include <QString>

namespace rawlab {

struct ExifSummary {
    bool valid = false;
    QString cameraText;
    QString lensText;
    QString focalLengthText;
    QString apertureText;
    QString shutterText;
    QString isoText;
    QString exposureBiasText;
    QString captureDateText;
    QString fileFormatBadge;
    QString fileSizeText;
};

class ExifMetadataFormatter {
public:
    static ExifSummary inspectPhoto(const QString& photoPath, bool isRaster);
    static ExifSummary formatFromJson(
        const QJsonObject& rawExif,
        const QString& photoPath,
        bool isRaster,
        qint64 fileBytes
    );
    static QString formatDimensionsMp(int width, int height);
    static QString formatFileSize(qint64 bytes);
};

}  // namespace rawlab
