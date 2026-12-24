#pragma once

#include <QHash>
#include <QMultiHash>
#include <QString>
#include <QStringList>

namespace rawlab {

struct PhotoCullMetadata {
    int rating = 0;         // 0..5
    int pickFlag = 0;       // -1 = Rejected, 0 = Unflagged, +1 = Picked
    QString colorLabel;     // "", "red", "yellow", "green", "blue", "purple"

    bool isNeutral() const noexcept {
        return rating == 0 && pickFlag == 0 && colorLabel.isEmpty();
    }
    bool operator==(const PhotoCullMetadata& other) const noexcept {
        return rating == other.rating &&
               pickFlag == other.pickFlag &&
               colorLabel == other.colorLabel;
    }
    bool operator!=(const PhotoCullMetadata& other) const noexcept {
        return !(*this == other);
    }
    PhotoCullMetadata normalized() const;
};

// 照片旁边 .xmp 的读取结果。没写、读不懂或文件损坏的项 has* 为 false，不能当作“标记被清掉了”。
struct SidecarCull {
    PhotoCullMetadata cull;
    bool hasRating = false;
    bool hasPickFlag = false;
    bool hasColorLabel = false;
    bool exists = false;
    qint64 modifiedMs = 0;
};

// 目录 → 主文件名（忽略大小写）→ 照片文件名。列目录很慢，同一批照片共用一份，用到时才列。
using SiblingPhotoCache = QHash<QString, QMultiHash<QString, QString>>;

class XmpSidecarMetadata {
public:
    static QString normalizeColorLabel(const QString& raw);
    static QString canonicalXmpLabel(const QString& normalizedColor);
    static QString findExistingSidecar(const QString& photoPath, SiblingPhotoCache* siblings = nullptr);
    static QString resolveWriteSidecarPath(const QString& photoPath, SiblingPhotoCache* siblings = nullptr);
    // 和这张照片用同一个 .xmp 的其他照片，例如 a.arw 和转出的 a.dng 都用 a.xmp。
    static QStringList photosSharingSidecar(const QString& photoPath, SiblingPhotoCache* siblings = nullptr);

    static SidecarCull readSidecarCull(const QString& photoPath, SiblingPhotoCache* siblings = nullptr);
    static PhotoCullMetadata readSidecar(const QString& photoPath) { return readSidecarCull(photoPath).cull; }
    static bool writeSidecar(
        const QString& photoPath,
        const PhotoCullMetadata& meta,
        QString* errorOut = nullptr,
        SiblingPhotoCache* siblings = nullptr
    );
};

}  // namespace rawlab
