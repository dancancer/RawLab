#pragma once

#include "AiModelTypes.h"

#include <variant>

namespace rawlab {

// AI 降噪的唯一状态。模型管理和当前照片的处理互斥，所以合成一个状态机，
// 界面、预览和导出都只看它，不再各自维护布尔量。
struct AiProbing {};
struct AiUnavailableBuild {};
struct AiNoHardware { QString reason; };
struct AiNoModel { bool downloadCancelled = false; };
struct AiDownloading { uint64_t completed = 0u; uint64_t total = 0u; };
struct AiVerifying {};
struct AiInstalling {};
struct AiReady {
    enum class Photo { Idle, Applied, Cancelled };
    Photo photo = Photo::Idle;
};
struct AiPreparing { int phase = 1; uint64_t completed = 0u; uint64_t total = 0u; };
struct AiFailed {
    enum class Stage { Install, Remove, Prepare };
    Stage stage = Stage::Prepare;
    QString message;
    QString detail;
};

using AiDenoiseState = std::variant<
    AiProbing, AiUnavailableBuild, AiNoHardware, AiNoModel, AiDownloading,
    AiVerifying, AiInstalling, AiReady, AiPreparing, AiFailed>;

namespace ai_event {
struct Probed { bool built = false; bool hardware = false; bool modelInstalled = false; QString reason; };
struct InstallStarted { bool download = true; uint64_t total = 0u; };
struct DownloadProgress { uint64_t completed = 0u; uint64_t total = 0u; };
struct ArchiveVerifying {};
struct PackageInstalling {};
struct ModelInstalled {};
struct ModelMissing { bool cancelled = false; };
struct ModelTaskFailed { AiFailed::Stage stage = AiFailed::Stage::Install; QString message; QString detail; };
struct PrepareStarted {};
struct PrepareProgress { int phase = 1; uint64_t completed = 0u; uint64_t total = 0u; };
struct PrepareSucceeded {};
struct PrepareCancelled {};
struct PrepareFailed { QString message; };
struct PhotoReset {};
}  // namespace ai_event

using AiDenoiseEvent = std::variant<
    ai_event::Probed, ai_event::InstallStarted, ai_event::DownloadProgress, ai_event::ArchiveVerifying,
    ai_event::PackageInstalling, ai_event::ModelInstalled, ai_event::ModelMissing, ai_event::ModelTaskFailed,
    ai_event::PrepareStarted, ai_event::PrepareProgress, ai_event::PrepareSucceeded, ai_event::PrepareCancelled,
    ai_event::PrepareFailed, ai_event::PhotoReset>;

// 纯函数。当前状态下没有意义的事件（例如取消之后才到的进度）原样返回，不改变状态。
AiDenoiseState reduceAiDenoiseState(const AiDenoiseState& state, const AiDenoiseEvent& event);

bool aiModelTaskRunning(const AiDenoiseState& state) noexcept;
// 模型已就位，可以处理照片；处理失败或删除失败时模型仍在。
bool aiModelUsable(const AiDenoiseState& state) noexcept;
bool aiPhotoApplied(const AiDenoiseState& state) noexcept;

}  // namespace rawlab
