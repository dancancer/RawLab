#include "ToneCurveCanvasItem.h"
#include "../Bridge/LocalTools/LocalToolsController.h"
#include "../Bridge/Ui/LocalMaskCurveController.h"
#include "../Bridge/Ui/ParameterInputGuard.h"
#include "../Bridge/Ui/ToneCurveController.h"

#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QScopedValueRollback>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

bool isFineModifiers(Qt::KeyboardModifiers mods) noexcept {
    return (mods & (Qt::ShiftModifier | Qt::AltModifier)) != 0;
}

}  // namespace

ToneCurveChannel ToneCurveCanvasItem::channelFromIndex(int ch) noexcept {
    switch (ch) {
        case 1: return ToneCurveChannel::Red;
        case 2: return ToneCurveChannel::Green;
        case 3: return ToneCurveChannel::Blue;
        case 0:
        default: return ToneCurveChannel::Rgb;
    }
}

ToneCurveCanvasItem::ToneCurveCanvasItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
    setAcceptHoverEvents(true);
    setActiveFocusOnTab(true);
    setAntialiasing(true);
    setProperty("configureSessionsCountForTest", 0);
    setProperty("reentrantConfigureCountForTest", 0);
}

ToneCurveController* ToneCurveCanvasItem::curveUi() const noexcept {
    return controller_ ? controller_->curveUi() : nullptr;
}

LocalMaskCurveController* ToneCurveCanvasItem::maskCurveUi() const noexcept {
    return (controller_ && controller_->localTools()) ? controller_->localTools()->maskCurve() : nullptr;
}

void ToneCurveCanvasItem::setDraggingState(bool next) {
    if (draggingState_ == next) return;
    draggingState_ = next;
    emit draggingChanged();
}

void ToneCurveCanvasItem::unbindControllerSignals() {
    if (!controller_) return;
    if (localMaskMode_) {
        if (auto* mui = maskCurveUi()) {
            mui->setDragCanceller({});
            disconnect(mui, nullptr, this, nullptr);
        }
        if (auto* lt = controller_->localTools()) {
            disconnect(lt, nullptr, this, nullptr);
        }
    } else if (auto* ui = controller_->curveUi()) {
        ui->setDragCanceller({});
        disconnect(ui, nullptr, this, nullptr);
    }
    disconnect(controller_, nullptr, this, nullptr);
}

void ToneCurveCanvasItem::bindControllerSignals() {
    if (!controller_) return;
    if (localMaskMode_) {
        if (auto* mui = maskCurveUi()) {
            mui->setDragCanceller([this] { return cancelActiveDrag(); });
            connect(mui, &LocalMaskCurveController::uiStateChanged, this, [this] {
                if (!selfMutating_) configureSessions();
                update();
            });
            connect(mui, &LocalMaskCurveController::hoverChanged, this, [this] { update(); });
        }
        if (auto* lt = controller_->localTools()) {
            connect(lt, &LocalToolsController::masksChanged, this, [this] {
                if (!selfMutating_) configureSessions();
                update();
            });
        }
    } else if (auto* ui = controller_->curveUi()) {
        ui->setDragCanceller([this] { return cancelActiveDrag(); });
        connect(ui, &ToneCurveController::uiStateChanged, this, [this] {
            if (!selfMutating_) configureSessions();
            update();
        });
        connect(ui, &ToneCurveController::hoverChanged, this, [this] { update(); });
    }
    connect(controller_, &DevelopController::adjustmentsChanged, this, [this] { update(); });
    connect(controller_, &DevelopController::frameInfoChanged, this, [this] { update(); });
    connect(controller_, &DevelopController::historyChanged, this, [this] {
        if (!selfMutating_ && isDragging()) {
            abortActiveDragWithoutRollback();
            update();
        }
    });
    connect(controller_, &DevelopController::photoStateChanged, this, [this] {
        abortActiveDragWithoutRollback();
        cachedHistHasData_ = false;
        configureSessions();
        update();
    });
}

