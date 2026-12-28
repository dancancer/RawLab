#pragma once

#include "object_test_support.h"

#include "Bridge/DevelopController.h"
#include "Bridge/ObjectMask/ObjectMaskController.h"
#include "Viewport/LocalToolsOverlayItem.h"
#include "Viewport/LocalToolsProjection.h"
#include "Viewport/ObjectSelectOverlay.h"

#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

// 用真实主窗口测「选择物体」：替身模型认得照片上的亮块，鼠标和按键都发给测试自己的窗口。
namespace object_test {

// 亮块位置（与 Mac ObjectMaskChecks.swift 一致：240x160 图上 x 30..90, y 20..60）
inline const QRectF kBrightBox(26.0 / 240.0, 16.0 / 160.0, 68.0 / 240.0, 48.0 / 160.0);
inline const QPointF kBrightCenter(60.0 / 240.0, 40.0 / 160.0);
inline const QPointF kDarkPoint(180.0 / 240.0, 120.0 / 160.0);

inline bool waitForPhoto(rawlab::DevelopController& ctrl) {
    return QTest::qWaitFor([&] {
        return !ctrl.busy() && ctrl.settledEpoch() == ctrl.currentParamEpoch() && ctrl.worker().waitForIdle(0);
    }, 20000);
}

inline QQuickItem* findVisualItem(QQuickItem* root, const QString& name) {
    if (root == nullptr || root->objectName() == name) return root;
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* hit = findVisualItem(child, name)) return hit;
    }
    return nullptr;
}

struct ObjectWindow {
    // 给出数据目录时用它，可以接着上一个窗口留下的数据，相当于重启应用。
    explicit ObjectWindow(const QString& dataDir = {}) {
        QObject::connect(&engine, &QQmlApplicationEngine::warnings, &engine, [this](const QList<QQmlError>& list) {
            warnings += list;
        });
        engine.loadFromModule("RawLabLinux", "Main");
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
        if (!window) return;
        ctrl = window->property("controller").value<rawlab::DevelopController*>();
        lt = ctrl->localTools();
        localOverlay = window->findChild<rawlab::LocalToolsOverlayItem*>(QStringLiteral("localToolsOverlayItem"));
        objectOverlay = window->findChild<rawlab::ObjectSelectOverlay*>(QStringLiteral("objectSelectOverlay"));
        ctrl->setDataDir(dataDir.isEmpty() ? tmp.filePath(QStringLiteral("data")) : dataDir);
        ctrl->setGpuMode(static_cast<int>(SONY2FUJI_GPU_OFF));
        ctrl->setPreviewLongEdge(512);
        installCore(core);
        ctrl->openFile(photo);
        window->property("inspectorDock").value<QObject*>()->setProperty("activeGroup", QStringLiteral("masks"));
        window->requestActivate();
        ready = localOverlay && objectOverlay && QTest::qWaitForWindowActive(window) && waitForPhoto(*ctrl);
        (void)window->grabWindow();
    }

    void installCore(const std::shared_ptr<BrightObjectCore>& nextCore, int settleMs = 40) {
        core = nextCore;
        rawlab::ObjectMaskServices svc;
        svc.core = core;
        svc.settleDelayMs = settleMs;
        svc.slowDelayMs = 40;
        svc.writeRetryMs = 30;
        lt->object()->setServices(std::move(svc));
    }

    rawlab::ObjectMaskController& obj() const { return *lt->object(); }

    QQuickItem* item(const char* name) const {
        const QString key = QString::fromLatin1(name);
        auto* found = window->findChild<QQuickItem*>(key);
        return found ? found : findVisualItem(window->contentItem(), key);
    }

    bool visible(const char* name) const {
        const QQuickItem* found = item(name);
        return found && found->isVisible();
    }

    QString text(const char* name) const { return visible(name) ? item(name)->property("text").toString() : QString(); }

    static QPoint center(const QQuickItem* target) {
        return target->mapToScene({target->width() / 2.0, target->height() / 2.0}).toPoint();
    }

