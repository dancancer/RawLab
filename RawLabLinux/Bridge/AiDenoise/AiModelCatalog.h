#pragma once

#include "AiModelTypes.h"

namespace rawlab {

// Linux 与 Windows 共用同一套 ONNX 模型包（v2：5 个 .onnx、清单和 Ansel / DualDn / NAFNet 许可）。
// 平台到描述符的对应关系只写在这里，catalog.json 不为 Linux 另立条目。
inline constexpr char kLinuxAiModelPlatform[] = "windows-x64";

std::optional<AiModelDescriptor> resolveAiModelDescriptor(
    const QByteArray& catalogJson,
    bool allowLoopbackHttp = false,
    QString* errorOut = nullptr
);

// 读取编译进程序的 Shared/ai-models/catalog.json，不依赖运行时目录。
std::optional<AiModelDescriptor> bundledAiModelDescriptor(QString* errorOut = nullptr);

}  // namespace rawlab
