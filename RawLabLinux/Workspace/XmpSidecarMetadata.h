#pragma once

#include <QString>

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

class XmpSidecarMetadata {
public:
    static QString normalizeColorLabel(const QString& raw);
    static QString canonicalXmpLabel(const QString& normalizedColor);
    static QString findExistingSidecar(const QString& photoPath);
    static QString resolveWriteSidecarPath(const QString& photoPath);

    static PhotoCullMetadata readSidecar(const QString& photoPath, bool* outHasSidecar = nullptr);
    static bool writeSidecar(
        const QString& photoPath,
        const PhotoCullMetadata& meta,
        QString* errorOut = nullptr
    );
};

}  // namespace rawlab
