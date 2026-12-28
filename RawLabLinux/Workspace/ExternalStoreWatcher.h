#pragma once

#include <QByteArray>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTimer>

#include <cstdint>

namespace rawlab {

struct StoreStamp {
    uint64_t editsNotifySeq = 0u;
    qint64 editsNotifyMtimeNs = 0;
    qint64 editsNotifySize = 0;
    QByteArray editsJsonSha256;

    uint64_t presetsNotifySeq = 0u;
    qint64 presetsNotifyMtimeNs = 0;
    qint64 presetsNotifySize = 0;
    QByteArray presetsJsonSha256;

    bool editsDifferFrom(const StoreStamp& other) const noexcept;
    bool presetsDifferFrom(const StoreStamp& other) const noexcept;
};

class ExternalStoreWatcher : public QObject {
    Q_OBJECT

public:
    explicit ExternalStoreWatcher(QObject* parent = nullptr);
    ~ExternalStoreWatcher() override;

    void setDataDir(const QString& dataDir);
    QString dataDir() const { return dataDir_; }

    void setEnabled(bool enabled);
    bool isEnabled() const noexcept { return enabled_; }

    StoreStamp captureCurrentStamp() const;
    void recordSelfWriteStamp(
        uint64_t selfEditsSeq,
        const QByteArray& selfJsonSha256,
        uint64_t expectedMaxStep = 1u
    );
    void recordSelfPresetWriteStamp(
        uint64_t selfPresetsSeq,
        const QByteArray& selfPresetsJsonSha256,
        uint64_t expectedMaxStep = 1u
    );
    void checkNow();

signals:
    void externalEditsChanged();
    void externalPresetsChanged();

private:
    void refreshWatchPaths();
    void scheduleDebouncedCheck();
    void evaluateChanges();
    QByteArray hashIfChanged(const QString& path) const;

    // 每 450 毫秒在界面线程检查一次。带图像蒙版的记录会让 edits.json 长到十几 MB，
    // 文件没变时沿用上次的哈希，不反复读完整个文件。
    struct HashedFile {
        qint64 mtimeNs = 0;
        qint64 size = 0;
        quint64 inode = 0u;
        QByteArray sha256;
    };
    mutable QHash<QString, HashedFile> hashedFiles_;

    QString dataDir_;
    bool enabled_ = true;
    QFileSystemWatcher watcher_;
    QTimer debounceTimer_;
    QTimer pollTimer_;
    StoreStamp lastObserved_{};
    bool hasObserved_ = false;
};

}  // namespace rawlab
