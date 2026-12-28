#pragma once

#include "SubjectMaskTypes.h"
#include "../AiDenoise/AiModelStore.h"

namespace rawlab {

// 识别主体用的模型，每档一个包，各占一个目录，用到哪档下载哪档。所有方法只能在后台线程调用，downloadBytes 除外。
class SubjectMaskModels {
public:
    using Descriptors = std::array<std::optional<AiModelDescriptor>, kSubjectMaskLevelCount>;

    static Descriptors bundledDescriptors();

    // storageRoot 下的子目录名是核心给出的模型键；测试里也一样。
    SubjectMaskModels(const QString& storageRoot, const Descriptors& descriptors, AiModelDownloadOptions options = {});

    // 按档位给出已装好的目录，没有下载的为空串。
    std::array<std::string, kSubjectMaskLevelCount> directories() const;
    uint64_t downloadBytes(SubjectMaskLevel level) const;
    AiModelResult download(SubjectMaskLevel level, const std::atomic<bool>& cancelled, const AiModelStore::StageCallback& onStage);
    uint64_t usedBytes() const;
    AiModelResult remove();

private:
    std::vector<AiModelStore> stores_;
};

}  // namespace rawlab
