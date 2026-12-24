#pragma once

#include "CameraImportManifest.h"
#include "CameraTypes.h"

#include <QCryptographicHash>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace rawlab {

// 相机原件的落盘与去重。
//
// 目录：<originalsRoot>/<sourceId>/<文件名> 是用户可见的原件；半成品在 <originalsRoot>/.partial/，
// 与原件同一文件系统，才能原子改名。清单和跨进程锁在 metadataDir。
// 保证：已有文件从不被覆盖（同名时加序号）；原件出现在最终路径时一定已经写盘并校验过；
// 任意时刻崩溃后调用 recover() 都会收敛到“完整原件”或“没有原件”，相机内存拍摄的残片不会被删。
//
// 会读写磁盘并计算 SHA-256，不能在 UI 线程调用；一个实例只在一个线程里使用，
// 多个进程或多个实例可以同时操作同一组目录。
class CameraImportStore {
public:
    struct Locations {
        QString originalsRoot;
        QString metadataDir;

        // 图片目录（user-dirs.dirs 的 XDG_PICTURES_DIR，缺省 ~/Pictures）下的 "RawLab Imports"，
        // 以及 $XDG_DATA_HOME/RawLab/CameraImports。
        static Locations defaults();
    };

    // 从相机读取 [offset, offset+size)，失败返回 false。
    using CardReader = std::function<bool(quint64 offset, char* buffer, size_t size)>;

    // 正在接收的一张照片。未 commit 就析构等于放弃，半成品随之删除。
    class Transfer {
    public:
        ~Transfer();
        Transfer(const Transfer&) = delete;
        Transfer& operator=(const Transfer&) = delete;

        // 写入失败后记住错误并忽略后续数据，由 commit 报告：
        // libgphoto2 的多条下载路径不理会写回调的返回值，不能靠它中止。
        void write(const char* data, size_t size);
        CameraError commit(ImportedOriginal* original);

    private:
        friend class CameraImportStore;
        Transfer(CameraImportStore& store, CameraImportManifest::Entry entry, int fd);

        CameraImportStore& store_;
        CameraImportManifest::Entry entry_;
        int fd_ = -1;
        quint64 received_ = 0;
        QCryptographicHash digest_{QCryptographicHash::Sha256};
        CameraError error_;
        bool settled_ = false;
    };

    explicit CameraImportStore(Locations locations);

    const Locations& locations() const noexcept { return locations_; }

    // 收尾以前中断的导入。可以随时重复调用，其他进程正在写的半成品不受影响。
    CameraError recover(CameraRecoveryReport* report);

    // 返回空指针时 error 给出原因。空间不足在下载前就会报告。
    // MemoryCapture 须带上大小和 SHA-256：崩溃后只有内容与之相符才会当成完整照片找回，否则留作残片。
    std::unique_ptr<Transfer> begin(const QString& sourceId, const CapturedPhoto& photo, CameraError* error);

    // 卡里的这张照片是否早已导入且本机原件未变。文件名、大小、时间都一致后再抽样比对内容，
    // 所以计数器清零后的同名照片不会被误认。返回空表示需要完整下载。
    std::optional<ImportedOriginal> findImported(
        const QString& sourceId, const CardPhoto& photo, const CardReader& readCard);

    // 列卡后标出早已导入的照片：清单里有同名、同大小、同时间的记录，且原件还在。
    // 只供界面显示，不读相机也不算摘要；真正导入时仍由 findImported 核对内容。
    void markImported(const QString& sourceId, std::vector<CardPhoto>* photos);

private:
    CameraError publish(const CameraImportManifest::Entry& entry, const QString& sha256, quint64 size,
                        ImportedOriginal* original);
    CameraError recoverEntry(const CameraImportManifest::Entry& entry, CameraRecoveryReport* report);
    ImportedOriginal originalFor(const QString& id, bool reused) const;

    Locations locations_;
    CameraImportManifest manifest_;
};

}  // namespace rawlab
