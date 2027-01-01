#pragma once

#include "XmpSidecarMetadata.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>

namespace rawlab {

struct PhotoMarks {
    PhotoCullMetadata cull;
    bool hasSidecar = false;  // 旁边有 .xmp，不代表标记来自它
};

// 星级、留用/淘汰和颜色标签。存在 <数据目录>/Marks/ 里，每个照片文件夹一个 JSON，默认不碰照片文件夹。
// 旁边的 .xmp 仍然会读：它比标记新时，.xmp 里写了的那几项以 .xmp 为准，没写的保留 RawLab 的标记。
class PhotoMarkStore {
public:
    // 读一批照片时共用，标记文件和目录各只读一次。
    struct ReadCache {
        QHash<QString, QJsonObject> folders;  // 照片的真实目录 → 该目录的 marks
        SiblingPhotoCache siblings;
    };

    void setDataDir(const QString& dataDir);

    PhotoMarks read(const QString& photoPath, const QString& canonicalPath, ReadCache& cache) const;

    // 只改 change 动到的那一项，其余以磁盘上的最新内容为准，不会盖掉别的窗口刚做的标记。
    // 返回已经保存的照片（按真实路径）；有任何一步失败时 errorOut 是可以直接显示的原因。
    QHash<QString, PhotoMarks> update(
        const QStringList& photoPaths,
        const std::function<void(PhotoCullMetadata&)>& change,
        QString& errorOut
    ) const;

    // 是否同时写 .xmp；只影响之后做的标记。
    bool writesXmp() const noexcept { return writesXmp_; }
    bool setWritesXmp(bool enabled);

    // 照片按内容接回编辑时，如果新位置还没有标记且旧位置有，就把旧记录复制到新位置并换成新照片身份；
    // 新位置已有标记时不动，旧位置记录保持不变。
    bool copyMarksIfMissing(const QString& fromCanonicalPath, const QString& toPhotoPath) const;

    // 原路径照片内容未变但修改时间/inode 变化（relinked）时，刷新同路径旧标记的身份快照使其继续生效。
    bool refreshMarkIdentityIfPresent(const QString& photoPath) const;

private:
    QString settingsPath() const;
    QString folderFilePath(const QString& canonicalFolder) const;
    void updateFolder(
        const QString& canonicalFolder,
        const QStringList& photoPaths,
        const std::function<void(PhotoCullMetadata&)>& change,
        QHash<QString, PhotoMarks>& saved,
        QString& errorOut
    ) const;

    QString dataDir_;
    bool writesXmp_ = false;
};

}  // namespace rawlab
