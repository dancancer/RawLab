#pragma once

#include "sony2fuji_c.h"

#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rawlab {

// 会话级 AI 配置，随渲染或导出任务按值传递。
// 关闭时也带上原来的目录：目录一变，核心会丢掉已校验的模型包，下次开启要重算几百 MB 的摘要。
struct AiSessionConfig {
    bool enabled = false;
    std::string modelDirectory;
    std::string cacheDirectory;
    std::string deviceId;  // 空表示自动选择
};

struct AiDevice {
    QString id;
    QString name;
    QString error;
    uint64_t memoryBytes = 0u;
    bool integrated = false;
    bool available = false;
};

struct AiDeviceInventory {
    std::vector<AiDevice> devices;
    QString recommendedId;
    QString error;

    static AiDeviceInventory fromJson(const QByteArray& json);
};

struct AiCapability {
    bool built = false;     // 核心库编译时是否带 AI
    bool hardware = false;  // 是否有可用的硬件显卡
    AiDeviceInventory inventory;
};

struct AiPrepareRequest {
    std::string photoPath;
    std::string editStateJson;
    std::string lensDatabasePath;
    AiSessionConfig session;
};

struct AiPrepareResult {
    enum class Status { Ready, Cancelled, Failed };
    Status status = Status::Failed;
    QString error;
};

// 返回 false 请求取消。
using AiPrepareProgress = std::function<bool(int phase, uint64_t completed, uint64_t total)>;

// 应用逻辑接触核心 AI 能力的唯一入口，测试用假实现替换后不需要显卡和模型。
class AiDenoiseCore {
public:
    virtual ~AiDenoiseCore() = default;
    virtual AiCapability probe() = 0;
    virtual AiPrepareResult prepare(const AiPrepareRequest& request, const AiPrepareProgress& progress) = 0;
};

std::shared_ptr<AiDenoiseCore> makeNativeAiDenoiseCore();

// 每次渲染前都要调用，否则复用的会话会沿用上一张照片的 AI 开关。
sony2fuji_status configureAiSession(sony2fuji_session* session, const AiSessionConfig& config);
QString aiSessionError(const sony2fuji_session* session, sony2fuji_status status);
// 选定的 AI 显卡是否已不可用（空串表示自动选择，不视为缺失）。
bool isAiDeviceMissing(const std::string& deviceId);

}  // namespace rawlab
