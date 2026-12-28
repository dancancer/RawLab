#pragma once

#include "AiDenoiseCore.h"
#include "AiDenoiseState.h"
#include "AiModelStore.h"

namespace rawlab {

QString aiDevicePreferencePath(const QString& dataDir);
QString loadAiDevicePreference(const QString& path);
AiSessionConfig makeAiSessionConfig(const std::optional<AiModelLocation>& model, const QString& deviceId);

// 批量导出在自己的线程里使用。遇到第一张启用 AI 的照片时才检测显卡和模型，不依赖界面是否检测过。
class AiExportPreparer {
public:
    AiExportPreparer(std::shared_ptr<AiDenoiseCore> core, std::shared_ptr<AiModelStore> store, QString preferencePath);

    // 返回 AiReady{Applied} 时 outConfig 可用于导出会话；其他状态都说明了为什么不能导出这张照片。
    AiDenoiseState prepare(
        const std::string& photoPath,
        const std::string& editStateJson,
        const std::string& lensDatabasePath,
        const AiPrepareProgress& progress,
        AiSessionConfig& outConfig
    );

private:
    std::shared_ptr<AiDenoiseCore> core_;
    std::shared_ptr<AiModelStore> store_;
    QString preferencePath_;
    std::optional<AiDenoiseState> availability_;
    AiSessionConfig config_;
};

}  // namespace rawlab
