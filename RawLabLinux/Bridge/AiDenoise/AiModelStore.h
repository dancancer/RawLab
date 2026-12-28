#pragma once

#include "AiModelDownload.h"

namespace rawlab {

struct AiModelLocation {
    enum class Source { Override, Downloaded };
    Source source = Source::Downloaded;
    QString directory;
};

enum class AiModelInstallStage { Downloading, Verifying, Installing };

// 模型包的本地仓库，布局与 Mac 相同：<root>/<manifestSha256>/。
// 所有方法都会读写磁盘，只能在后台线程调用。
class AiModelStore {
public:
    using StageCallback = std::function<void(AiModelInstallStage stage, uint64_t completedBytes, uint64_t totalBytes)>;

    static constexpr uint64_t kDiskSpaceMarginBytes = 64ull * 1024ull * 1024ull;

    AiModelStore(
        QString storageRoot,
        std::optional<AiModelDescriptor> descriptor,
        QString overrideDirectory = {},
        AiModelDownloadOptions downloadOptions = {}
    );

    const std::optional<AiModelDescriptor>& descriptor() const noexcept { return descriptor_; }

    // 顺序与 Mac 相同：RAWLAB_AI_MODEL_OVERRIDE 指定的目录，其次是已安装的当前版本。
    // 这里只核对结构和大小；完整摘要在安装时算过，核心建会话时还会再算一次。
    std::optional<AiModelLocation> resolve() const;

    AiModelResult downloadAndInstall(const std::atomic<bool>& cancelled, const StageCallback& onStage);
    AiModelResult importArchive(const QString& archivePath, const std::atomic<bool>& cancelled, const StageCallback& onStage);
    AiModelResult removeDownloaded();
    // 已装好的和没下完的一共占多少空间。
    uint64_t usedBytes() const;

private:
    AiModelResult prepareStorage() const;
    AiModelResult verifyAndPublish(const QString& archivePath, const std::atomic<bool>& cancelled, const StageCallback& onStage) const;
    AiModelResult publish(const QString& stagingDir) const;
    QString temporaryPath(const char* prefix) const;

    QString storageRoot_;
    std::optional<AiModelDescriptor> descriptor_;
    QString overrideDirectory_;
    AiModelDownloadOptions downloadOptions_;
};

}  // namespace rawlab
