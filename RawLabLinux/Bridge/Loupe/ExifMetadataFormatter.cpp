#include "ExifMetadataFormatter.h"
#include "sony2fuji_c.h"

#include <QFileInfo>
#include <QJsonDocument>

#include <cmath>

namespace rawlab {
namespace {

bool parseRational(const QString& raw, double& outVal, qint64* outNum = nullptr, qint64* outDen = nullptr) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) return false;
    const int slash = s.indexOf(QLatin1Char('/'));
    if (slash < 0) {
        bool ok = false;
        const double v = s.toDouble(&ok);
        if (!ok || !std::isfinite(v)) return false;
        outVal = v;
        if (outNum) *outNum = qRound64(v);
        if (outDen) *outDen = 1;
        return true;
    }
    bool okN = false;
    bool okD = false;
    const qint64 num = s.left(slash).trimmed().toLongLong(&okN);
    const qint64 den = s.mid(slash + 1).trimmed().toLongLong(&okD);
    if (!okN || !okD || den == 0) return false;
    const double v = static_cast<double>(num) / static_cast<double>(den);
    if (!std::isfinite(v)) return false;
    outVal = v;
    if (outNum) *outNum = num;
    if (outDen) *outDen = den;
    return true;
}

QString joinDeduplicated(const QString& make, const QString& model) {
    const QString a = make.trimmed();
    const QString b = model.trimmed();
    if (a.isEmpty()) return b;
    if (b.isEmpty()) return a;
    if (b.startsWith(a, Qt::CaseInsensitive)) return b;
    return QStringLiteral("%1 %2").arg(a, b);
}

QString formatCleanNumber(double v, int maxDecimals) {
    if (!std::isfinite(v)) return {};
    if (std::abs(v - std::round(v)) < 0.04) {
        return QString::number(qRound64(v));
    }
    QString s = QString::number(v, 'f', maxDecimals);
    while (s.contains(QLatin1Char('.')) && (s.endsWith(QLatin1Char('0')) || s.endsWith(QLatin1Char('.')))) {
        const bool dot = s.endsWith(QLatin1Char('.'));
        s.chop(1);
        if (dot) break;
    }
    return s;
}

QString formatShutterSpeed(const QString& exposureTimeStr) {
    double secs = 0.0;
    qint64 num = 0;
    qint64 den = 1;
    if (!parseRational(exposureTimeStr, secs, &num, &den) || secs <= 0.0) {
        return {};
    }
    if (secs >= 0.49) {
        return formatCleanNumber(secs, 1) + QStringLiteral(" s");
    }
    const qint64 inv = std::max<qint64>(1, qRound64(1.0 / secs));
    return QStringLiteral("1/%1 s").arg(inv);
}

QString formatAperture(const QString& fNumberStr) {
    double f = 0.0;
    if (!parseRational(fNumberStr, f) || f <= 0.0) return {};
    return QStringLiteral("f/%1").arg(formatCleanNumber(f, 1));
}

QString formatFocalLength(const QString& focalStr, const QString& eq35Str) {
    double mm = 0.0;
    if (!parseRational(focalStr, mm) || mm <= 0.0) return {};
    const QString base = formatCleanNumber(mm, 1) + QStringLiteral(" mm");
    bool ok35 = false;
    const int eq35 = eq35Str.trimmed().toInt(&ok35);
    if (ok35 && eq35 > 0 && std::abs(static_cast<double>(eq35) - mm) >= 2.0) {
        return QStringLiteral("%1 (%2mm)").arg(base).arg(eq35);
    }
    return base;
}

QString formatIso(const QJsonObject& obj) {
    for (const char* key : {"PhotographicSensitivity", "RecommendedExposureIndex", "StandardOutputSensitivity", "ISOSpeed"}) {
        const QJsonValue val = obj.value(QString::fromLatin1(key));
        if (val.isDouble()) {
            const int v = static_cast<int>(std::llround(val.toDouble()));
            if (v > 0) return QStringLiteral("ISO %1").arg(v);
        }
        const QString s = val.toString().trimmed();
        bool ok = false;
        const int v = s.toInt(&ok);
        if (ok && v > 0) {
            return QStringLiteral("ISO %1").arg(v);
        }
    }
    return {};
}

QString formatExposureBias(const QString& biasStr) {
    double ev = 0.0;
    if (!parseRational(biasStr, ev) || std::abs(ev) < 0.04) return {};
    const QString num = formatCleanNumber(std::abs(ev), 1);
    return QStringLiteral("%1%2 EV").arg(ev > 0.0 ? QStringLiteral("+") : QStringLiteral("-"), num);
}

