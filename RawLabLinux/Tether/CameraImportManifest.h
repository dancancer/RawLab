#pragma once

#include "CameraTypes.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <sys/types.h>

namespace rawlab {

CameraError cameraStorageError(int errnoValue, const QString& context);

// 只增不改的导入清单（manifest.jsonl，每行一条记录）。
// 追加写而不是整份重写，所以别的进程或新版本写入的记录不会被覆盖，
// 断电最多损失最后一行。所有读写都要先持有 Lock。
class CameraImportManifest {
public:
    enum class Stage {
        Downloading,  // 半成品文件已建，内容不完整
        Prepared,     // 半成品已收全并校验，正要改名到 path
        Committed,
        Abandoned,    // 没有产生新原件
        Damaged       // 相机内存拍摄只收到一半，残片留在 partialPath
    };

    struct Entry {
        QString id;
        QString sourceId;
        QString cameraName;
        QString cameraFolder;
        bool fromCameraMemory = false;
        quint64 size = 0;
        qint64 modifiedEpochSec = 0;
        QString partialPath;
        QString path;
        QString sha256;  // 相机内存拍摄从登记时就有，卡里的照片到 Prepared 才有
        Stage stage = Stage::Downloading;
    };

    // 跨进程独占锁，析构时释放；取得锁时会读入其他进程新写的记录。
    class Lock {
    public:
        explicit Lock(CameraImportManifest& manifest);
        ~Lock();
        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;
        const CameraError& error() const noexcept { return error_; }

    private:
        int fd_ = -1;
        CameraError error_;
    };

    explicit CameraImportManifest(QString directory);

    CameraError begin(const Entry& entry);
    CameraError prepared(const QString& id, const QString& path, const QString& sha256, quint64 size);
    CameraError committed(const QString& id);
    CameraError abandoned(const QString& id, const QString& reason);
    CameraError damaged(const QString& id, const QString& reason);

    const QHash<QString, Entry>& entries() const noexcept { return entries_; }
    QStringList committedWithDigest(const QString& sourceId, const QString& sha256) const;
    QStringList committedFromCard(const QString& sourceId, const CardPhoto& photo) const;
    int unreadableRecords() const noexcept { return unreadableRecords_; }

private:
    CameraError refresh();
    CameraError append(const QJsonObject& record);
    void apply(const QByteArray& line);

    QString directory_;
    QHash<QString, Entry> entries_;
    QMultiHash<QString, QString> committedByDigest_;
    QMultiHash<QString, QString> committedByCardPhoto_;
    qint64 readOffset_ = 0;
    ino_t readInode_ = 0;
    int unreadableRecords_ = 0;
};

}  // namespace rawlab
