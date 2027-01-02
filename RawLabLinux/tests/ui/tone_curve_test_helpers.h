#pragma once

#include "Bridge/DevelopController.h"
#include "Viewport/ToneCurveCanvasItem.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QImage>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace rawlab::test_helpers {

inline QQuickItem* findQuickItem(QQuickItem* root, const QString& objectName) {
    if (!root) return nullptr;
    if (root->objectName() == objectName) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findQuickItem(child, objectName)) return hit;
    }
    return nullptr;
}

inline QQuickItem* findItem(QObject* root, const QString& objectName) {
    if (!root) return nullptr;
    if (auto* item = qobject_cast<QQuickItem*>(root)) {
        if (QQuickItem* hit = findQuickItem(item, objectName)) return hit;
    } else if (auto* win = qobject_cast<QQuickWindow*>(root)) {
        if (QQuickItem* hit = findQuickItem(win->contentItem(), objectName)) return hit;
    }
    return root->findChild<QQuickItem*>(objectName);
}

inline QString createGradientFixture(const QDir& dir, const QString& name) {
    QImage img(160, 120, QImage::Format_RGB888);
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            img.setPixelColor(
                x, y,
                QColor((x * 255) / 159, (y * 255) / 119, ((x + y) * 255) / 278)
            );
        }
    }
    const QString path = dir.filePath(name);
    return img.save(path) ? path : QString();
}

inline bool waitSettled(DevelopController& ctrl, int timeoutMs = 15000) {
    const uint64_t target = ctrl.currentParamEpoch();
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() >= target && ctrl.latestFrame() != nullptr;
    }, timeoutMs);
}

inline bool imagesByteIdentical(const QImage& a, const QImage& b) {
    if (a.size() != b.size() || a.isNull() || b.isNull()) return false;
    const QImage ra = a.convertToFormat(QImage::Format_RGBA8888);
    const QImage rb = b.convertToFormat(QImage::Format_RGBA8888);
    for (int row = 0; row < ra.height(); ++row) {
        if (std::memcmp(ra.constScanLine(row), rb.constScanLine(row), static_cast<size_t>(ra.width()) * 4u) != 0) {
            return false;
        }
    }
    return true;
}

inline QPointF canvasNormToLocal(const QQuickItem* canvas, double nx, double ny) {
    const qreal pad = ToneCurveCanvasItem::kPlotInset;
    const qreal w = std::max<qreal>(1.0, canvas->width() - 2.0 * pad);
    const qreal h = std::max<qreal>(1.0, canvas->height() - 2.0 * pad);
    return QPointF(pad + nx * w, pad + (1.0 - ny) * h);
}

inline void sendMouse(
    QQuickItem* target,
    QEvent::Type type,
    const QPointF& localPos,
    Qt::MouseButton button,
    Qt::MouseButtons buttons,
    Qt::KeyboardModifiers mods = Qt::NoModifier
) {
    const QPointF scenePos = target->mapToScene(localPos);
    QMouseEvent ev(type, localPos, scenePos, button, buttons, mods);
    QCoreApplication::sendEvent(target, &ev);
}

inline void verifyIconsRowCentered(QQuickItem* dock, const QString& tag) {
    auto* card = findItem(dock, QStringLiteral("toneCurveCard"));
    auto* firstTabBtn = findItem(dock, QStringLiteral("curveTabButton_parametric"));
    auto* lastTabBtn = findItem(dock, QStringLiteral("curveTabButton_blue"));
    QVERIFY2(card && firstTabBtn && lastTabBtn, qPrintable(tag));
    const qreal iconsCenter = 0.5 * (firstTabBtn->mapToScene(QPointF(0.0, 0.0)).x() +
                                     lastTabBtn->mapToScene(QPointF(lastTabBtn->width(), 0.0)).x());
    const qreal cardCenter = 0.5 * (card->mapToScene(QPointF(0.0, 0.0)).x() +
                                    card->mapToScene(QPointF(card->width(), 0.0)).x());
    QVERIFY2(std::abs(iconsCenter - cardCenter) <= 1.0,
             qPrintable(QStringLiteral("%1 iconsCenter=%2 cardCenter=%3")
                            .arg(tag).arg(iconsCenter, 0, 'f', 2).arg(cardCenter, 0, 'f', 2)));
}

inline void verifyNoOverflowOrTruncation(QQuickItem* dock, QQuickItem* container, const QString& locale, const QString& tag) {
    QVERIFY2(container != nullptr && container->isVisible(), qPrintable(tag));
    const qreal dockRight = dock->mapToScene(QPointF(dock->width(), 0.0)).x();
    std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
        if (!item || !item->isVisible()) return;
        if (item->width() > 0.5 && item->height() > 0.5 && !item->inherits("QQuickFlickable")) {
            const qreal right = item->mapToScene(QPointF(item->width(), 0.0)).x();
            QVERIFY2(right <= dockRight + 2.5,
                     qPrintable(QStringLiteral("%1[%2] %3 overflows dock (%4 > %5)")
                                    .arg(tag, locale, item->objectName())
                                    .arg(right, 0, 'f', 1).arg(dockRight, 0, 'f', 1)));
            if (item->metaObject()->indexOfProperty("truncated") >= 0) {
                QVERIFY2(!item->property("truncated").toBool(),
                         qPrintable(QStringLiteral("%1[%2] text truncated: '%3' (%4)")
                                        .arg(tag, locale, item->property("text").toString(), item->objectName())));
            }
        }
        if (!item->clip()) {
            for (QQuickItem* child : item->childItems()) walk(child);
        }
    };
    walk(container);
}

}  // namespace rawlab::test_helpers
