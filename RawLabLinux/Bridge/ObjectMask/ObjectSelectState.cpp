#include "ObjectSelectState.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

void appendEffects(std::vector<ObjectSelectState::Effect>& target, std::vector<ObjectSelectState::Effect> extra) {
    for (auto& effect : extra) target.push_back(std::move(effect));
}

}  // namespace

std::optional<ObjectMaskPhoto> ObjectSelectState::photo() const {
    if (!tool_) return std::nullopt;
    return tool_->photo;
}

ObjectPrompt ObjectSelectState::prompt() const {
    if (!tool_ || tool_->steps.empty()) return {};
    return tool_->steps.back();
}

std::optional<ObjectSelection> ObjectSelectState::selection() const {
    if (!tool_ || !tool_->shown) return std::nullopt;
    return tool_->shown->selection;
}

bool ObjectSelectState::canFinish() const noexcept {
    if (!tool_ || tool_->finishing) return false;
    return isFinding() || (tool_->shown && tool_->shown->ask == ask_ && tool_->shown->selection.has_value());
}

std::optional<ObjectSelectState::Hint> ObjectSelectState::hint(bool slow) const noexcept {
    if (!tool_) {
        return notice_ ? std::optional<Hint>(Hint::fromNotice(*notice_)) : std::nullopt;
    }
    if (session_ == Session::ModelMissing) return Hint::simple(HintKind::ModelMissing);
    if (tool_->finishing) return Hint::simple(HintKind::Refining);
    if (notice_) return Hint::fromNotice(*notice_);
    if (isFinding() && slow) return Hint::simple(HintKind::Finding);
    if (!tool_->shown || !tool_->shown->selection) {
        return Hint::simple(session_ == Session::Ready ? HintKind::Draw : HintKind::Preparing);
    }
    const ObjectPrompt current = prompt();
    const int modifications = static_cast<int>(current.points.size()) - (current.box.has_value() ? 0 : 1);
    return Hint::simple(modifications >= 3 ? HintKind::StillWrong : HintKind::Correct);
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::open(const ObjectMaskPhoto& photo, bool hasRoom) {
    if (tool_) return {};
    if (!hasRoom) {
        notice_ = Notice::StackFull;
        return {};
    }
    // 上一个物体留下的照片特征还能用，就不用重新看一遍。
    if (session_ != Session::Ready || sessionPhoto_ != photo) session_ = Session::Closed;
    ask_ += 1;
    notice_.reset();
    Tool next;
    next.photo = photo;
    tool_ = std::move(next);
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::draw(const QRectF& box) {
    if (!std::isfinite(box.left()) || !std::isfinite(box.top()) ||
        !std::isfinite(box.right()) || !std::isfinite(box.bottom())) {
        return {};
    }
    const double x0 = std::clamp(std::min(box.left(), box.right()), 0.0, 1.0);
    const double y0 = std::clamp(std::min(box.top(), box.bottom()), 0.0, 1.0);
    const double x1 = std::clamp(std::max(box.left(), box.right()), 0.0, 1.0);
    const double y1 = std::clamp(std::max(box.top(), box.bottom()), 0.0, 1.0);
    if (x1 <= x0 || y1 <= y0) return {};
    const QRectF whole(x0, y0, x1 - x0, y1 - y0);
    return change([&whole](std::vector<ObjectPrompt>& steps) {
        ObjectPrompt next;
        next.box = whole;
        steps.push_back(std::move(next));
    });
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::click(double x, double y, std::optional<size_t> hit) {
    if (!tool_) return {};
    ObjectPrompt next = prompt();
    if (hit && *hit < next.points.size()) {
        next.points.erase(next.points.begin() + static_cast<ptrdiff_t>(*hit));
        if (next.isEmpty()) next = ObjectPrompt{};
    } else if (next.isEmpty() || (tool_->shown && tool_->shown->ask == ask_ && !tool_->shown->selection)) {
        next = ObjectPrompt{};
        next.points.emplace_back(x, y, true);
    } else if (next.points.size() >= ObjectPrompt::kMaxPoints) {
        notice_ = Notice::TooManyPoints;
        return {};
    } else {
        const auto currentSelection = selection();
        const bool inside = currentSelection && currentSelection->contains(x, y);
        next.points.emplace_back(x, y, !inside);
    }
    return change([next = std::move(next)](std::vector<ObjectPrompt>& steps) mutable {
        steps.push_back(std::move(next));
    });
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::stepBack() {
    if (!canStepBack()) return {};
    return change([](std::vector<ObjectPrompt>& steps) { steps.pop_back(); });
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::finish() {
    if (!canFinish() || !tool_) return {};
    tool_->finishing = true;
    if (tool_->stage == Stage::Idle) {  // 上一次修边缘没成
        tool_->stage = Stage::Coarse;
        tool_->reopened = false;
        tool_->stalled = false;
    }
    if (notice_ != Notice::EdgesNotRefined) notice_.reset();
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::cancel() {
    if (!tool_) return {};
    endTool();
    notice_.reset();
    if (session_ != Session::Ready) {
        session_ = Session::Closed;
        return {Effect::cancel(), Effect::close()};
    }
    return {Effect::cancel(), Effect::idle()};
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::leave() {
    if (!tool_ && session_ == Session::Closed) {
        notice_.reset();
        return {};
    }
    endTool();
    notice_.reset();
    session_ = Session::Closed;
    return {Effect::cancel(), Effect::close()};
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::photoChanged(const ObjectMaskPhoto& photo) {
    if (!tool_ || tool_->photo == photo) return {};
    const bool lost = !tool_->steps.empty();
    endTool();
    ask_ += 1;
    session_ = Session::Closed;
    Tool next;
    next.photo = photo;
    tool_ = std::move(next);
    notice_ = lost ? std::optional<Notice>(Notice::PhotoChanged) : std::nullopt;
    std::vector<Effect> out{Effect::cancel(), Effect::close()};
    appendEffects(out, advance());
    return out;
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::modelInstalled() {
    if (session_ != Session::ModelMissing) return {};
    session_ = Session::Closed;
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::suspend() {
    if (suspended_) return {};
    suspended_ = true;
    if (!tool_ && session_ == Session::Closed) return {};
    selecting_.reset();
    // 换一个编号，中断前发出的请求就都作废。
    const bool current = tool_ && tool_->shown && tool_->shown->ask == ask_;
    ask_ += 1;
    if (current) tool_->shown->ask = ask_;
    if (tool_) {
        if (tool_->stage == Stage::Settling || tool_->stage == Stage::Refining) tool_->stage = Stage::Coarse;
        else if (tool_->stage == Stage::Writing) tool_->stage = Stage::Refined;
    }
    if (session_ == Session::Opening) session_ = Session::Closed;
    return {Effect::cancel(), session_ == Session::Ready ? Effect::idle() : Effect::close()};
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::resume() {
    suspended_ = false;
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::opened(
    const Ticket& ticket,
    std::optional<ObjectMaskFailure> failure
) {
    if (ticket.opening != opening_ || session_ != Session::Opening) return {};
    session_ = Session::Closed;
    if (!failure) {
        session_ = Session::Ready;
        sessionPhoto_ = ticket.photo;
    } else if (*failure == ObjectMaskFailure::ModelMissing) {
        session_ = Session::ModelMissing;
        if (tool_) tool_->finishing = false;
    } else {
        return fail(*failure);
    }
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::selected(
    const Ticket& ticket,
    const SelectionResult& result
) {
    if (ticket.opening != opening_ || selecting_ != ticket.ask) return {};
    selecting_.reset();
    if (ticket.ask != ask_ || !tool_ || tool_->stage != Stage::Asking) return advance();
    return accept(result, Stage::Coarse);
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::settled(const Ticket& ticket) {
    if (!isCurrent(ticket) || !tool_ || tool_->stage != Stage::Settling) return {};
    tool_->stage = Stage::Refining;
    return {Effect::refine(ticket, prompt())};
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::refined(
    const Ticket& ticket,
    const SelectionResult& result
) {
    if (!isCurrent(ticket) || !tool_ || tool_->stage != Stage::Refining) return {};
    return accept(result, Stage::Refined);
}

bool ObjectSelectState::mayWrite(const Ticket& ticket, const ObjectMaskPhoto& photo) const noexcept {
    return isCurrent(ticket) && tool_ && tool_->stage == Stage::Writing && ticket.photo == photo && !suspended_;
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::written(const Ticket& ticket) {
    if (!isCurrent(ticket) || !tool_ || tool_->stage != Stage::Writing) return {};
    endTool();
    return {Effect::idle()};
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::notWritten(const Ticket& ticket) {
    if (!isCurrent(ticket) || !tool_ || tool_->stage != Stage::Writing) return {};
    tool_->stage = Stage::Refined;
    tool_->finishing = false;
    notice_ = Notice::StackFull;
    return {};
}

bool ObjectSelectState::operator==(const ObjectSelectState& other) const noexcept {
    return tool_ == other.tool_ && session_ == other.session_ && sessionPhoto_ == other.sessionPhoto_ &&
           opening_ == other.opening_ && ask_ == other.ask_ && selecting_ == other.selecting_ &&
           suspended_ == other.suspended_ && notice_ == other.notice_;
}

std::optional<ObjectSelectState::Ticket> ObjectSelectState::currentTicket() const {
    if (!tool_) return std::nullopt;
    return Ticket{opening_, ask_, tool_->photo};
}

bool ObjectSelectState::isCurrent(const Ticket& ticket) const noexcept {
    if (!tool_) return false;
    return ticket.opening == opening_ && ticket.ask == ask_ && ticket.photo == tool_->photo;
}

void ObjectSelectState::endTool() {
    tool_.reset();
    selecting_.reset();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::change(
    const std::function<void(std::vector<ObjectPrompt>&)>& edit
) {
    if (!tool_) return {};
    const bool refining = tool_->stage == Stage::Refining;
    edit(tool_->steps);
    ask_ += 1;
    notice_.reset();
    tool_->finishing = false;
    tool_->reopened = false;
    tool_->stalled = false;
    const bool empty = tool_->steps.empty() || tool_->steps.back().isEmpty();
    tool_->stage = empty ? Stage::Idle : Stage::Asking;
    if (empty) tool_->shown.reset();
    std::vector<Effect> out;
    if (refining) out.push_back(Effect::cancelRefine());
    appendEffects(out, advance());
    return out;
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::accept(const SelectionResult& result, Stage stage) {
    if (const auto* failure = std::get_if<ObjectMaskFailure>(&result)) {
        return fail(*failure);
    }
    const auto& maybeSelection = std::get<std::optional<ObjectSelection>>(result);
    if (maybeSelection) {
        if (tool_) {
            tool_->shown = Shown{ask_, maybeSelection};
            tool_->stage = stage;
        }
        if (stage == Stage::Refined && !maybeSelection->hasFineEdge) notice_ = Notice::EdgesNotRefined;
    } else {
        if (tool_) {
            tool_->shown = Shown{ask_, std::nullopt};
            tool_->stage = Stage::Idle;
            tool_->finishing = false;
        }
        notice_ = Notice::NothingFound;
    }
    return advance();
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::fail(ObjectMaskFailure failure) {
    if (!tool_) return {};
    std::vector<Effect> effects;
    if (failure == ObjectMaskFailure::Failed || failure == ObjectMaskFailure::ModelMissing) {
        if (session_ == Session::Ready) effects.push_back(Effect::close());
        session_ = Session::Closed;
        if (!tool_->reopened) {
            tool_->reopened = true;
            if (prompt().isEmpty()) tool_->stage = Stage::Idle;
            else if (tool_->shown && tool_->shown->ask == ask_) tool_->stage = Stage::Coarse;
            else tool_->stage = Stage::Asking;
            appendEffects(effects, advance());
            return effects;
        }
    }
    tool_->finishing = false;
    tool_->stage = Stage::Idle;
    tool_->stalled = (session_ == Session::Closed);
    switch (failure) {
        case ObjectMaskFailure::Failed:
        case ObjectMaskFailure::ModelMissing:
            notice_ = Notice::Failed;
            break;
        case ObjectMaskFailure::OutOfMemory:
            notice_ = Notice::OutOfMemory;
            break;
        case ObjectMaskFailure::DeviceMissing:
            notice_ = Notice::DeviceMissing;
            break;
        case ObjectMaskFailure::MaskTooLarge:
            notice_ = Notice::MaskTooLarge;
            break;
        case ObjectMaskFailure::Cancelled:
            break;
        case ObjectMaskFailure::Unsupported:
            endTool();
            session_ = Session::Closed;
            notice_ = Notice::Unsupported;
            return {Effect::close()};
    }
    return effects;
}

std::vector<ObjectSelectState::Effect> ObjectSelectState::advance() {
    if (!tool_ || suspended_) return {};
    if (session_ == Session::Closed) {
        if (tool_->stalled) return {};
        opening_ += 1;
        session_ = Session::Opening;
        selecting_.reset();
        const auto ticket = currentTicket();
        return ticket ? std::vector<Effect>{Effect::open(*ticket)} : std::vector<Effect>{};
    }
    const auto ticket = currentTicket();
    if (session_ != Session::Ready || !ticket) return {};
    if (tool_->stage == Stage::Asking) {
        if (selecting_.has_value()) return {};
        selecting_ = ask_;
        return {Effect::select(*ticket, prompt())};
    }
    if (tool_->stage == Stage::Coarse && !tool_->finishing) {
        tool_->stage = Stage::Settling;
        return {Effect::settle(*ticket)};
    }
    if ((tool_->stage == Stage::Coarse || tool_->stage == Stage::Settling) && tool_->finishing) {
        tool_->stage = Stage::Refining;
        return {Effect::refine(*ticket, prompt())};
    }
    if (tool_->stage == Stage::Refined && tool_->finishing) {
        if (!tool_->shown || !tool_->shown->selection) return {};
        tool_->stage = Stage::Writing;
        return {Effect::write(*ticket, *tool_->shown->selection)};
    }
    return {};
}

}  // namespace rawlab
