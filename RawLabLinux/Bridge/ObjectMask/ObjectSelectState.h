#pragma once

#include "ObjectSelection.h"

#include <functional>
#include <optional>
#include <variant>
#include <vector>

namespace rawlab {

// 「选择物体」工具的状态。只有规则，不碰界面、线程和模型：每件事是一个方法，返回接下来要做的事，由客户端照做，
// 做完再用同一张 Ticket 报告结果。与 Shared/RawLabKit/ObjectMask/ObjectSelectState.swift 保持一致。
class ObjectSelectState {
public:
    // 一次请求的身份。返回时 opening 和 ask 都还是现在的才接受。
    struct Ticket {
        int opening = 0;
        int ask = 0;
        ObjectMaskPhoto photo;

        bool operator==(const Ticket& other) const noexcept {
            return opening == other.opening && ask == other.ask && photo == other.photo;
        }
        bool operator!=(const Ticket& other) const noexcept { return !(*this == other); }
    };

    enum class EffectKind {
        Open,
        Select,
        Settle,
        Refine,
        Write,
        CancelRefine,
        Cancel,
        Idle,
        Close
    };

    struct Effect {
        EffectKind kind = EffectKind::Cancel;
        Ticket ticket;
        ObjectPrompt prompt;
        ObjectSelection selection;

        static Effect open(Ticket t) { return Effect{EffectKind::Open, std::move(t), {}, {}}; }
        static Effect select(Ticket t, ObjectPrompt p) { return Effect{EffectKind::Select, std::move(t), std::move(p), {}}; }
        static Effect settle(Ticket t) { return Effect{EffectKind::Settle, std::move(t), {}, {}}; }
        static Effect refine(Ticket t, ObjectPrompt p) { return Effect{EffectKind::Refine, std::move(t), std::move(p), {}}; }
        static Effect write(Ticket t, ObjectSelection s) { return Effect{EffectKind::Write, std::move(t), {}, std::move(s)}; }
        static Effect cancelRefine() { return Effect{EffectKind::CancelRefine, {}, {}, {}}; }
        static Effect cancel() { return Effect{EffectKind::Cancel, {}, {}, {}}; }
        static Effect idle() { return Effect{EffectKind::Idle, {}, {}, {}}; }
        static Effect close() { return Effect{EffectKind::Close, {}, {}, {}}; }

        bool operator==(const Effect& other) const noexcept {
            return kind == other.kind && ticket == other.ticket && prompt == other.prompt && selection == other.selection;
        }
        bool operator!=(const Effect& other) const noexcept { return !(*this == other); }
    };

    enum class Notice {
        NothingFound,
        EdgesNotRefined,
        PhotoChanged,
        TooManyPoints,
        Failed,
        Unsupported,
        DeviceMissing,
        MaskTooLarge,
        OutOfMemory,
        StackFull
    };

    enum class HintKind {
        ModelMissing,
        Preparing,
        Draw,
        Finding,
        Correct,
        StillWrong,
        Refining,
        Notice
    };

    struct Hint {
        HintKind kind = HintKind::Draw;
        std::optional<Notice> notice;

        static Hint simple(HintKind k) noexcept { return Hint{k, std::nullopt}; }
        static Hint fromNotice(Notice n) noexcept { return Hint{HintKind::Notice, n}; }

        bool operator==(const Hint& other) const noexcept { return kind == other.kind && notice == other.notice; }
        bool operator!=(const Hint& other) const noexcept { return !(*this == other); }
    };

    // 结果为成功（selection 为空表示什么都没选中）或失败。
    using SelectionResult = std::variant<std::optional<ObjectSelection>, ObjectMaskFailure>;

    ObjectSelectState() = default;

    // 给界面看
    bool isOpen() const noexcept { return tool_.has_value(); }
    std::optional<ObjectMaskPhoto> photo() const;
    ObjectPrompt prompt() const;
    std::optional<ObjectSelection> selection() const;
    bool canStepBack() const noexcept { return tool_ && !tool_->steps.empty(); }
    bool isFinishing() const noexcept { return tool_ && tool_->finishing; }
    bool isFinding() const noexcept { return tool_ && tool_->stage == Stage::Asking && session_ != Session::ModelMissing; }
    bool canFinish() const noexcept;
    std::optional<Notice> notice() const noexcept { return notice_; }
    std::optional<Hint> hint(bool slow) const noexcept;

    // 用户的动作
    std::vector<Effect> open(const ObjectMaskPhoto& photo, bool hasRoom = true);
    std::vector<Effect> draw(const QRectF& box);
    std::vector<Effect> click(double x, double y, std::optional<size_t> hit = std::nullopt);
    std::vector<Effect> stepBack();
    std::vector<Effect> finish();
    std::vector<Effect> cancel();

    // 照片、窗口和模型的变化
    std::vector<Effect> leave();
    std::vector<Effect> photoChanged(const ObjectMaskPhoto& photo);
    std::vector<Effect> modelInstalled();
    std::vector<Effect> suspend();
    std::vector<Effect> resume();

    // 结果
    std::vector<Effect> opened(const Ticket& ticket, std::optional<ObjectMaskFailure> failure);
    std::vector<Effect> selected(const Ticket& ticket, const SelectionResult& result);
    std::vector<Effect> settled(const Ticket& ticket);
    std::vector<Effect> refined(const Ticket& ticket, const SelectionResult& result);
    bool mayWrite(const Ticket& ticket, const ObjectMaskPhoto& photo) const noexcept;
    std::vector<Effect> written(const Ticket& ticket);
    std::vector<Effect> notWritten(const Ticket& ticket);

    bool operator==(const ObjectSelectState& other) const noexcept;
    bool operator!=(const ObjectSelectState& other) const noexcept { return !(*this == other); }

private:
    enum class Session { Closed, Opening, Ready, ModelMissing };
    enum class Stage { Idle, Asking, Coarse, Settling, Refining, Refined, Writing };

    struct Shown {
        int ask = 0;
        std::optional<ObjectSelection> selection;

        bool operator==(const Shown& other) const noexcept { return ask == other.ask && selection == other.selection; }
    };

    struct Tool {
        ObjectMaskPhoto photo;
        std::vector<ObjectPrompt> steps;
        std::optional<Shown> shown;
        Stage stage = Stage::Idle;
        bool finishing = false;
        bool reopened = false;
        bool stalled = false;

        bool operator==(const Tool& other) const noexcept {
            return photo == other.photo && steps == other.steps && shown == other.shown &&
                   stage == other.stage && finishing == other.finishing && reopened == other.reopened &&
                   stalled == other.stalled;
        }
    };

    std::optional<Ticket> currentTicket() const;
    bool isCurrent(const Ticket& ticket) const noexcept;
    void endTool();
    std::vector<Effect> change(const std::function<void(std::vector<ObjectPrompt>&)>& edit);
    std::vector<Effect> accept(const SelectionResult& result, Stage stage);
    std::vector<Effect> fail(ObjectMaskFailure failure);
    std::vector<Effect> advance();

    std::optional<Tool> tool_;
    Session session_ = Session::Closed;
    std::optional<ObjectMaskPhoto> sessionPhoto_;
    int opening_ = 0;
    int ask_ = 0;
    std::optional<int> selecting_;
    bool suspended_ = false;
    std::optional<Notice> notice_;
};

}  // namespace rawlab