void ToneCurveCanvasItem::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    unbindControllerSignals();
    abortActiveDragWithoutRollback();
    controller_ = controller;
    cachedHistHasData_ = false;
    bindControllerSignals();
    configureSessions();
    emit controllerChanged();
    update();
}

void ToneCurveCanvasItem::setActiveChannel(int channel) {
    const int clamped = std::clamp(channel, 0, 3);
    if (clamped == activeChannel_) return;
    cancelActiveDrag();
    activeChannel_ = clamped;
    if (!localMaskMode_ && controller_ && controller_->activeToneCurveChannel() != clamped) {
        controller_->setActiveToneCurveChannel(clamped);
    }
    configureSessions();
    emit activeChannelChanged();
    update();
}

void ToneCurveCanvasItem::setParametricMode(bool parametric) {
    if (parametric == parametricMode_) return;
    cancelActiveDrag();
    parametricMode_ = parametric;
    configureSessions();
    emit parametricModeChanged();
    update();
}

void ToneCurveCanvasItem::setLocalMaskMode(bool localMask) {
    if (localMask == localMaskMode_) return;
    cancelActiveDrag();
    unbindControllerSignals();
    localMaskMode_ = localMask;
    bindControllerSignals();
    configureSessions();
    emit localMaskModeChanged();
    update();
}

void ToneCurveCanvasItem::setInteractiveEnabled(bool enabled) {
    if (enabled == interactiveEnabled_) return;
    if (!enabled) cancelActiveDrag();
    interactiveEnabled_ = enabled;
    configureSessions();
    emit interactiveEnabledChanged();
    update();
}

void ToneCurveCanvasItem::itemChange(ItemChange change, const ItemChangeData& value) {
    QQuickPaintedItem::itemChange(change, value);
    if (change == ItemSceneChange) {
        disconnect(windowActiveConn_);
        if (value.window) {
            windowActiveConn_ = connect(value.window, &QWindow::activeChanged, this, [this] {
                if (!window() || !window()->isActive()) {
                    cancelActiveDrag();
                    if (localMaskMode_) {
                        if (auto* mui = maskCurveUi()) mui->setHoverXFromCanvas(std::nullopt);
                    } else if (auto* ui = curveUi()) {
                        ui->setHoverXFromCanvas(std::nullopt);
                        ui->setActiveBandFromCanvas(-1);
                    }
                }
            });
        } else {
            cancelActiveDrag();
        }
    }
}

