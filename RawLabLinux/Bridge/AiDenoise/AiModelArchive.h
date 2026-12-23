#pragma once

#include "AiModelTypes.h"

#include <atomic>

namespace rawlab {

// 把 .tar.gz 解到尚不存在的 destinationDir。成员必须与描述符逐一对应：
// 链接、设备、目录穿越、未声明或重复的条目、大小不符、多余数据都会中止，且不会写到目录之外。
AiModelResult extractAiModelArchive(
    const QString& archivePath,
    const QString& destinationDir,
    const AiModelDescriptor& descriptor,
    const std::atomic<bool>& cancelled
);

}  // namespace rawlab
