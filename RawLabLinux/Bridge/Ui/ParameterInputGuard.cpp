#include "ParameterInputGuard.h"

#include <QEvent>
#include <QJSEngine>
#include <QMetaObject>
#include <QMouseEvent>
#include <QQmlEngine>

#include <algorithm>
#include <cmath>

namespace rawlab {

ParameterInputGuard::ParameterInputGuard(QObject* parent) : QObject(parent) {}

ParameterInputGuard* ParameterInputGuard::instance() {
    static ParameterInputGuard* s_instance = []() {
        auto* guard = new ParameterInputGuard();
        QJSEngine::setObjectOwnership(guard, QJSEngine::CppOwnership);
        return guard;
    }();
    return s_instance;
}

ParameterInputGuard* ParameterInputGuard::create(QQmlEngine* /*qmlEngine*/, QJSEngine* /*jsEngine*/) {
    auto* guard = instance();
    QJSEngine::setObjectOwnership(guard, QJSEngine::CppOwnership);
    return guard;
}

void ParameterInputGuard::commitPendingInputs() {
    instance()->commitAll();
}

void ParameterInputGuard::cancelPendingInputs() {
    instance()->cancelAll();
}

bool ParameterInputGuard::hasActiveOrDirtyInputs() {
    return instance()->hasPendingInputs();
}

void ParameterInputGuard::registerField(QQuickItem* rowItem, QQuickItem* inputItem, QQuickItem* boxItem) {
    if (!rowItem || !inputItem || !boxItem) return;
    pruneDeadEntries();
    for (auto& entry : fields_) {
        if (entry.row == rowItem) {
            entry.input = inputItem;
            entry.box = boxItem;
            return;
        }
    }
    fields_.push_back(FieldEntry{rowItem, inputItem, boxItem});
}

void ParameterInputGuard::unregisterField(QQuickItem* rowItem) {
    if (activeRow_ == rowItem) {
        activeRow_.clear();
    }
    fields_.erase(
        std::remove_if(fields_.begin(), fields_.end(), [rowItem](const FieldEntry& e) {
            return e.row.isNull() || e.row == rowItem;
        }),
        fields_.end()
    );
}

void ParameterInputGuard::notifyFieldFocused(QQuickItem* rowItem, bool focused) {
    if (!rowItem) return;
    if (focused) {
        activeRow_ = rowItem;
        ensureWindowFilter(rowItem->window());
    } else if (activeRow_ == rowItem) {
        activeRow_.clear();
    }
}

bool ParameterInputGuard::isFieldNavigable(const FieldEntry& entry) {
    if (entry.row.isNull() || entry.input.isNull() || entry.box.isNull()) return false;
    if (entry.row->width() <= 1.0 || entry.row->height() <= 1.0) return false;
    for (const QQuickItem* cur = entry.input.data(); cur != nullptr; cur = cur->parentItem()) {
        if (!cur->isVisible() || !cur->isEnabled()) return false;
    }
    return true;
}

void ParameterInputGuard::scrollItemIntoViewIfNeeded(QQuickItem* item) {
    if (!item) return;
    // 若输入框位于 ScrollView/Flickable 内，Tab 跳出可见区时顺带把该行滚到可见范围。
    for (QQuickItem* anc = item->parentItem(); anc != nullptr; anc = anc->parentItem()) {
        if (!anc->inherits("QQuickFlickable")) continue;
        const qreal vpH = anc->height();
        const qreal contentH = anc->property("contentHeight").toReal();
        if (vpH <= 0.0 || contentH <= vpH) break;
        const qreal curY = anc->property("contentY").toReal();
        const QPointF rel = item->mapToItem(anc, QPointF(0.0, 0.0));
        const qreal top = rel.y();
        const qreal bottom = rel.y() + item->height();
        qreal nextY = curY;
        if (top < 8.0) {
            nextY = curY + top - 8.0;
        } else if (bottom > vpH - 8.0) {
            nextY = curY + (bottom - vpH) + 8.0;
        } else {
            break;
        }
        const qreal maxY = std::max<qreal>(0.0, contentH - vpH);
        anc->setProperty("contentY", std::clamp(nextY, static_cast<qreal>(0.0), maxY));
        break;
    }
}

bool ParameterInputGuard::focusAdjacent(QQuickItem* currentRow, int delta) {
    if (!currentRow || delta == 0) return false;
    pruneDeadEntries();

    // 先提交当前框里的有效输入，不清空焦点（马上切到目标框，避免中间闪烁）。
    (void)QMetaObject::invokeMethod(currentRow, "commitFromGuard", Q_ARG(QVariant, false));

    QQuickWindow* win = currentRow->window();
    if (!win) return false;

    struct Candidate {
        QPointer<QQuickItem> row;
        qreal sceneY = 0.0;
        qreal sceneX = 0.0;
    };
    std::vector<Candidate> list;
    list.reserve(fields_.size());
    for (const auto& entry : fields_) {
        if (!isFieldNavigable(entry)) continue;
        if (entry.row->window() != win) continue;
        const QPointF pos = entry.box->mapToScene(QPointF(0.0, 0.0));
        list.push_back(Candidate{entry.row, pos.y(), pos.x()});
    }
    if (list.empty()) return false;

    // 按视觉上从上到下、同排从左到右排序，保证 Tab / Shift+Tab 顺序和界面一致。
    std::stable_sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) {
        if (std::abs(a.sceneY - b.sceneY) > 4.0) return a.sceneY < b.sceneY;
        return a.sceneX < b.sceneX;
    });

    int curIdx = -1;
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        if (list[static_cast<size_t>(i)].row == currentRow) {
            curIdx = i;
            break;
        }
    }
    const int count = static_cast<int>(list.size());
    const int step = (delta > 0) ? 1 : -1;
    const int nextIdx = (curIdx >= 0)
        ? ((curIdx + step + count) % count)
        : (step > 0 ? 0 : count - 1);

    QQuickItem* targetRow = list[static_cast<size_t>(nextIdx)].row.data();
    if (!targetRow) return false;
    scrollItemIntoViewIfNeeded(targetRow);
    return QMetaObject::invokeMethod(targetRow, "beginEditFromGuard");
}