void ToneCurveCanvasItem::configureSessions() {
    setProperty("configureSessionsCountForTest", property("configureSessionsCountForTest").toInt() + 1);
    if (selfMutating_) {
        setProperty("reentrantConfigureCountForTest", property("reentrantConfigureCountForTest").toInt() + 1);
    }
    if (!controller_) return;
    if (localMaskMode_) {
        auto* mui = maskCurveUi();
        if (!mui) return;
        ToneCurvePointCallbacks pcb{};
        pcb.scope = mui->currentScopeKey();
        pcb.isHdr = false;
        pcb.allowLegacyConversion = false;
        pcb.isEnabled = [this, mui] { return interactiveEnabled_ && mui->canMutate(); };
        pcb.prepare = [this, mui] {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            ParameterInputGuard::commitPendingInputs();
            return mui->canMutate();
        };
        pcb.readShape = [mui] { return mui->activeShape(); };
        pcb.readSelected = [mui] { return mui->selectedPoint(); };
        pcb.readLegacyPercent = [] { return 0.0; };
        pcb.beginTransaction = [this, mui] {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            return mui->beginCanvasTransaction();
        };
        pcb.clearLegacy = [] {};
        pcb.selectPoint = [this, mui](int idx) {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            mui->setSelectedPointFromCanvas(idx);
        };
        pcb.changeShape = [this, mui](const ToneCurveShape& next, bool interactive) {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            mui->applyPointShapeInTransaction(next, interactive);
        };
        pcb.endTransaction = [this, mui] {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            mui->endCanvasTransaction();
        };
        pcb.cancelTransaction = [this, mui] {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            mui->cancelCanvasTransaction();
        };
        pointSession_.configure(std::move(pcb));
        return;
    }

    auto* ui = curveUi();
    if (!ui) return;
    const QString scopeKey = QStringLiteral("%1.%2.%3")
                                 .arg(controller_->currentPath())
                                 .arg(activeChannel_)
                                 .arg(parametricMode_ ? 1 : 0);

    ToneCurvePointCallbacks pcb{};
    pcb.scope = scopeKey;
    pcb.isHdr = false;
    pcb.allowLegacyConversion = (!parametricMode_ && activeChannel_ == 0);
    pcb.isEnabled = [this, ui] { return interactiveEnabled_ && ui->canMutate(); };
    pcb.prepare = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ParameterInputGuard::commitPendingInputs();
        return ui->canMutate();
    };
    pcb.readShape = [this] {
        return controller_ ? controller_->darkroomState().params.toneCurve.shape(channelFromIndex(activeChannel_))
                           : ToneCurveShape::legacy();
    };
    pcb.readSelected = [ui] { return ui->selectedPoint(); };
    pcb.readLegacyPercent = [this] {
        return (controller_ && activeChannel_ == 0)
            ? static_cast<double>(controller_->darkroomState().params.sCurve) * 100.0
            : 0.0;
    };
    pcb.beginTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        return ui->beginCanvasTransaction(QStringLiteral("色调曲线"));
    };
    pcb.clearLegacy = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->clearLegacyInTransaction();
    };
    pcb.selectPoint = [this, ui](int idx) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->setSelectedPointFromCanvas(idx);
    };
    pcb.changeShape = [this, ui](const ToneCurveShape& next, bool interactive) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        if (ui->activeChannel() != activeChannel_ || ui->isParametric()) {
            ui->selectTab(activeChannel_ == 0 ? 1 : (activeChannel_ + 1));
        }
        ui->applyPointShapeInTransaction(next, interactive);
    };
    pcb.endTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->endCanvasTransaction();
    };
    pcb.cancelTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->cancelCanvasTransaction();
    };
    pointSession_.configure(std::move(pcb));

    ToneCurveParametricCallbacks mcb{};
    mcb.scope = scopeKey + QStringLiteral(".param");
    mcb.isEnabled = [this, ui] { return interactiveEnabled_ && ui->canMutate(); };
    mcb.prepare = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ParameterInputGuard::commitPendingInputs();
        return ui->canMutate();
    };
    mcb.readParametric = [ui] { return ui->parametricState(); };
    mcb.readSelectedSplit = [ui] { return ui->selectedSplit(); };
    mcb.beginTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        return ui->beginCanvasTransaction(QStringLiteral("参数曲线"));
    };
    mcb.selectSplit = [this, ui](int sp) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->setSelectedSplitFromCanvas(sp);
    };
    mcb.activeBandChanged = [this, ui](int band) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->setActiveBandFromCanvas(band);
    };
    mcb.changeParametric = [this, ui](const ToneCurveParametricState& next, bool interactive) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->applyParametricInTransaction(next, interactive);
    };
    mcb.endTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->endCanvasTransaction();
    };
    mcb.cancelTransaction = [this, ui] {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        ui->cancelCanvasTransaction();
    };
    parametricSession_.configure(std::move(mcb));
}

bool ToneCurveCanvasItem::cancelActiveDrag() {
    if (!isDragging()) return false;
    pointSession_.cancel();
    parametricSession_.cancel();
    setDraggingState(false);
    update();
    return true;
}

void ToneCurveCanvasItem::finishActiveDrag() {
    if (!isDragging()) return;
    pointSession_.end();
    parametricSession_.end();
    setDraggingState(false);
    update();
}

void ToneCurveCanvasItem::abortActiveDragWithoutRollback() {
    pointSession_.abortWithoutRollback();
    parametricSession_.abortWithoutRollback();
    setDraggingState(false);
}

