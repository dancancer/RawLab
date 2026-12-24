#include "XmpSidecarMetadata.h"
#include "WorkspaceFolderModel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>
#include <QSet>
#include <QXmlStreamReader>

#include <algorithm>

namespace rawlab {
namespace {

constexpr qint64 kMaxXmpFileBytes = 8 * 1024 * 1024;
constexpr const char* kXmpNs = "http://ns.adobe.com/xap/1.0/";
constexpr const char* kXmpDmNs = "http://ns.adobe.com/xmp/1.0/DynamicMedia/";
constexpr const char* kRawLabNs = "https://rawlab.xyz/ns/xmp/1.0/";
constexpr const char* kRdfNs = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";

bool isRasterExtension(const QString& photoPath) {
    const QString ext = QFileInfo(photoPath).suffix().toLower();
    return ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg") ||
           ext == QStringLiteral("png") || ext == QStringLiteral("tif") ||
           ext == QStringLiteral("tiff") || ext == QStringLiteral("heic") ||
           ext == QStringLiteral("heif") || ext == QStringLiteral("hif") ||
           ext == QStringLiteral("avif") || ext == QStringLiteral("webp");
}

// 同一目录里主文件名相同的其他照片。
QStringList siblingPhotosWithSameBaseName(const QString& photoPath, SiblingPhotoCache* siblings) {
    SiblingPhotoCache local;
    SiblingPhotoCache& cache = siblings ? *siblings : local;
    const QFileInfo fi(photoPath);
    const QDir dir = fi.absoluteDir();
    auto it = cache.find(dir.path());
    if (it == cache.end()) {
        it = cache.insert(dir.path(), {});
        const QStringList names = dir.entryList(WorkspaceFolderModel::supportedPhotoFilters(), QDir::Files | QDir::Readable);
        for (const QString& name : names) it->insert(QFileInfo(name).completeBaseName().toCaseFolded(), name);
    }
    QStringList out;
    for (const QString& name : it->values(fi.completeBaseName().toCaseFolded())) {
        if (name != fi.fileName()) out << dir.filePath(name);
    }
    return out;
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

bool parseCullXmlContent(
    const QString& xmlText,
    SidecarCull& out,
    bool& outHasThirdParty,
    QString& outPreservedCustomLabel
) {
    PhotoCullMetadata& outMeta = out.cull;
    outMeta = PhotoCullMetadata{};
    outHasThirdParty = false;
    outPreservedCustomLabel.clear();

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
                out.hasRating = true;
                if (r < 0) {
                    ratingWasNegOne = true;
                    outMeta.rating = 0;
                } else {
                    outMeta.rating = std::clamp(r, 0, 5);
                }
            }
        } else if (ns == QLatin1String(kXmpNs) && local == QLatin1String("Label")) {
            const QString norm = XmpSidecarMetadata::normalizeColorLabel(trimmed);
            out.hasColorLabel = !norm.isEmpty() || trimmed.isEmpty();
            if (!norm.isEmpty()) {
                outMeta.colorLabel = norm;
            } else if (!trimmed.isEmpty()) {
                outHasThirdParty = true;
                outPreservedCustomLabel = trimmed;
            }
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
    bool foundDescription = false;
    while (!xr.atEnd()) {
        const auto tok = xr.readNext();
        if (tok == QXmlStreamReader::StartElement) {
            const QStringView name = xr.name();
            const QStringView ns = xr.namespaceUri();
            if (name == QLatin1String("Description") && ns == QLatin1String(kRdfNs)) {
                foundDescription = true;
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
            if (xr.name() == QLatin1String("Description") && xr.namespaceUri() == QLatin1String(kRdfNs) && descDepth > 0) {
                --descDepth;
            }
        }
    }
    if (xr.hasError()) {
        return false;
    }
    if (!foundDescription) {
        outHasThirdParty = true;
    }

    if (hasExplicitFlag) {
        outMeta.pickFlag = explicitFlag;
    } else if (hasXmpDmGood) {
        outMeta.pickFlag = xmpDmFlag;
    } else if (ratingWasNegOne) {
        outMeta.pickFlag = -1;
    }
    out.hasPickFlag = hasExplicitFlag || hasXmpDmGood || ratingWasNegOne;
    outMeta = outMeta.normalized();
    return true;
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

struct ParsedAttrSpan {
    int spanStart = 0;  // includes leading whitespace
    int spanEnd = 0;
    QString qname;
    QString value;
};

struct ParsedTag {
    int start = 0;
    int end = 0;  // exclusive (after '>')
    bool isEndTag = false;
    bool isSelfClosing = false;
    QString qname;
    QVector<ParsedAttrSpan> attrs;
};

bool isXmlNameChar(QChar c) {
    return c.isLetterOrNumber() || c == QLatin1Char(':') || c == QLatin1Char('_') ||
           c == QLatin1Char('-') || c == QLatin1Char('.');
}

int findTagEndQuoteAware(const QString& xml, int ltPos) {
    const int n = xml.size();
    QChar quote;
    for (int i = ltPos + 1; i < n; ++i) {
        const QChar c = xml.at(i);
        if (!quote.isNull()) {
            if (c == quote) quote = QChar();
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
        } else if (c == QLatin1Char('>')) {
            return i + 1;
        }
    }
    return -1;
}

bool parseXmlElementTag(const QString& xml, int ltPos, ParsedTag& out) {
    const int endPos = findTagEndQuoteAware(xml, ltPos);
    if (endPos < 0) return false;
    out = ParsedTag{};
    out.start = ltPos;
    out.end = endPos;
    int i = ltPos + 1;
    if (i < endPos - 1 && xml.at(i) == QLatin1Char('/')) {
        out.isEndTag = true;
        ++i;
    }
    const int nameStart = i;
    while (i < endPos - 1 && isXmlNameChar(xml.at(i))) ++i;
    out.qname = xml.mid(nameStart, i - nameStart);
    if (out.qname.isEmpty()) return false;
    if (out.isEndTag) return true;

    int contentEnd = endPos - 1;
    if (contentEnd > i && xml.at(contentEnd - 1) == QLatin1Char('/')) {
        out.isSelfClosing = true;
        --contentEnd;
    }
    while (i < contentEnd) {
        const int wsStart = i;
        while (i < contentEnd && xml.at(i).isSpace()) ++i;
        if (i >= contentEnd) break;
        const int aStart = i;
        while (i < contentEnd && isXmlNameChar(xml.at(i))) ++i;
        const QString attrName = xml.mid(aStart, i - aStart);
        if (attrName.isEmpty()) break;
        while (i < contentEnd && xml.at(i).isSpace()) ++i;
        if (i >= contentEnd || xml.at(i) != QLatin1Char('=')) break;
        ++i;
        while (i < contentEnd && xml.at(i).isSpace()) ++i;
        if (i >= contentEnd || (xml.at(i) != QLatin1Char('"') && xml.at(i) != QLatin1Char('\''))) break;
        const QChar q = xml.at(i++);
        const int vStart = i;
        while (i < contentEnd && xml.at(i) != q) ++i;
        if (i >= contentEnd) return false;
        const QString attrVal = xml.mid(vStart, i - vStart);
        ++i;  // skip closing quote
        out.attrs.push_back(ParsedAttrSpan{wsStart, i, attrName, attrVal});
    }
    return true;
}

QString resolveNamespaceUri(const QString& qname, const QVector<QHash<QString, QString>>& nsStack, QString& outLocal) {
    const int colon = qname.indexOf(QLatin1Char(':'));
    const QString prefix = colon >= 0 ? qname.left(colon) : QString();
    outLocal = colon >= 0 ? qname.mid(colon + 1) : qname;
    for (int i = nsStack.size() - 1; i >= 0; --i) {
        auto it = nsStack.at(i).constFind(prefix);
        if (it != nsStack.at(i).constEnd()) return it.value();
    }
    return {};
}

QString findBoundPrefixForNs(const QVector<QHash<QString, QString>>& nsStack, const QString& nsUri) {
    for (int i = nsStack.size() - 1; i >= 0; --i) {
        for (auto it = nsStack.at(i).constBegin(); it != nsStack.at(i).constEnd(); ++it) {
            if (it.value() == nsUri && !it.key().isEmpty()) {
                return it.key();
            }
        }
    }
    return {};
}

bool isManagedCullName(
    const QString& nsUri,
    const QString& local,
    bool preserveCustomLabel,
    const QString& rawAttrVal
) {
    if (nsUri == QLatin1String(kXmpNs)) {
        if (local == QLatin1String("Rating")) return true;
        if (local == QLatin1String("Label")) {
            if (preserveCustomLabel && !rawAttrVal.trimmed().isEmpty() &&
                XmpSidecarMetadata::normalizeColorLabel(rawAttrVal).isEmpty()) {
                return false;
            }
            return true;
        }
    }
    if (nsUri == QLatin1String(kXmpDmNs) && local == QLatin1String("good")) return true;
    if (nsUri == QLatin1String(kRawLabNs) && local == QLatin1String("PickFlag")) return true;
    return false;
}

QString rewriteDescriptionStartTag(
    const QString& xml,
    const ParsedTag& tag,
    const QVector<QHash<QString, QString>>& nsStack,
    bool isFirstDescription,
    bool preserveCustomLabel,
    const PhotoCullMetadata& meta
) {
    QString out;
    int cursor = tag.start;
    for (const auto& a : tag.attrs) {
        if (a.qname.startsWith(QStringLiteral("xmlns")) &&
            (a.qname.size() == 5 || a.qname.at(5) == QLatin1Char(':'))) {
            continue;
        }
        QString local;
        const QString nsUri = resolveNamespaceUri(a.qname, nsStack, local);
        if (isManagedCullName(nsUri, local, preserveCustomLabel, a.value)) {
            out += xml.mid(cursor, a.spanStart - cursor);
            cursor = a.spanEnd;
        }
    }
    const int suffixStart = tag.isSelfClosing ? (tag.end - 2) : (tag.end - 1);
    out += xml.mid(cursor, suffixStart - cursor);

    if (isFirstDescription) {
        const bool needXmp = (meta.rating > 0 || meta.pickFlag == -1 || !meta.colorLabel.isEmpty());
        const bool needDm = (meta.pickFlag != 0);
        const bool needRawLab = (meta.pickFlag != 0);

        QString xmpPrefix = findBoundPrefixForNs(nsStack, QString::fromLatin1(kXmpNs));
        QString dmPrefix = findBoundPrefixForNs(nsStack, QString::fromLatin1(kXmpDmNs));
        QString rlPrefix = findBoundPrefixForNs(nsStack, QString::fromLatin1(kRawLabNs));
        if (needXmp && xmpPrefix.isEmpty()) {
            xmpPrefix = QStringLiteral("xmp");
            out += QStringLiteral("\n    xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\"");
        }
        if (needDm && dmPrefix.isEmpty()) {
            dmPrefix = QStringLiteral("xmpDM");
            out += QStringLiteral("\n    xmlns:xmpDM=\"http://ns.adobe.com/xmp/1.0/DynamicMedia/\"");
        }
        if (needRawLab && rlPrefix.isEmpty()) {
            rlPrefix = QStringLiteral("rawlab");
            out += QStringLiteral("\n    xmlns:rawlab=\"https://rawlab.xyz/ns/xmp/1.0/\"");
        }
        if (meta.rating > 0) {
            out += QStringLiteral("\n    %1:Rating=\"%2\"").arg(xmpPrefix).arg(meta.rating);
        } else if (meta.pickFlag == -1) {
            out += QStringLiteral("\n    %1:Rating=\"-1\"").arg(xmpPrefix);
        }
        if (!meta.colorLabel.isEmpty()) {
            out += QStringLiteral("\n    %1:Label=\"%2\"")
                       .arg(xmpPrefix, XmpSidecarMetadata::canonicalXmpLabel(meta.colorLabel));
        }
        if (meta.pickFlag == 1) {
            out += QStringLiteral("\n    %1:good=\"True\"\n    %2:PickFlag=\"1\"").arg(dmPrefix, rlPrefix);
        } else if (meta.pickFlag == -1) {
            out += QStringLiteral("\n    %1:good=\"False\"\n    %2:PickFlag=\"-1\"").arg(dmPrefix, rlPrefix);
        }
    }

    out += xml.mid(suffixStart, tag.end - suffixStart);
    return out;
}

bool mergeCullIntoExistingXmp(
    const QString& existingXml,
    const PhotoCullMetadata& meta,
    bool preserveCustomLabel,
    QString& outXml
) {
    outXml.clear();
    QVector<QHash<QString, QString>> nsStack;
    bool foundDescription = false;
    int descDepth = 0;
    int pos = 0;
    const int n = existingXml.size();

    while (pos < n) {
        const int lt = existingXml.indexOf(QLatin1Char('<'), pos);
        if (lt < 0) {
            outXml += existingXml.mid(pos);
            break;
        }
        outXml += existingXml.mid(pos, lt - pos);
        if (existingXml.mid(lt, 4) == QStringLiteral("<!--")) {
            const int endC = existingXml.indexOf(QStringLiteral("-->"), lt + 4);
            if (endC < 0) return false;
            outXml += existingXml.mid(lt, endC + 3 - lt);
            pos = endC + 3;
            continue;
        }
        if (existingXml.mid(lt, 9) == QStringLiteral("<![CDATA[")) {
            const int endCd = existingXml.indexOf(QStringLiteral("]]>"), lt + 9);
            if (endCd < 0) return false;
            outXml += existingXml.mid(lt, endCd + 3 - lt);
            pos = endCd + 3;
            continue;
        }
        if (existingXml.mid(lt, 2) == QStringLiteral("<?") || existingXml.mid(lt, 2) == QStringLiteral("<!")) {
            const int endPi = findTagEndQuoteAware(existingXml, lt);
            if (endPi < 0) return false;
            outXml += existingXml.mid(lt, endPi - lt);
            pos = endPi;
            continue;
        }

        ParsedTag tag;
        if (!parseXmlElementTag(existingXml, lt, tag)) return false;

        if (tag.isEndTag) {
            QString local;
            const QString nsUri = resolveNamespaceUri(tag.qname, nsStack, local);
            if (local == QLatin1String("Description") && nsUri == QLatin1String(kRdfNs) && descDepth > 0) {
                --descDepth;
            }
            if (!nsStack.isEmpty()) nsStack.pop_back();
            outXml += existingXml.mid(tag.start, tag.end - tag.start);
            pos = tag.end;
            continue;
        }

        QHash<QString, QString> scopeNs;
        for (const auto& a : tag.attrs) {
            if (a.qname == QStringLiteral("xmlns")) scopeNs.insert(QString(), a.value);
            else if (a.qname.startsWith(QStringLiteral("xmlns:"))) scopeNs.insert(a.qname.mid(6), a.value);
        }
        nsStack.push_back(scopeNs);

        QString local;
        const QString nsUri = resolveNamespaceUri(tag.qname, nsStack, local);
        const bool isDesc = (local == QLatin1String("Description") && nsUri == QLatin1String(kRdfNs));

        if (isDesc) {
            const bool isFirst = !foundDescription;
            foundDescription = true;
            outXml += rewriteDescriptionStartTag(existingXml, tag, nsStack, isFirst, preserveCustomLabel, meta);
            if (!tag.isSelfClosing) ++descDepth;
            else nsStack.pop_back();
            pos = tag.end;
            continue;
        }

        if (descDepth > 0 && isManagedCullName(nsUri, local, false, QString())) {
            int elemEnd = tag.end;
            QString innerText;
            if (!tag.isSelfClosing) {
                const QString closePat = QStringLiteral("</") + tag.qname + QStringLiteral(">");
                const int closePos = existingXml.indexOf(closePat, tag.end);
                if (closePos < 0) return false;
                innerText = existingXml.mid(tag.end, closePos - tag.end);
                elemEnd = closePos + closePat.size();
            }
            const bool keepCustomLabel = (nsUri == QLatin1String(kXmpNs) && local == QLatin1String("Label") &&
                                          preserveCustomLabel && !innerText.trimmed().isEmpty() &&
                                          XmpSidecarMetadata::normalizeColorLabel(innerText).isEmpty());
            nsStack.pop_back();
            if (keepCustomLabel) {
                outXml += existingXml.mid(tag.start, elemEnd - tag.start);
            }
            pos = elemEnd;
            continue;
        }

        outXml += existingXml.mid(tag.start, tag.end - tag.start);
        if (tag.isSelfClosing) nsStack.pop_back();
        pos = tag.end;
    }

    if (!foundDescription) return false;
    QXmlStreamReader verify(outXml);
    verify.setEntityExpansionLimit(0);
    while (!verify.atEnd()) verify.readNext();
    return !verify.hasError();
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
        v == QStringLiteral("gelb") || v == QStringLiteral("jaune") || v == QStringLiteral("amarillo")) {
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
        v == QStringLiteral("violett") || v == QStringLiteral("violet") || v == QStringLiteral("púrpura") ||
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

QString XmpSidecarMetadata::findExistingSidecar(const QString& photoPath, SiblingPhotoCache* siblings) {
    if (photoPath.trimmed().isEmpty()) return {};
    const auto firstFile = [](const QStringList& candidates) -> QString {
        for (const QString& c : candidates) {
            const QFileInfo cfi(c);
            if (cfi.exists() && cfi.isFile() && !cfi.isSymLink()) return c;
        }
        return {};
    };
    const QString own = firstFile({photoPath + QStringLiteral(".xmp"), photoPath + QStringLiteral(".XMP")});
    if (!own.isEmpty()) return own;
    const QFileInfo fi(photoPath);
    const QDir dir = fi.absoluteDir();
    const QString shared = firstFile({dir.filePath(fi.completeBaseName() + QStringLiteral(".xmp")),
                                      dir.filePath(fi.completeBaseName() + QStringLiteral(".XMP"))});
    // Per Adobe/Lightroom convention, shared basename.xmp belongs to the RAW sibling, never a Raster sibling.
    // 先确认文件存在再查同名照片：查同名要列目录，大多数照片用不着。
    if (!shared.isEmpty() && isRasterExtension(photoPath) && !siblingPhotosWithSameBaseName(photoPath, siblings).isEmpty()) return {};
    return shared;
}

QString XmpSidecarMetadata::resolveWriteSidecarPath(const QString& photoPath, SiblingPhotoCache* siblings) {
    const QString existing = findExistingSidecar(photoPath, siblings);
    if (!existing.isEmpty()) {
        return existing;
    }
    const QFileInfo fi(photoPath);
    if (!siblingPhotosWithSameBaseName(photoPath, siblings).isEmpty()) {
        return photoPath + QStringLiteral(".xmp");
    }
    return fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".xmp"));
}

QStringList XmpSidecarMetadata::photosSharingSidecar(const QString& photoPath, SiblingPhotoCache* siblings) {
    QStringList out;
    const QString sidecar = findExistingSidecar(photoPath, siblings);
    if (sidecar.isEmpty()) return out;
    for (const QString& other : siblingPhotosWithSameBaseName(photoPath, siblings)) {
        if (findExistingSidecar(other, siblings) == sidecar) out << other;
    }
    return out;
}

SidecarCull XmpSidecarMetadata::readSidecarCull(const QString& photoPath, SiblingPhotoCache* siblings) {
    SidecarCull out;
    const QString sidecarPath = findExistingSidecar(photoPath, siblings);
    if (sidecarPath.isEmpty()) return out;
    out.exists = true;
    out.modifiedMs = QFileInfo(sidecarPath).lastModified().toMSecsSinceEpoch();
    QString xmlText;
    SidecarCull parsed = out;
    bool hasThirdParty = false;
    QString customLabel;
    if (readFileUtf8Safe(sidecarPath, xmlText) && parseCullXmlContent(xmlText, parsed, hasThirdParty, customLabel)) return parsed;
    return out;
}

bool XmpSidecarMetadata::writeSidecar(
    const QString& photoPath,
    const PhotoCullMetadata& metaIn,
    QString* errorOut,
    SiblingPhotoCache* siblings
) {
    const PhotoCullMetadata meta = metaIn.normalized();
    const QString existing = findExistingSidecar(photoPath, siblings);
    const QString targetPath = existing.isEmpty() ? resolveWriteSidecarPath(photoPath, siblings) : existing;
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
    QString preservedCustomLabel;
    if (!existing.isEmpty()) {
        // Fail closed on >8MB, unreadable, or malformed existing XMP sidecars (never delete or overwrite).
        if (!readFileUtf8Safe(existing, existingXml)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to read existing XMP sidecar");
            return false;
        }
        SidecarCull ignored;
        if (!parseCullXmlContent(existingXml, ignored, hasThirdParty, preservedCustomLabel)) {
            if (errorOut) *errorOut = QStringLiteral("Refusing to modify malformed XMP sidecar");
            return false;
        }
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

    const bool keepCustomLabel = meta.colorLabel.isEmpty() && !preservedCustomLabel.isEmpty();
    QString outXml;
    if (!existingXml.isEmpty()) {
        if (!mergeCullIntoExistingXmp(existingXml, meta, keepCustomLabel, outXml)) {
            if (errorOut) *errorOut = QStringLiteral("Unsupported XMP sidecar structure");
            return false;
        }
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