void ParameterInputGuard::commitAll() {
    if (committingOrCancelling_) return;
    committingOrCancelling_ = true;
    pruneDeadEntries();
    std::vector<QPointer<QQuickItem>> rows;
    rows.reserve(fields_.size());
    for (const auto& entry : fields_) {
        if (!entry.row.isNull()) rows.push_back(entry.row);
    }
    for (const auto& row : rows) {
        if (row.isNull()) continue;
        const bool activeOrDirty =
            row->property("editingActive").toBool() || row->property("draftDirty").toBool();
        if (activeOrDirty) {
            (void)QMetaObject::invokeMethod(row.data(), "commitFromGuard", Q_ARG(QVariant, true));
        }
    }
    activeRow_.clear();
    committingOrCancelling_ = false;
}

void ParameterInputGuard::cancelAll() {
    if (committingOrCancelling_) return;
    committingOrCancelling_ = true;
    pruneDeadEntries();
    std::vector<QPointer<QQuickItem>> rows;
    rows.reserve(fields_.size());
    for (const auto& entry : fields_) {
        if (!entry.row.isNull()) rows.push_back(entry.row);
    }
    for (const auto& row : rows) {
        if (row.isNull()) continue;
        const bool activeOrDirty =
            row->property("editingActive").toBool() || row->property("draftDirty").toBool();
        if (activeOrDirty) {
            (void)QMetaObject::invokeMethod(row.data(), "cancelFromGuard", Q_ARG(QVariant, true));
        }
    }
    activeRow_.clear();
    committingOrCancelling_ = false;
}

bool ParameterInputGuard::hasPendingInputs() const {
    for (const auto& entry : fields_) {
        if (entry.row.isNull()) continue;
        if (entry.row->property("editingActive").toBool() ||
            entry.row->property("draftDirty").toBool()) {
            return true;
        }
    }
    return false;
}

bool ParameterInputGuard::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::MouseButtonPress && !activeRow_.isNull() && !committingOrCancelling_) {
        auto* win = qobject_cast<QQuickWindow*>(watched);
        auto* me = static_cast<QMouseEvent*>(event);
        if (win && activeRow_->window() == win) {
            const FieldEntry* activeEntry = nullptr;
            for (const auto& entry : fields_) {
                if (entry.row == activeRow_) {
                    activeEntry = &entry;
                    break;
                }
            }
            if (activeEntry && !activeEntry->box.isNull() && !activeEntry->input.isNull() &&
                activeEntry->input->hasActiveFocus()) {
                const QPointF topLeft = activeEntry->box->mapToScene(QPointF(0.0, 0.0));
                const QRectF boxRect(topLeft, QSizeF(activeEntry->box->width(), activeEntry->box->height()));
                if (!boxRect.contains(me->scenePosition())) {
                    // 点击数字框外任意位置时先提交当前输入并退焦，原点击事件照常继续分发。
                    QPointer<QQuickItem> rowToCommit = activeRow_;
                    committingOrCancelling_ = true;
                    (void)QMetaObject::invokeMethod(rowToCommit.data(), "commitFromGuard", Q_ARG(QVariant, true));
                    if (activeRow_ == rowToCommit) activeRow_.clear();
                    committingOrCancelling_ = false;
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void ParameterInputGuard::pruneDeadEntries() {
    fields_.erase(
        std::remove_if(fields_.begin(), fields_.end(), [](const FieldEntry& e) {
            return e.row.isNull() || e.input.isNull() || e.box.isNull();
        }),
        fields_.end()
    );
    pruneWindowFilters();
}

void ParameterInputGuard::ensureWindowFilter(QQuickWindow* window) {
    if (!window) return;
    pruneWindowFilters();
    for (const auto& existing : filteredWindows_) {
        if (existing == window) return;
    }
    window->installEventFilter(this);
    filteredWindows_.push_back(window);
}

void ParameterInputGuard::pruneWindowFilters() {
    filteredWindows_.erase(
        std::remove_if(filteredWindows_.begin(), filteredWindows_.end(), [](const QPointer<QQuickWindow>& w) {
            return w.isNull();
        }),
        filteredWindows_.end()
    );
}

}  // namespace rawlab