QRectF ToneCurveCanvasItem::plotRect() const noexcept {
    const qreal w = std::max<qreal>(1.0, width() - 2.0 * kPlotInset);
    const qreal h = std::max<qreal>(1.0, height() - 2.0 * kPlotInset);
    return QRectF(kPlotInset, kPlotInset, w, h);
}

QPointF ToneCurveCanvasItem::normToPixel(double x, double y, const QRectF& plot) const noexcept {
    return QPointF(
        plot.left() + std::clamp(x, 0.0, 1.0) * plot.width(),
        plot.bottom() - std::clamp(y, 0.0, 1.0) * plot.height()
    );
}

QPointF ToneCurveCanvasItem::pixelToUnclampedNorm(const QPointF& pos, const QRectF& plot) const noexcept {
    const double nx = (pos.x() - plot.left()) / std::max<double>(1.0, plot.width());
    const double ny = (plot.bottom() - pos.y()) / std::max<double>(1.0, plot.height());
    return QPointF(nx, ny);
}

void ToneCurveCanvasItem::handleLeftPress(const QPointF& pos, bool fine) {
    if (!controller_ || !interactiveEnabled_) return;
    configureSessions();
    const QRectF plot = plotRect();
    const QPointF norm = pixelToUnclampedNorm(pos, plot);
    const double tolX = kHitRadiusPt / std::max<double>(1.0, plot.width());
    const double tolY = kHitRadiusPt / std::max<double>(1.0, plot.height());

    const bool isParamView = !localMaskMode_ && parametricMode_;
    const bool started = isParamView
        ? parametricSession_.begin(norm.x(), norm.y(), tolX, tolY, fine)
        : pointSession_.begin(norm.x(), norm.y(), tolX, tolY, fine);
    setDraggingState(started);
    forceActiveFocus(Qt::MouseFocusReason);
    if (!started && isParamView) {
        updateParametricHover(pos);
    }
    update();
}

void ToneCurveCanvasItem::mousePressEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_) {
        event->ignore();
        return;
    }
    if (event->button() == Qt::RightButton) {
        cancelActiveDrag();
        ParameterInputGuard::commitPendingInputs();
        configureSessions();
        const QRectF plot = plotRect();
        const QPointF pos = event->position();
        const QPointF norm = pixelToUnclampedNorm(pos, plot);
        const double tolX = kHitRadiusPt / std::max<double>(1.0, plot.width());
        const double tolY = kHitRadiusPt / std::max<double>(1.0, plot.height());
        if (!localMaskMode_ && parametricMode_) {
            emit parametricContextMenuRequested(pos.x(), pos.y());
        } else {
            const int hitIdx = pointSession_.hitPointIndex(norm.x(), norm.y(), tolX, tolY);
            if (hitIdx >= 0) {
                if (localMaskMode_) {
                    if (auto* mui = maskCurveUi()) mui->setSelectedPointFromCanvas(hitIdx);
                } else if (auto* ui = curveUi()) {
                    ui->setSelectedPointFromCanvas(hitIdx);
                }
            }
            const int hitInterior = pointSession_.hitInteriorPointIndex(norm.x(), norm.y(), tolX, tolY);
            emit pointContextMenuRequested(pos.x(), pos.y(), hitInterior);
        }
        update();
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    handleLeftPress(event->position(), isFineModifiers(event->modifiers()));
    event->accept();
}

void ToneCurveCanvasItem::mouseDoubleClickEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    if (!localMaskMode_ && parametricMode_) {
        if (parametricSession_.didJustResetOnBegin()) {
            parametricSession_.clearJustResetFlag();
            event->accept();
            return;
        }
    } else if (pointSession_.didJustDeleteOnBegin()) {
        pointSession_.clearJustDeletedFlag();
        event->accept();
        return;
    }
    handleLeftPress(event->position(), isFineModifiers(event->modifiers()));
    event->accept();
}