    void reveal(QQuickItem* target) const {
        (void)window->grabWindow();
        for (QQuickItem* area = target->parentItem(); area; area = area->parentItem()) {
            if (!area->property("contentY").isValid()) continue;
            const qreal limit = std::max(0.0, area->property("contentHeight").toReal() - area->height());
            const qreal y = target->mapToItem(area, QPointF()).y() + area->property("contentY").toReal() - area->height() / 2.0;
            if (target->mapToItem(area, QPointF()).y() < 0.0 || target->mapToItem(area, QPointF(0, target->height())).y() > area->height()) {
                area->setProperty("contentY", std::clamp(y, 0.0, limit));
            }
        }
        (void)window->grabWindow();
    }

    bool click(const char* name) const {
        QQuickItem* target = item(name);
        if (!target || !target->isVisible() || !target->isEnabled()) return false;
        reveal(target);
        QTest::mouseClick(window, Qt::LeftButton, {}, center(target));
        return true;
    }

    QPoint sourceScenePoint(const QPointF& src) const {
        const QPointF local = rawlab::viewport::sourceNormToCanvas(ctrl, objectOverlay->imageBounds(), src.x(), src.y());
        return objectOverlay->mapToScene(local).toPoint();
    }

    QPoint outputScenePoint(const QPointF& outNorm) const {
        const QRectF r = objectOverlay->imageBounds();
        return objectOverlay->mapToScene({r.x() + outNorm.x() * r.width(), r.y() + outNorm.y() * r.height()}).toPoint();
    }

    void clickSource(const QPointF& src) const {
        QTest::mouseClick(window, Qt::LeftButton, {}, sourceScenePoint(src));
    }

    void clickOutput(const QPointF& outNorm) const {
        QTest::mouseClick(window, Qt::LeftButton, {}, outputScenePoint(outNorm));
    }

    void dragScene(const QPoint& start, const QPoint& end, bool release = true) const {
        QTest::mousePress(window, Qt::LeftButton, {}, start);
        for (int i = 1; i <= 5; ++i) {
            const QPoint step(start.x() + (end.x() - start.x()) * i / 5,
                              start.y() + (end.y() - start.y()) * i / 5);
            QTest::mouseMove(window, step);
        }
        if (release) QTest::mouseRelease(window, Qt::LeftButton, {}, end);
    }

    void dragSource(const QRectF& box, bool release = true) const {
        dragScene(sourceScenePoint(box.topLeft()), sourceScenePoint(box.bottomRight()), release);
    }

    void dragOutput(const QRectF& box, bool release = true) const {
        dragScene(outputScenePoint(box.topLeft()), outputScenePoint(box.bottomRight()), release);
    }

    bool openTool() const {
        if (!click("selectObjectButton")) return false;
        return QTest::qWaitFor([this] {
            return obj().isOpen() && obj().state().hint(false) == rawlab::ObjectSelectState::Hint::simple(rawlab::ObjectSelectState::HintKind::Draw);
        }, 5000);
    }

    const std::vector<rawlab::LocalMaskLayerState>& layers() const { return lt->maskStack().layers; }

    QTemporaryDir tmp;
    QString photo = object_test::createBrightPhoto(tmp.filePath(QStringLiteral("photo.png")));
    QString other = object_test::createBrightPhoto(tmp.filePath(QStringLiteral("other.png")));
    std::shared_ptr<BrightObjectCore> core = std::make_shared<BrightObjectCore>();
    QList<QQmlError> warnings;
    QQmlApplicationEngine engine;
    QQuickWindow* window = nullptr;
    rawlab::DevelopController* ctrl = nullptr;
    rawlab::LocalToolsController* lt = nullptr;
    rawlab::LocalToolsOverlayItem* localOverlay = nullptr;
    rawlab::ObjectSelectOverlay* objectOverlay = nullptr;
    bool ready = false;
};

}  // namespace object_test
