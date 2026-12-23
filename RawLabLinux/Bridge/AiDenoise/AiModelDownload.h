#pragma once

#include "AiModelTypes.h"

#include <atomic>
#include <functional>

namespace rawlab {

struct AiModelDownloadOptions {
    bool allowLoopbackHttp = false;  // 仅供测试里的本机服务器使用，正式构建始终只走 HTTPS
    int inactivityTimeoutMs = 60000;
};

// 在调用线程上同步下载到新文件 partPath，与 Mac / Windows 一样每次从头开始、可随时取消。
// 只接受 200 响应和 HTTPS 跳转，收到的字节数必须与描述符一致。不得在界面线程调用。
AiModelResult downloadAiModelArchive(
    const AiModelDescriptor& descriptor,
    const QString& partPath,
    const AiModelDownloadOptions& options,
    const std::atomic<bool>& cancelled,
    const std::function<void(uint64_t completedBytes)>& onProgress
);

}  // namespace rawlab
