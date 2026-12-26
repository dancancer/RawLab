#pragma once

#include "../AiDenoise/AiModelStore.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace rawlab {

// 「选择物体」要下载的识别模型。一个 AiModelStore 放在 <dataDir>/AI/ObjectMask，开启断点续传，
// 每次启动后第一次使用前做一次逐文件完整 SHA-256 校验；坏包会被删掉并按缺失上报。
// 除了 hasDescriptor / downloadBytes 之外的方法都会读写磁盘，只能在后台线程调用。
class ObjectMaskModel {
public:
    enum class Status { Ready, Missing, Damaged, Failed, OutOfMemory };

    struct Resolved {
        Status status = Status::Missing;
        QString directory;
    };

    static std::optional<AiModelDescriptor> bundledDescriptor();
    static Status classifyVerifyFailure(sony2fuji_status status, const QByteArray& errorJson);

    ObjectMaskModel(
        const QString& storageRoot,
        std::optional<AiModelDescriptor> descriptor,
        AiModelDownloadOptions options = {}
    );

    bool hasDescriptor() const noexcept { return store_.descriptor().has_value(); }
    uint64_t downloadBytes() const noexcept;
    uint64_t usedBytes() const;

    // 核对已安装的模型包。每次进程启动首次使用前校验完整 SHA-256，坏包直接删除并返回 Damaged。
    Resolved resolveVerified();
    AiModelResult download(const std::atomic<bool>& cancelled, const AiModelStore::StageCallback& onStage);
    AiModelResult remove();

private:
    QString storageRoot_;
    AiModelStore store_;
    mutable std::mutex mutex_;
    bool verified_ = false;
};

}  // namespace rawlab
