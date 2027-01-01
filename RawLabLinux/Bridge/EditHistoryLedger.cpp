#include "EditHistoryLedger.h"

#include <cmath>
#include <utility>

namespace rawlab {

EditableSnapshot EditableSnapshot::fromState(const DarkroomState& state) {
    EditableSnapshot snap{};
    snap.params = state.params;
    snap.lookKind = state.lookKind;
    snap.lookId = state.lookId;
    snap.masterRecipeSettingsVersion = state.masterRecipeSettingsVersion;
    snap.recipeOverlay = state.recipeOverlay;
    snap.opticalDiffusion = state.opticalDiffusion;
    snap.filmEmulsion = state.filmEmulsion;
    return snap;
}

void EditableSnapshot::applyToState(DarkroomState& dst) const {
    const bool keepRaster = dst.params.rasterInput;
    const bool keepX3f = dst.params.x3fInput;
    dst.params = params;
    dst.params.rasterInput = keepRaster;
    dst.params.x3fInput = keepX3f;
    dst.lookKind = lookKind;
    dst.lookId = lookId;
    dst.masterRecipeSettingsVersion = masterRecipeSettingsVersion;
    dst.recipeOverlay = recipeOverlay;
    dst.opticalDiffusion = opticalDiffusion;
    dst.filmEmulsion = filmEmulsion;
}

bool EditableSnapshot::sameExceptLocalMasks(const EditableSnapshot& other) const {
    EditableSnapshot probe = *this;
    probe.params.localMasks = other.params.localMasks;
    return probe == other;
}

bool EditableSnapshot::operator==(const EditableSnapshot& other) const {
    const bool strengthEq = (lookKind != QStringLiteral("recipe") ||
                             std::abs(params.lookStrength - other.params.lookStrength) < 1e-6f);
    return params == other.params &&
           strengthEq &&
           lookKind == other.lookKind &&
           lookId == other.lookId &&
           masterRecipeSettingsVersion == other.masterRecipeSettingsVersion &&
           recipeOverlay == other.recipeOverlay &&
           opticalDiffusion.toJson(false) == other.opticalDiffusion.toJson(false) &&
           filmEmulsion.toJson(false) == other.filmEmulsion.toJson(false);
}

void EditHistoryLedger::recordBeforeMutation(
    const DarkroomState& beforeState,
    const QString& labelKey,
    const QString& gestureKey,
    bool interactive
) {
    if (!gestureKey.isEmpty() && activeGestureKey_ == gestureKey && !undoStack_.empty()) {
        if (!interactive) {
            activeGestureKey_.clear();
        }
        return;
    }

    if (!activeGestureKey_.isEmpty()) {
        (void)endGesture({}, beforeState);
    }

    Entry entry{EditableSnapshot::fromState(beforeState), labelKey};
    undoStack_.push_back(std::move(entry));
    displacedUndo_.reset();
    if (undoStack_.size() > kMaxSteps) {
        displacedUndo_ = std::move(undoStack_.front());
        undoStack_.pop_front();
    }
    displacedRedo_ = std::exchange(redoStack_, {});
    activeGestureKey_ = (interactive && !gestureKey.isEmpty()) ? gestureKey : QString();
}

void EditHistoryLedger::dropLastStep() {
    undoStack_.pop_back();
    if (displacedUndo_) {
        undoStack_.push_front(std::move(*displacedUndo_));
        displacedUndo_.reset();
    }
    redoStack_ = std::exchange(displacedRedo_, {});
}

void EditHistoryLedger::finalizeMutation(const DarkroomState& afterState) {
    if (!activeGestureKey_.isEmpty() || undoStack_.empty()) {
        return;
    }
    if (EditableSnapshot::fromState(afterState) == undoStack_.back().snapshot) {
        dropLastStep();
    }
}

bool EditHistoryLedger::endGesture(const QString& gestureKey, const DarkroomState& currentState) {
    if (activeGestureKey_.isEmpty()) {
        return false;
    }
    if (!gestureKey.isEmpty() && activeGestureKey_ != gestureKey) {
        return false;
    }
    activeGestureKey_.clear();
    if (!undoStack_.empty() && EditableSnapshot::fromState(currentState) == undoStack_.back().snapshot) {
        dropLastStep();
        return true;
    }
    return false;
}

bool EditHistoryLedger::cancelGesture(DarkroomState& inOutState) {
    if (activeGestureKey_.isEmpty() || undoStack_.empty()) {
        return false;
    }
    activeGestureKey_.clear();
    undoStack_.back().snapshot.applyToState(inOutState);
    dropLastStep();
    return true;
}

void EditHistoryLedger::clear() noexcept {
    undoStack_.clear();
    redoStack_.clear();
    displacedUndo_.reset();
    displacedRedo_.clear();
    activeGestureKey_.clear();
}

QString EditHistoryLedger::topUndoLabelKey() const {
    return undoStack_.empty() ? QString() : undoStack_.back().labelKey;
}

QString EditHistoryLedger::topRedoLabelKey() const {
    return redoStack_.empty() ? QString() : redoStack_.back().labelKey;
}

bool EditHistoryLedger::undo(DarkroomState& inOutState) {
    (void)endGesture({}, inOutState);
    if (undoStack_.empty()) {
        return false;
    }
    Entry target = std::move(undoStack_.back());
    undoStack_.pop_back();

    Entry redoEntry{EditableSnapshot::fromState(inOutState), target.labelKey};
    redoStack_.push_back(std::move(redoEntry));
    while (redoStack_.size() > kMaxSteps) {
        redoStack_.pop_front();
    }

    target.snapshot.applyToState(inOutState);
    return true;
}

bool EditHistoryLedger::redo(DarkroomState& inOutState) {
    (void)endGesture({}, inOutState);
    if (redoStack_.empty()) {
        return false;
    }
    Entry target = std::move(redoStack_.back());
    redoStack_.pop_back();

    Entry undoEntry{EditableSnapshot::fromState(inOutState), target.labelKey};
    undoStack_.push_back(std::move(undoEntry));
    while (undoStack_.size() > kMaxSteps) {
        undoStack_.pop_front();
    }

    target.snapshot.applyToState(inOutState);
    return true;
}

}  // namespace rawlab
