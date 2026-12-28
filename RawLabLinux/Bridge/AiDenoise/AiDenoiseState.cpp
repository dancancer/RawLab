#include "AiDenoiseState.h"

namespace rawlab {
namespace {

template <class... T> struct Overloaded : T... { using T::operator()...; };
template <class... T> Overloaded(T...) -> Overloaded<T...>;

bool isBusy(const AiDenoiseState& state) noexcept {
    return aiModelTaskRunning(state) || std::holds_alternative<AiPreparing>(state);
}

bool canStartInstall(const AiDenoiseState& state) noexcept {
    const auto* failed = std::get_if<AiFailed>(&state);
    return std::holds_alternative<AiNoModel>(state) || (failed && failed->stage == AiFailed::Stage::Install);
}

}  // namespace

bool aiModelTaskRunning(const AiDenoiseState& state) noexcept {
    return std::holds_alternative<AiDownloading>(state) || std::holds_alternative<AiVerifying>(state) ||
           std::holds_alternative<AiInstalling>(state);
}

bool aiModelUsable(const AiDenoiseState& state) noexcept {
    if (std::holds_alternative<AiReady>(state) || std::holds_alternative<AiPreparing>(state)) return true;
    const auto* failed = std::get_if<AiFailed>(&state);
    return failed && failed->stage != AiFailed::Stage::Install;
}

bool aiPhotoApplied(const AiDenoiseState& state) noexcept {
    const auto* ready = std::get_if<AiReady>(&state);
    return ready && ready->photo == AiReady::Photo::Applied;
}

AiDenoiseState reduceAiDenoiseState(const AiDenoiseState& state, const AiDenoiseEvent& event) {
    const bool preparing = std::holds_alternative<AiPreparing>(state);
    return std::visit(Overloaded{
        [&](const ai_event::Probed& e) -> AiDenoiseState {
            if (isBusy(state)) return state;
            if (!e.built) return AiUnavailableBuild{};
            if (!e.hardware) return AiNoHardware{e.reason};
            if (!e.modelInstalled) return AiNoModel{};
            return aiModelUsable(state) ? state : AiDenoiseState(AiReady{});
        },
        [&](const ai_event::InstallStarted& e) -> AiDenoiseState {
            if (!canStartInstall(state)) return state;
            if (e.download) return AiDownloading{0u, e.total};
            return AiVerifying{};
        },
        [&](const ai_event::DownloadProgress& e) -> AiDenoiseState {
            if (!std::holds_alternative<AiDownloading>(state)) return state;
            return AiDownloading{e.completed, e.total};
        },
        [&](const ai_event::ArchiveVerifying&) -> AiDenoiseState {
            return std::holds_alternative<AiDownloading>(state) ? AiDenoiseState(AiVerifying{}) : state;
        },
        [&](const ai_event::PackageInstalling&) -> AiDenoiseState {
            return std::holds_alternative<AiVerifying>(state) ? AiDenoiseState(AiInstalling{}) : state;
        },
        [&](const ai_event::ModelInstalled&) -> AiDenoiseState {
            return aiModelTaskRunning(state) ? AiDenoiseState(AiReady{}) : state;
        },
        [&](const ai_event::ModelMissing& e) -> AiDenoiseState {
            if (preparing || !(aiModelTaskRunning(state) || aiModelUsable(state))) return state;
            return AiNoModel{e.cancelled};
        },
        [&](const ai_event::ModelTaskFailed& e) -> AiDenoiseState {
            const bool matches = e.stage == AiFailed::Stage::Install ? aiModelTaskRunning(state) : aiModelUsable(state);
            if (preparing || !matches) return state;
            return AiFailed{e.stage, e.message, e.detail};
        },
        [&](const ai_event::PrepareStarted&) -> AiDenoiseState {
            return aiModelUsable(state) ? AiDenoiseState(AiPreparing{}) : state;
        },
        [&](const ai_event::PrepareProgress& e) -> AiDenoiseState {
            return preparing ? AiDenoiseState(AiPreparing{e.phase, e.completed, e.total}) : state;
        },
        [&](const ai_event::PrepareSucceeded&) -> AiDenoiseState {
            return preparing ? AiDenoiseState(AiReady{AiReady::Photo::Applied}) : state;
        },
        [&](const ai_event::PrepareCancelled&) -> AiDenoiseState {
            return preparing ? AiDenoiseState(AiReady{AiReady::Photo::Cancelled}) : state;
        },
        [&](const ai_event::PrepareFailed& e) -> AiDenoiseState {
            return aiModelUsable(state) ? AiDenoiseState(AiFailed{AiFailed::Stage::Prepare, e.message, {}}) : state;
        },
        [&](const ai_event::PhotoReset&) -> AiDenoiseState {
            const auto* failed = std::get_if<AiFailed>(&state);
            const bool photoState = preparing || std::holds_alternative<AiReady>(state) ||
                                    (failed && failed->stage == AiFailed::Stage::Prepare);
            return photoState ? AiDenoiseState(AiReady{}) : state;
        }
    }, event);
}

}  // namespace rawlab
