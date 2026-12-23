#include "XmpSidecarMetadata.h"
#include "WorkspaceFolderModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QXmlStreamReader>

#include <algorithm>

namespace rawlab {
namespace {

constexpr qint64 kMaxXmpFileBytes = 8 * 1024 * 1024;
constexpr const char* kXmpNs = "http://ns.adobe.com/xap/1.0/";
constexpr const char* kXmpDmNs = "http://ns.adobe.com/xmp/1.0/DynamicMedia/";
constexpr const char* kRawLabNs = "https://rawlab.xyz/ns/xmp/1.0/";

bool hasSiblingPhotoWithSameBaseName(const QString& photoPath) {
    const QFileInfo fi(photoPath);
    const QDir dir = fi.absoluteDir();
    const QString targetBase = fi.completeBaseName();
    const QString selfCanon = WorkspaceFolderModel::canonicalizePath(photoPath);
    const QFileInfoList files = dir.entryInfoList(
        WorkspaceFolderModel::supportedPhotoFilters(),
        QDir::Files | QDir::Readable
    );
    for (const QFileInfo& cand : files) {
        if (cand.completeBaseName().compare(targetBase, Qt::CaseInsensitive) == 0 &&
            WorkspaceFolderModel::canonicalizePath(cand.absoluteFilePath()) != selfCanon) {
            return true;
        }
    }
    return false;
}

bool readFileUtf8Safe(const QString& path, QString& outText) {
    const QFileInfo fi(path);
    if (!fi.exists() || fi.isSymLink() || !fi.isFile() || fi.size() > kMaxXmpFileBytes) {
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    outText = QString::fromUtf8(f.readAll());
    return true;
}

void parseCullXmlContent(const QString& xmlText, PhotoCullMetadata& outMeta, bool& outHasThirdParty) {
    outMeta = PhotoCullMetadata{};
    outHasThirdParty = false;

    bool hasExplicitFlag = false;
    int explicitFlag = 0;
    bool hasXmpDmGood = false;
    int xmpDmFlag = 0;
    bool ratingWasNegOne = false;

    auto isOurCullAttr = [](QStringView ns, QStringView local) {
        if (ns == QLatin1String(kXmpNs) && (local == QLatin1String("Rating") || local == QLatin1String("Label"))) {
            return true;
        }
        if (ns == QLatin1String(kXmpDmNs) && local == QLatin1String("good")) {
            return true;
        }
        if (ns == QLatin1String(kRawLabNs) && local == QLatin1String("PickFlag")) {
            return true;
        }
        return false;
    };

    auto applyAttr = [&](QStringView ns, QStringView local, const QString& val) {
        const QString trimmed = val.trimmed();
        if (ns == QLatin1String(kXmpNs) && local == QLatin1String("Rating")) {
            bool ok = false;
            const int r = trimmed.toInt(&ok);
            if (ok) {
                if (r < 0) {
                    ratingWasNegOne = true;
                    outMeta.rating = 0;
                } else {
                    outMeta.rating = std::clamp(r, 0, 5);
                }
            }
        } else if (ns == QLatin1String(kXmpNs) && local == QLatin1String("Label")) {
            outMeta.colorLabel = XmpSidecarMetadata::normalizeColorLabel(trimmed);
        } else if (ns == QLatin1String(kRawLabNs) && local == QLatin1String("PickFlag")) {
            bool ok = false;
            const int f = trimmed.toInt(&ok);
            if (ok && (f == -1 || f == 0 || f == 1)) {
                hasExplicitFlag = true;
                explicitFlag = f;
            }
        } else if (ns == QLatin1String(kXmpDmNs) && local == QLatin1String("good")) {
            if (trimmed.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) {
                hasXmpDmGood = true;
                xmpDmFlag = 1;
            } else if (trimmed.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) {
                hasXmpDmGood = true;
                xmpDmFlag = -1;
            }
        }
    };

    QXmlStreamReader xr(xmlText);
    xr.setEntityExpansionLimit(0);
    int descDepth = 0;
    while (!xr.atEnd()) {
        const auto tok = xr.readNext();
        if (tok == QXmlStreamReader::StartElement) {
            const QStringView name = xr.name();
            const QStringView ns = xr.namespaceUri();
            if (name == QLatin1String("Description")) {
                ++descDepth;
                const auto attrs = xr.attributes();
                for (const auto& a : attrs) {
                    const QStringView ans = a.namespaceUri();
                    const QStringView aloc = a.name();
                    if (isOurCullAttr(ans, aloc)) {
                        applyAttr(ans, aloc, a.value().toString());
                    } else if (aloc != QLatin1String("about")) {
                        outHasThirdParty = true;
                    }
                }
            } else if (descDepth > 0) {
                if (isOurCullAttr(ns, name)) {
                    const QString text = xr.readElementText(QXmlStreamReader::SkipChildElements);
                    applyAttr(ns, name, text);
                } else {
                    outHasThirdParty = true;
                }
            }
        } else if (tok == QXmlStreamReader::EndElement) {
            if (xr.name() == QLatin1String("Description") && descDepth > 0) {
                --descDepth;
            }
        }
    }

    if (hasExplicitFlag) {
        outMeta.pickFlag = explicitFlag;
    } else if (hasXmpDmGood) {
        outMeta.pickFlag = xmpDmFlag;
    } else if (ratingWasNegOne) {
        outMeta.pickFlag = -1;
    }
    outMeta = outMeta.normalized();
}

QString buildFreshXmpDocument(const PhotoCullMetadata& meta) {
    QString attrs;
    attrs += QStringLiteral("    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"\n");
    attrs += QStringLiteral("    xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\"\n");
    attrs += QStringLiteral("    xmlns:rawlab=\"https://rawlab.xyz/ns/xmp/1.0/\"");
    if (meta.rating > 0) {
        attrs += QStringLiteral("\n    xmp:Rating=\"%1\"").arg(meta.rating);
    } else if (meta.pickFlag == -1) {
        attrs += QStringLiteral("\n    xmp:Rating=\"-1\"");
    }
    if (!meta.colorLabel.isEmpty()) {
        attrs += QStringLiteral("\n    xmp:Label=\"%1\"").arg(XmpSidecarMetadata::canonicalXmpLabel(meta.colorLabel));
    }
    if (meta.pickFlag == 1) {
        attrs += QStringLiteral("\n    xmpDM:good=\"True\"\n    rawlab:PickFlag=\"1\"");
    } else if (meta.pickFlag == -1) {
        attrs += QStringLiteral("\n    xmpDM:good=\"False\"\n    rawlab:PickFlag=\"-1\"");
    }
    return QStringLiteral(
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"RawLab\">\n"
        " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        "  <rdf:Description rdf:about=\"\"\n"
        "%1/>\n"
        " </rdf:RDF>\n"
        "</x:xmpmeta>\n"
    ).arg(attrs);
}

QString stripXmlAttr(QString tag, const QString& attrName) {
    const QRegularExpression re(
        QStringLiteral("\\s+") + QRegularExpression::escape(attrName) + QStringLiteral("\\s*=\\s*(?:\"[^\"]*\"|'[^']*')")
    );
    tag.remove(re);
    return tag;
}

QString stripChildElement(QString xml, const QString& tagName) {
    const QRegularExpression re(
        QStringLiteral("\\s*<") + QRegularExpression::escape(tagName) +
        QStringLiteral("(?:\\s[^>]*)?>[\\s\\S]*?</") + QRegularExpression::escape(tagName) + QStringLiteral(">"),
        QRegularExpression::CaseInsensitiveOption
    );
    xml.remove(re);
    return xml;
}

bool mergeCullIntoExistingXmp(const QString& existingXml, const PhotoCullMetadata& meta, QString& outXml) {
    QString work = existingXml;
    work = stripChildElement(work, QStringLiteral("xmp:Rating"));
    work = stripChildElement(work, QStringLiteral("xmp:Label"));
    work = stripChildElement(work, QStringLiteral("xmpDM:good"));
    work = stripChildElement(work, QStringLiteral("rawlab:PickFlag"));

    const QRegularExpression descRe(QStringLiteral("<rdf:Description\\b([^>]*?)(/?)>"));
    const QRegularExpressionMatch m = descRe.match(work);
    if (!m.hasMatch()) {
        return false;
    }

    QString attrBody = m.captured(1);
    const QString selfClose = m.captured(2);
    attrBody = stripXmlAttr(attrBody, QStringLiteral("xmp:Rating"));
    attrBody = stripXmlAttr(attrBody, QStringLiteral("xmp:Label"));
    attrBody = stripXmlAttr(attrBody, QStringLiteral("xmpDM:good"));
    attrBody = stripXmlAttr(attrBody, QStringLiteral("rawlab:PickFlag"));

    const bool needXmp = (meta.rating > 0 || meta.pickFlag == -1 || !meta.colorLabel.isEmpty());
    const bool needDm = (meta.pickFlag != 0);
    const bool needRawLab = (meta.pickFlag != 0);

    if (needXmp && !work.contains(QStringLiteral("xmlns:xmp="))) {
        attrBody += QStringLiteral("\n    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"");
    }
    if (needDm && !work.contains(QStringLiteral("xmlns:xmpDM="))) {
        attrBody += QStringLiteral("\n    xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\"");
    }
    if (needRawLab && !work.contains(QStringLiteral("xmlns:rawlab="))) {
        attrBody += QStringLiteral("\n    xmlns:rawlab=\"https://rawlab.xyz/ns/xmp/1.0/\"");
    }

    if (meta.rating > 0) {
        attrBody += QStringLiteral("\n    xmp:Rating=\"%1\"").arg(meta.rating);
    } else if (meta.pickFlag == -1) {
        attrBody += QStringLiteral("\n    xmp:Rating=\"-1\"");
    }
    if (!meta.colorLabel.isEmpty()) {
        attrBody += QStringLiteral("\n    xmp:Label=\"%1\"").arg(XmpSidecarMetadata::canonicalXmpLabel(meta.colorLabel));
    }
    if (meta.pickFlag == 1) {
        attrBody += QStringLiteral("\n    xmpDM:good=\"True\"\n    rawlab:PickFlag=\"1\"");
    } else if (meta.pickFlag == -1) {
        attrBody += QStringLiteral("\n    xmpDM:good=\"False\"\n    rawlab:PickFlag=\"-1\"");
    }

    const QString replacement = QStringLiteral("<rdf:Description%1%2>").arg(attrBody, selfClose);
    outXml = work.left(m.capturedStart()) + replacement + work.mid(m.capturedEnd());
    return true;
}

}  // namespace

PhotoCullMetadata PhotoCullMetadata::normalized() const {
    PhotoCullMetadata out{};
    out.rating = std::clamp(rating, 0, 5);
    out.pickFlag = std::clamp(pickFlag, -1, 1);
    out.colorLabel = XmpSidecarMetadata::normalizeColorLabel(colorLabel);
    return out;
}

QString XmpSidecarMetadata::normalizeColorLabel(const QString& raw) {
    const QString v = raw.trimmed().toLower();
    if (v.isEmpty()) return {};
    if (v == QStringLiteral("red") || v == QStringLiteral("红色") || v == QStringLiteral("红") ||
        v == QStringLiteral("rot") || v == QStringLiteral("rouge") || v == QStringLiteral("赤") || v == QStringLiteral("rojo")) {
        return QStringLiteral("red");
    }
    if (v == QStringLiteral("yellow") || v == QStringLiteral("黄色") || v == QStringLiteral("黄") ||
        v == QStringLiteral("gelb") || v == QStringLiteral("jaune") || v == QStringLiteral("黄") || v == QStringLiteral("amarillo")) {
        return QStringLiteral("yellow");
    }
    if (v == QStringLiteral("green") || v == QStringLiteral("绿色") || v == QStringLiteral("绿") ||
        v == QStringLiteral("grün") || v == QStringLiteral("vert") || v == QStringLiteral("緑") || v == QStringLiteral("verde")) {
        return QStringLiteral("green");
    }
    if (v == QStringLiteral("blue") || v == QStringLiteral("蓝色") || v == QStringLiteral("蓝") ||
        v == QStringLiteral("blau") || v == QStringLiteral("bleu") || v == QStringLiteral("青") || v == QStringLiteral("azul")) {
        return QStringLiteral("blue");
    }
    if (v == QStringLiteral("purple") || v == QStringLiteral("magenta") || v == QStringLiteral("紫色") || v == QStringLiteral("紫") ||
        v == QStringLiteral("violett") || v == QStringLiteral("violet") || v == QStringLiteral("紫") || v == QStringLiteral("púrpura") ||
        v == QStringLiteral("morado")) {
        return QStringLiteral("purple");
    }
    return {};
}

QString XmpSidecarMetadata::canonicalXmpLabel(const QString& normalizedColor) {
    const QString c = normalizeColorLabel(normalizedColor);
    if (c == QStringLiteral("red")) return QStringLiteral("Red");
    if (c == QStringLiteral("yellow")) return QStringLiteral("Yellow");
    if (c == QStringLiteral("green")) return QStringLiteral("Green");
    if (c == QStringLiteral("blue")) return QStringLiteral("Blue");
    if (c == QStringLiteral("purple")) return QStringLiteral("Purple");
    return {};
}

QString XmpSidecarMetadata::findExistingSidecar(const QString& photoPath) {
    if (photoPath.trimmed().isEmpty()) return {};
    const QFileInfo fi(photoPath);
    const QDir dir = fi.absoluteDir();
    const QStringList candidates = {
        photoPath + QStringLiteral(".xmp"),
        photoPath + QStringLiteral(".XMP"),
        dir.filePath(fi.completeBaseName() + QStringLiteral(".xmp")),
        dir.filePath(fi.completeBaseName() + QStringLiteral(".XMP")),
    };
    for (const QString& c : candidates) {
        const QFileInfo cfi(c);
        if (cfi.exists() && cfi.isFile() && !cfi.isSymLink()) {
            return c;
        }
    }
    return {};
}

QString XmpSidecarMetadata::resolveWriteSidecarPath(const QString& photoPath) {
    const QString existing = findExistingSidecar(photoPath);
    if (!existing.isEmpty()) {
        return existing;
    }
    const QFileInfo fi(photoPath);
    if (hasSiblingPhotoWithSameBaseName(photoPath)) {
        return photoPath + QStringLiteral(".xmp");
    }
    return fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".xmp"));
}

PhotoCullMetadata XmpSidecarMetadata::readSidecar(const QString& photoPath, bool* outHasSidecar) {
    if (outHasSidecar) *outHasSidecar = false;
    const QString sidecarPath = findExistingSidecar(photoPath);
    if (sidecarPath.isEmpty()) {
        return {};
    }
    if (outHasSidecar) *outHasSidecar = true;
    QString xmlText;
    if (!readFileUtf8Safe(sidecarPath, xmlText)) {
        return {};
    }
    PhotoCullMetadata meta{};
    bool hasThirdParty = false;
    parseCullXmlContent(xmlText, meta, hasThirdParty);
    return meta;
}

bool XmpSidecarMetadata::writeSidecar(
    const QString& photoPath,
    const PhotoCullMetadata& metaIn,
    QString* errorOut
) {
    const PhotoCullMetadata meta = metaIn.normalized();
    const QString existing = findExistingSidecar(photoPath);
    const QString targetPath = existing.isEmpty() ? resolveWriteSidecarPath(photoPath) : existing;
    if (targetPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid photo path for XMP sidecar");
        return false;
    }
    if (QFileInfo(targetPath).isSymLink()) {
        if (errorOut) *errorOut = QStringLiteral("Refusing to write symlinked XMP sidecar");
        return false;
    }

    QString existingXml;
    bool hasThirdParty = false;
    if (!existing.isEmpty() && readFileUtf8Safe(existing, existingXml)) {
        PhotoCullMetadata ignored{};
        parseCullXmlContent(existingXml, ignored, hasThirdParty);
    }

    if (meta.isNeutral()) {
        if (existing.isEmpty()) {
            return true;
        }
        if (!hasThirdParty) {
            if (!QFile::remove(existing)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to remove neutral XMP sidecar");
                return false;
            }
            return true;
        }
    }

    QString outXml;
    if (!existingXml.isEmpty() && mergeCullIntoExistingXmp(existingXml, meta, outXml)) {
        // merged cleanly preserving all third-party attributes/tags
    } else if (!existingXml.isEmpty() && hasThirdParty) {
        if (errorOut) *errorOut = QStringLiteral("Unsupported XMP sidecar structure");
        return false;
    } else {
        outXml = buildFreshXmpDocument(meta);
    }

    QSaveFile save(targetPath);
    const QByteArray bytes = outXml.toUtf8();
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate) || save.write(bytes) != bytes.size() || !save.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write XMP sidecar atomically");
        return false;
    }
    return true;
}

}  // namespace rawlab