void ToneCurveCanvasItem::mouseMoveEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_ || !isDragging()) {
        event->ignore();
        return;
    }
    const QPointF norm = pixelToUnclampedNorm(event->position(), plotRect());
    if (localMaskMode_) {
        if (auto* mui = maskCurveUi()) mui->setHoverXFromCanvas(std::clamp(norm.x(), 0.0, 1.0));
    } else if (auto* ui = curveUi()) {
        ui->setHoverXFromCanvas(std::clamp(norm.x(), 0.0, 1.0));
    }
    const bool fine = isFineModifiers(event->modifiers());
    if (!localMaskMode_ && parametricMode_) {
        parametricSession_.move(norm.x(), norm.y(), fine);
    } else {
        pointSession_.move(norm.x(), norm.y(), fine);
    }
    update();
    event->accept();
}

void ToneCurveCanvasItem::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    pointSession_.clearJustDeletedFlag();
    parametricSession_.clearJustResetFlag();
    if (!isDragging()) {
        event->accept();
        return;
    }
    if (controller_ && interactiveEnabled_) {
        const QPointF norm = pixelToUnclampedNorm(event->position(), plotRect());
        const bool fine = isFineModifiers(event->modifiers());
        if (!localMaskMode_ && parametricMode_) {
            parametricSession_.move(norm.x(), norm.y(), fine);
            parametricSession_.end();
            updateParametricHover(event->position());
        } else {
            pointSession_.move(norm.x(), norm.y(), fine);
            pointSession_.end();
        }
    } else {
        abortActiveDragWithoutRollback();
    }
    setDraggingState(false);
    update();
    event->accept();
}

void ToneCurveCanvasItem::mouseUngrabEvent() {
    QQuickPaintedItem::mouseUngrabEvent();
    if (isDragging()) {
        finishActiveDrag();
    }
}

void ToneCurveCanvasItem::updateParametricHover(const QPointF& pos) {
    auto* ui = curveUi();
    if (!ui || localMaskMode_ || isDragging()) return;
    const QRectF plot = plotRect();
    const QPointF norm = pixelToUnclampedNorm(pos, plot);
    const double tolX = kHitRadiusPt / std::max<double>(1.0, plot.width());
    const double tolY = kHitRadiusPt / std::max<double>(1.0, plot.height());
    if (parametricSession_.hitSplit(norm.x(), norm.y(), tolX, tolY).has_value()) {
        ui->setHoverXFromCanvas(std::clamp(norm.x(), 0.0, 1.0));
        ui->setActiveBandFromCanvas(-1);
        return;
    }
    if (norm.x() >= 0.0 && norm.x() <= 1.0 && norm.y() >= 0.0 && norm.y() <= 1.0) {
        ui->setHoverXFromCanvas(norm.x());
        ui->setActiveBandFromCanvas(static_cast<int>(parametricBandAt(ui->parametricState(), norm.x())));
    } else {
        ui->setHoverXFromCanvas(std::nullopt);
        ui->setActiveBandFromCanvas(-1);
    }
}

void ToneCurveCanvasItem::hoverMoveEvent(QHoverEvent* event) {
    if (isDragging()) return;
    if (!localMaskMode_ && parametricMode_) {
        updateParametricHover(event->position());
        return;
    }
    const QPointF norm = pixelToUnclampedNorm(event->position(), plotRect());
    const std::optional<double> hx = (norm.x() >= 0.0 && norm.x() <= 1.0 && norm.y() >= 0.0 && norm.y() <= 1.0)
        ? std::optional<double>(norm.x())
        : std::nullopt;
    if (localMaskMode_) {
        if (auto* mui = maskCurveUi()) mui->setHoverXFromCanvas(hx);
    } else if (auto* ui = curveUi()) {
        ui->setHoverXFromCanvas(hx);
    }
}