QString formatCaptureDate(const QJsonObject& obj) {
    QString dt = obj.value(QStringLiteral("DateTimeOriginal")).toString().trimmed();
    if (dt.isEmpty()) dt = obj.value(QStringLiteral("DateTime")).toString().trimmed();
    if (dt.size() >= 10 && dt.at(4) == QLatin1Char(':') && dt.at(7) == QLatin1Char(':')) {
        dt[4] = QLatin1Char('-');
        dt[7] = QLatin1Char('-');
    }
    const QString offset = obj.value(QStringLiteral("OffsetTimeOriginal")).toString().trimmed();
    if (!dt.isEmpty() && !offset.isEmpty() && !dt.contains(offset)) {
        dt.append(QLatin1Char(' ')).append(offset);
    }
    return dt;
}

QString buildFormatBadge(const QString& photoPath, bool isRaster) {
    const QString ext = QFileInfo(photoPath).suffix().toUpper();
    if (ext.isEmpty()) return isRaster ? QStringLiteral("IMG") : QStringLiteral("RAW");
    if (isRaster) {
        if (ext == QStringLiteral("JPG")) return QStringLiteral("JPEG");
        if (ext == QStringLiteral("TIF")) return QStringLiteral("TIFF");
        return ext;
    }
    if (ext == QStringLiteral("DNG")) return QStringLiteral("DNG");
    return QStringLiteral("RAW · %1").arg(ext);
}

}  // namespace

QString ExifMetadataFormatter::formatFileSize(qint64 bytes) {
    if (bytes <= 0) return {};
    if (bytes >= 1024LL * 1024LL) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 KB").arg(std::max<qint64>(1, qRound64(static_cast<double>(bytes) / 1024.0)));
}

QString ExifMetadataFormatter::formatDimensionsMp(int width, int height) {
    if (width <= 0 || height <= 0) return {};
    const double mp = (static_cast<double>(width) * static_cast<double>(height)) / 1000000.0;
    if (mp >= 0.5) {
        return QStringLiteral("%1 × %2 · %3 MP").arg(width).arg(height).arg(mp, 0, 'f', 1);
    }
    return QStringLiteral("%1 × %2").arg(width).arg(height);
}

ExifSummary ExifMetadataFormatter::formatFromJson(
    const QJsonObject& rawExif,
    const QString& photoPath,
    bool isRaster,
    qint64 fileBytes
) {
    ExifSummary s{};
    s.fileFormatBadge = buildFormatBadge(photoPath, isRaster);
    s.fileSizeText = formatFileSize(fileBytes);
    s.cameraText = joinDeduplicated(
        rawExif.value(QStringLiteral("Make")).toString(),
        rawExif.value(QStringLiteral("Model")).toString()
    );
    s.lensText = joinDeduplicated(
        rawExif.value(QStringLiteral("LensMake")).toString(),
        rawExif.value(QStringLiteral("LensModel")).toString()
    );
    s.focalLengthText = formatFocalLength(
        rawExif.value(QStringLiteral("FocalLength")).toString(),
        rawExif.value(QStringLiteral("FocalLengthIn35mmFilm")).toString()
    );
    s.apertureText = formatAperture(rawExif.value(QStringLiteral("FNumber")).toString());
    s.shutterText = formatShutterSpeed(rawExif.value(QStringLiteral("ExposureTime")).toString());
    s.isoText = formatIso(rawExif);
    s.exposureBiasText = formatExposureBias(rawExif.value(QStringLiteral("ExposureBiasValue")).toString());
    s.captureDateText = formatCaptureDate(rawExif);
    s.valid = !s.cameraText.isEmpty() || !s.lensText.isEmpty() || !s.shutterText.isEmpty() ||
              !s.apertureText.isEmpty() || !s.isoText.isEmpty() || !s.focalLengthText.isEmpty();
    return s;
}

ExifSummary ExifMetadataFormatter::inspectPhoto(const QString& photoPath, bool isRaster) {
    const QFileInfo fi(photoPath);
    const qint64 bytes = fi.exists() ? fi.size() : 0;
    QJsonObject parsed;
    if (fi.exists() && fi.isFile()) {
        sony2fuji_blob blob{};
        const QByteArray utf8 = photoPath.toUtf8();
        if (sony2fuji_extract_capture_metadata_json(utf8.constData(), &blob) == SONY2FUJI_STATUS_OK &&
            blob.data != nullptr && blob.size_bytes > 0u) {
            const QJsonDocument doc = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            );
            if (doc.isObject()) {
                parsed = doc.object();
            }
        }
        sony2fuji_release_blob(&blob);
    }
    return formatFromJson(parsed, photoPath, isRaster, bytes);
}

}  // namespace rawlab
