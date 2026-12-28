#pragma once

#include "AiModelTypes.h"

#include <atomic>
#include <functional>

namespace rawlab {

struct AiModelDownloadOptions {
    bool allowLoopbackHttp = false;  // 仅供测试里的本机服务器使用，正式构建始终只走 HTTPS
    int inactivityTimeoutMs = 60000;
    bool resume = false;  // 中断后留下已经下好的部分，下次从那里接着下
};

// 在调用线程上同步下载到 partPath，可随时取消。不续传时 partPath 必须还不存在；续传时接在已有内容后面。
// 只接受完整的响应（续传时也接受从要求的位置接着给的响应）和 HTTPS 跳转，字节总数必须与描述符一致。
// 不得在界面线程调用。
AiModelResult downloadAiModelArchive(
    const AiModelDescriptor& descriptor,
    const QString& partPath,
    const AiModelDownloadOptions& options,
    const std::atomic<bool>& cancelled,
    const std::function<void(uint64_t completedBytes)>& onProgress
);

}  // namespace rawlab