void ToneCurveCanvasItem::hoverLeaveEvent(QHoverEvent* /*event*/) {
    if (isDragging()) return;
    if (localMaskMode_) {
        if (auto* mui = maskCurveUi()) mui->setHoverXFromCanvas(std::nullopt);
    } else if (auto* ui = curveUi()) {
        ui->setHoverXFromCanvas(std::nullopt);
        ui->setActiveBandFromCanvas(-1);
    }
}

void ToneCurveCanvasItem::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Shift || event->key() == Qt::Key_Alt) {
        if (isDragging()) {
            pointSession_.setFine(true);
            parametricSession_.setFine(true);
        }
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        if (cancelActiveDrag()) {
            event->accept();
        } else {
            event->ignore();
        }
        return;
    }
    if (!controller_ || !interactiveEnabled_) {
        event->ignore();
        return;
    }
    configureSessions();
    const bool isParamView = !localMaskMode_ && parametricMode_;
    if (event->key() == Qt::Key_Menu ||
        (event->key() == Qt::Key_F10 && (event->modifiers() & Qt::ShiftModifier) != 0)) {
        cancelActiveDrag();
        ParameterInputGuard::commitPendingInputs();
        const QRectF plot = plotRect();
        QPointF anchor = plot.center();
        if (isParamView) {
            emit parametricContextMenuRequested(anchor.x(), anchor.y());
        } else {
            int interiorIdx = -1;
            const ToneCurveShape raw = localMaskMode_
                ? (maskCurveUi() ? maskCurveUi()->activeShape() : ToneCurveShape::legacy())
                : controller_->darkroomState().params.toneCurve.shape(channelFromIndex(activeChannel_));
            const int sel = localMaskMode_
                ? (maskCurveUi() ? maskCurveUi()->selectedPoint() : -1)
                : (curveUi() ? curveUi()->selectedPoint() : -1);
            if (raw.isInterior(sel)) {
                interiorIdx = sel;
                anchor = normToPixel(raw.points[static_cast<size_t>(sel)].x, raw.points[static_cast<size_t>(sel)].y, plot);
            }
            emit pointContextMenuRequested(anchor.x(), anchor.y(), interiorIdx);
        }
        event->accept();
        return;
    }
    if ((event->modifiers() & Qt::ControlModifier) != 0 &&
        (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        if (!isDragging()) {
            const int dir = (event->key() == Qt::Key_Left) ? -1 : 1;
            if (localMaskMode_) {
                if (auto* mui = maskCurveUi()) mui->stepKeyboardSelection(dir);
            } else if (auto* ui = curveUi()) {
                ui->stepKeyboardSelection(dir);
            }
            update();
        }
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        if (!isParamView && !isDragging()) {
            pointSession_.key(0.0, 0.0, false, true);
            update();
        }
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
        event->key() == Qt::Key_Up || event->key() == Qt::Key_Down) {
        if (!isDragging()) {
            const bool coarse = (event->modifiers() & Qt::ShiftModifier) != 0;
            const double h = (event->key() == Qt::Key_Left) ? -1.0 : ((event->key() == Qt::Key_Right) ? 1.0 : 0.0);
            const double v = (event->key() == Qt::Key_Down) ? -1.0 : ((event->key() == Qt::Key_Up) ? 1.0 : 0.0);
            if (isParamView) {
                if (h != 0.0) parametricSession_.key(h, coarse);
            } else {
                pointSession_.key(h, v, coarse, false);
            }
            update();
        }
        event->accept();
        return;
    }
    QQuickPaintedItem::keyPressEvent(event);
}

void ToneCurveCanvasItem::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Shift || event->key() == Qt::Key_Alt) {
        if (isDragging()) {
            const bool stillFine = isFineModifiers(event->modifiers() & ~(event->key() == Qt::Key_Shift ? Qt::KeyboardModifiers(Qt::ShiftModifier) : Qt::KeyboardModifiers(Qt::AltModifier)));
            pointSession_.setFine(stillFine);
            parametricSession_.setFine(stillFine);
        }
        event->accept();
        return;
    }
    QQuickPaintedItem::keyReleaseEvent(event);
}

}  // namespace rawlab
