#pragma once

#include "CatalogModels.h"

#include <QString>

#include <cstddef>
#include <deque>

namespace rawlab {

struct EditableSnapshot {
    SdrDevelopParams params{};
    QString lookKind = QStringLiteral("neutral");
    QString lookId;
    int masterRecipeSettingsVersion = 5;
    AnalogDiffusionState opticalDiffusion{};
    AnalogFilmState filmEmulsion{};

    static EditableSnapshot fromState(const DarkroomState& state);
    void applyToState(DarkroomState& dst) const;

    bool sameExceptLocalMasks(const EditableSnapshot& other) const;
    bool operator==(const EditableSnapshot& other) const;
    bool operator!=(const EditableSnapshot& other) const { return !(*this == other); }
};

class EditHistoryLedger {
public:
    static constexpr size_t kMaxSteps = 100u;

    struct Entry {
        EditableSnapshot snapshot;
        QString labelKey;
    };

    void recordBeforeMutation(
        const DarkroomState& beforeState,
        const QString& labelKey,
        const QString& gestureKey,
        bool interactive
    );
    void finalizeMutation(const DarkroomState& afterState);
    bool endGesture(const QString& gestureKey, const DarkroomState& currentState);
    bool cancelGesture(DarkroomState& inOutState);
    void breakGesture() noexcept { activeGestureKey_.clear(); }
    void clear() noexcept;

    bool gestureActive() const noexcept { return !activeGestureKey_.isEmpty(); }
    bool canUndo() const noexcept { return !undoStack_.empty(); }
    bool canRedo() const noexcept { return !redoStack_.empty(); }
    int undoCount() const noexcept { return static_cast<int>(undoStack_.size()); }
    int redoCount() const noexcept { return static_cast<int>(redoStack_.size()); }
    QString topUndoLabelKey() const;
    QString topRedoLabelKey() const;

    bool undo(DarkroomState& inOutState);
    bool redo(DarkroomState& inOutState);

private:
    std::deque<Entry> undoStack_;
    std::deque<Entry> redoStack_;
    std::deque<Entry> gestureRedo_;  // 手势开始时清掉的重做步骤，放弃手势时还回去
    QString activeGestureKey_;
};

}  // namespace rawlab
